// Pelouse instanciée (essai, LawnTestComponent, LawnTestRenderer.cpp ; scène Rendu/Pelouse) : au lieu de fabriquer
// chaque brin à chaque image (Grass.slang), quelques carrés de pelouse sont fabriqués UNE fois et gardés en mémoire, puis
// répétés.
// 1. computeLawnBlades, seulement quand un réglage change : LawnVariants carrés de LawnData::tuft.z m, brin par brin
//    (pied, courbure, pointe, largeur, teinte).
// 2. computeLawnCull, à chaque image : les cases de la pelouse autour de la caméra ; celles hors du champ ou sans herbe
//    sont écartées, les autres rangées par niveau de détail (LawnLods : de moins en moins de brins et de segments) dans les
//    commandes indirectes. Chaque case tire sa variante, son quart de tour et son miroir au hasard de sa place : la même à
//    chaque image. Hauteur, sécheresse et terre nue aux quatre coins, pour que rien ne se répète ni ne se coupe d'une
//    case à l'autre.
// 3. vertexLawn : chaque brin lu, tourné, posé sur le relief, éclairci et élargi selon sa distance ; le vent près de la
//    caméra seulement (effacé en fondu).
// vertexLawnDirect refait le brin à chaque sommet au lieu de le lire (LawnTestMethod::Direct) : même image, pour mesurer
// ce que la mémoire fait gagner.
// Limites de l'essai : pelouse à plat (translation seule de l'entité), relief en formule, sans collision ni ombre portée. Sur une planète : LawnPlanet.slang.

#include "MeshCulling.slang"
#include "Lawn.slang"

struct LawnInstance
{
    float2 center;  // dans la pelouse (m)
    uint code;      // variante | quart de tour << 8 | miroir << 10 | niveau << 16
    uint cover;     // aux coins (-x-z, +x-z, -x+z, +x+z), 8 bits chacun : part de sol couvert d'herbe
    uint height;    // de même : hauteur, de 0,5 à 1,5
    uint dryness;   // de même : part de brins secs
    uint2 unused;
};

[[vk::binding(5, 3)]] RWStructuredBuffer<LawnInstance> instancesOut;
[[vk::binding(6, 3)]] StructuredBuffer<LawnInstance> lawnInstances;

// Relief en (x, z) : y sa hauteur, xz sa pente.
float3 LawnGround(float2 p)
{
    const float k = lawn[0].relief.y;
    const float3 phase = k * float3(p.x + 0.3 * p.y, 0.8 * p.y - 0.5 * p.x, 1.9 * p.x + 1.3 * p.y) + float3(0.0, 1.7, 4.1);
    const float3 s = sin(phase);
    const float3 c = cos(phase) * k;
    const float3 a = lawn[0].relief.x * float3(0.25, 0.2, 0.05);
    return float3(dot(a, c * float3(1.0, -0.5, 1.9)), dot(a, s), dot(a, c * float3(0.3, 0.8, 1.3)));
}

float3 LawnNormal(float3 ground)
{
    return normalize(float3(-ground.x, 1.0, -ground.z));
}

[shader("compute")]
[numthreads(LawnCullGroup, 1, 1)]
void computeLawnCull(uint3 id : SV_DispatchThreadID)
{
    const LawnData l = lawn[0];
    if (id.x >= uint(l.cells.w)) {
        return;
    }
    const int2 cell = l.cells.xy + int2(int(id.x) % l.cells.z, int(id.x) / l.cells.z);
    const float2 center = (float2(cell) + 0.5) * l.tuft.z;
    if (any(abs(center) > l.origin.w)) {
        return;
    }
    const float3 ground = LawnGround(center);
    const float3 position = l.origin.xyz + float3(center.x, ground.y, center.y);
    // Demi-diagonale du carré sur sa pente, plus un brin.
    const float radius = 0.7072 * l.tuft.z * sqrt(1.0 + dot(ground.xz, ground.xz)) + 3.5 * l.blade.y + 2.0 * l.tuft.y;
    const float nearest = max(length(position) - radius, 0.0);
    if (nearest >= l.distances.y || !InView(position, radius)) {
        return;
    }
    const float h = 0.5 * l.tuft.z;
    const float3 c0 = LawnPatches(center + float2(-h, -h));
    const float3 c1 = LawnPatches(center + float2(h, -h));
    const float3 c2 = LawnPatches(center + float2(-h, h));
    const float3 c3 = LawnPatches(center + float2(h, h));
    const float4 cover = float4(c0.x, c1.x, c2.x, c3.x);
    if (all(cover < 0.02)) {
        return;
    }
    const uint lod = LawnChooseLod(nearest);
    uint slot;
    if (lod >= LawnLods || !LawnAddInstance(lod, slot)) {
        return;
    }
    LawnInstance instance;
    instance.center = center;
    instance.code = LawnCode(cell, lod);
    instance.cover = PackCorners(cover);
    instance.height = PackCorners(float4(c0.y, c1.y, c2.y, c3.y));
    instance.dryness = PackCorners(float4(c0.z, c1.z, c2.z, c3.z));
    instance.unused = uint2(0);
    instancesOut[slot] = instance;
}

LawnVertexOutput LawnVertex(uint vertex, LawnInstance instance, bool direct)
{
    const LawnData l = lawn[0];
    const uint segments = l.lods[instance.code >> 16].w;
    const uint perBlade = 2 * segments + 1;
    const uint index = vertex / perBlade;
    const uint k = vertex % perBlade;
    const uint variant = instance.code & 255u;
    const LawnBlade blade = direct ? MakeLawnBlade(variant, index) : ReadLawnBlade(variant, index);
    const uint turn = (instance.code >> 8) & 7u;
    const float2 inPatch = LawnTurn(blade.root, turn);
    const float2 at = instance.center + inPatch;
    const float2 f = saturate(inPatch / l.tuft.z + 0.5); // un pied de touffe déborde un peu du carré

    const float3 ground = LawnGround(at);
    LawnPlace place;
    // Pied 1 cm sous le sol : pas de jour sous le brin entre deux sommets du sol.
    place.root = l.origin.xyz + float3(at.x, ground.y - 0.01, at.y);
    place.axisX = float3(1.0, ground.x, 0.0);
    place.axisY = float3(0.0, 1.0, 0.0);
    place.axisZ = float3(0.0, ground.z, 1.0);
    place.normal = LawnNormal(ground);
    place.ground = at;
    place.cover = AtCorners(instance.cover, f);
    place.height = AtCorners(instance.height, f);
    place.dryness = AtCorners(instance.dryness, f);
    place.green = l.green.rgb;
    place.straw = l.dry.rgb;
    place.far = 0.0; // son sol a la même couleur moyenne (fragmentLawnGround)
    place.meadow = float3(0.0);
    return LawnBladeVertex(k, index, segments, turn, blade, place);
}

[shader("vertex")]
LawnVertexOutput vertexLawn(uint vertex : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID)
{
    return LawnVertex(vertex, lawnInstances[instance], false);
}

[shader("vertex")]
LawnVertexOutput vertexLawnDirect(uint vertex : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID)
{
    return LawnVertex(vertex, lawnInstances[instance], true);
}

[shader("fragment")]
GBufferOutput fragmentLawn(LawnVertexOutput input)
{
    return LawnPixel(input);
}

[shader("fragment")]
GBufferOutput fragmentLawnGeometry(LawnVertexOutput input)
{
    return LawnPixelGeometry(input);
}

struct LawnGroundOutput
{
    float4 position : SV_Position;
    float2 place : PLACE;
    float3 worldPosition : POSITION;
};

// Grille du sol, serrée autour de la caméra (le relief est une formule : ses sommets peuvent glisser dessus).
[shader("vertex")]
LawnGroundOutput vertexLawnGround(uint vertex : SV_VulkanVertexID)
{
    const LawnData l = lawn[0];
    const float2 u = float2(uint2(vertex % (LawnGroundQuads + 1), vertex / (LawnGroundQuads + 1))) * (2.0 / float(LawnGroundQuads)) - 1.0;
    const float2 eye = clamp(-l.origin.xz, -l.origin.w, l.origin.w);
    LawnGroundOutput output;
    output.place = clamp(eye + 2.0 * l.origin.w * u * (0.06 + 0.94 * u * u), -l.origin.w, l.origin.w);
    output.worldPosition = l.origin.xyz + float3(output.place.x, LawnGround(output.place).y, output.place.y);
    output.position = Transform(frame[0].viewProjection, output.worldPosition);
    return output;
}

[shader("fragment")]
GBufferOutput fragmentLawnGround(LawnGroundOutput input)
{
    const LawnData l = lawn[0];
    const float distance = length(input.worldPosition);
    const float3 patches = LawnPatches(input.place);
    // Grain de la terre et du feutrage, effacé quand il devient plus fin que le pixel.
    const float fine = saturate(1.5 - 40.0 * fwidth(input.place.x + input.place.y));
    const float grain = lerp(0.5, 0.6 * LawnNoise(input.place * 37.0, 51u) + 0.4 * LawnNoise(input.place * 111.0, 52u), fine);
    const float3 earth = l.earth.rgb * lerp(0.6, 1.4, grain);
    // Vu de haut, où il ne reste presque plus de brins, le sol porte seul le dessin des touffes. Chacune garde 3 pixels au
    // moins : plus loin, des touffes deux fois plus grandes, en fondu, au lieu d'un flou.
    const float2 dx = ddx(input.place);
    const float2 dy = ddy(input.place);
    const float pixel = sqrt(max(length(dx), 1.0e-5) * max(length(dy), 1.0e-5));
    const float level = clamp(log2(3.0 * pixel / LawnTuftCell), 0.0, 6.0);
    const float3 tuft = lerp(LawnPaintedTuft(input.place, uint(level)), LawnPaintedTuft(input.place, uint(level) + 1u),
                             smoothstep(0.1, 0.9, frac(level)));
    // La couleur et la clarté moyennes des brins (LawnVertex), celles-ci au cœur des touffes comprises.
    // Plus une touffe peinte est grande, plus elle en vaut de vraies, vertes et sèches : elle tend vers leur mélange.
    const float share = LawnDryShare(patches.z);
    const float dry = lerp(smoothstep(-0.25, 0.25, share - tuft.y), share, saturate(0.45 + 0.12 * level));
    const float2 shade = LawnShade(LawnMeanHeight);
    const float3 mean = lerp(l.green.rgb * float3(1.1, 1.03, 0.9), l.dry.rgb * float3(0.95, 0.92, 0.85), dry)
                        * (0.9 * shade.x * LawnTone(patches.y) * lerp(0.15, 1.8, tuft.x) * lerp(0.7, 1.3, tuft.z));
    // Sous l'herbe : de près un feutrage sombre de la couleur des brins (de la terre claire entre eux la faisait paraître
    // clairsemée, même à 2 000 brins par m²) ; de loin, où il en reste peu, la couleur du pré.
    const float far = LawnFar(distance);
    const float3 thatch = lerp(mean, earth, 0.15) * lerp(0.1, 0.4, grain);
    // Le bord de la terre nue suit les touffes ; un peu d'herbe rase dedans.
    const float cover = saturate(lerp(patches.x, 0.15 + 0.85 * patches.x + (tuft.x - 0.5) * 0.9 * (1.0 - patches.x), far));
    const float3 color = lerp(earth, lerp(thatch, mean, far), cover);
    const float3 up = LawnNormal(LawnGround(input.place));
    if (cover < 0.5) {
        return GBufferResult(float3(0.0), float2(0.0), color, GBufferStandard, up, up,
                             float4(0.0, 1.0, lerp(1.0, 0.6, cover), lerp(0.125, 0.0, cover)));
    }
    // Sous l'herbe, éclairé comme des brins : la lumière traverse et déborde (sinon presque noir face au soleil), et la
    // normale se tourne vers l'œil comme la leur (rasante, elle faisait une bande pâle à l'horizon).
    const float3 normal = normalize(up * 0.8 - input.worldPosition * (0.7 * far / max(distance, 0.01)));
    return GBufferResult(float3(0.0), float2(0.0), color, GBufferGrass, normal, up,
                         float4(0.4, lerp(1.0, 0.55, far), lerp(0.45, shade.y, far), 0.35));
}
