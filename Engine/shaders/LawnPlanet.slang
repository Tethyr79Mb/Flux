// Pelouse instanciée sur le sol d'une planète (LawnTestComponent sur l'entité de la planète, LawnTestRenderer.cpp) : les
// mêmes carrés de touffes que LawnTest.slang, posés sur les tuiles à la place de l'herbe de Grass.slang.
// 1. computeLawnPlanet, à chaque image, un groupe de 64 mailles de tuile par groupe : une case de pelouse vaut une maille
//    des tuiles les plus fines (1,5 à 3 m) ; une tuile k niveaux plus grossière en a 2^k x 2^k par maille. Une case tient
//    donc dans un seul triangle du sol, ou à cheval sur la diagonale d'une maille, comme ses deux triangles à elle : ses
//    quatre coins suffisent à poser les brins exactement sur le sol dessiné, à tout niveau de détail.
//    Couverture d'herbe, teinte et climat calculés une fois par case (Grass.slang : une fois par brin).
// 2. vertexLawnPlanet : ne lit que son instance, pas les pages de tuiles ; un seul appel indirect dessine tout le pré.
// Variante, taches de hauteur et de paille viennent de la place de la case sur la planète, comptée au niveau le plus fin :
// rien ne change quand une tuile se subdivise.
// Limites : pas de fleurs, pas d'ombre portée, cases cachées derrière une colline pas écartées.

#include "Grass.slang"
#include "Lawn.slang"

struct LawnPlanetInstance
{
    // Coins (x, z) : 00, 10, 11, 01, relatifs à la caméra. Triangles (00, 10, 11) et (00, 11, 01).
    float3 p00;
    uint code;      // LawnCode
    float3 p10;
    uint cover;     // aux coins 00, 10, 01, 11 (PackCorners)
    float3 p11;
    uint height;
    float3 p01;
    uint dryness;
    uint4 normals;  // du sol dans le monde, aux coins 00, 10, 01, 11 (PackTileNormal)
    uint color;     // de l'herbe verte, racine carrée sur 3 x 10 bits
    uint cell;      // place sur la planète, modulo LawnCellWrap : x | z << 16
    uint2 unused;
};

[[vk::binding(5, 3)]] RWStructuredBuffer<LawnPlanetInstance> planetInstancesOut;
[[vk::binding(6, 3)]] StructuredBuffer<LawnPlanetInstance> planetInstances;
// Commandes des tuiles à herbe (GrassMesh.slang) ; params.draw : première du lot.
[[vk::binding(11, 1)]] StructuredBuffer<uint> tileCommands;

// Vert des brins par rapport au pré : la paille mêlée, les bouts jaunis et l'ombre du pied, qui cache le ciel, donc le bleu,
// les tiraient vers l'olive dès 5 m (RX 7700 XT, 2026-12-31 : vert / rouge 1,2 à 1,3, contre 1,4 pour le pré du fond).
static const float3 LawnPlanetGreen = float3(0.88, 1.0, 1.15);
static const int LawnCellWrap = 4096;    // cases : les taches ne perdent pas de précision loin du coin de la face
static const uint LawnMaxSplit = 3;      // 2^3 cases par maille : tuiles de 320 m (PlanetTileDraws::GrassMaxTileEdge)
static const float LawnPlanetShade = 0.75; // le pré garde la clarté du sol qui le prolonge (GrassMeadowShade)

uint PackLawnColor(float3 color)
{
    const uint3 q = uint3(sqrt(saturate(color)) * 1023.0 + 0.5);
    return q.x | (q.y << 10) | (q.z << 20);
}

float3 UnpackLawnColor(uint packed)
{
    const float3 root = float3(uint3(packed, packed >> 10, packed >> 20) & 1023u) * (1.0 / 1023.0);
    return root * root;
}

// Position sur la case (f, de 0 à 1) entre ses quatre coins, sur ses deux triangles.
float3 LawnOnCell(float3 p00, float3 p10, float3 p11, float3 p01, float2 f)
{
    return f.x >= f.y ? p00 + f.x * (p10 - p00) + f.y * (p11 - p10)
                      : p00 + f.x * (p11 - p01) + f.y * (p01 - p00);
}

[shader("compute")]
[numthreads(LawnCullGroup, 1, 1)]
void computeLawnPlanet(uint3 group : SV_GroupID, uint thread : SV_GroupIndex)
{
    const LawnData l = lawn[0];
    const uint command = (params.draw + group.y) * 5;
    const uint firstVertex = (tileCommands[command + 3] >> GrassVertexShift) * GrassTileVertices;
    const uint draw = tileCommands[command + 4] >> GrassInstanceShift;
    const uint quarter = tileCommands[command + 2];
    const DrawData d = draws[draw];
    const uint quadIndex = group.x * LawnCullGroup + thread;
    const uint2 quad = uint2(quadIndex % GrassTileQuads, quadIndex / GrassTileQuads);
    const uint half = GrassTileQuads / 2;
    if (quarter != 0 && uint(quad.x >= half) + 2 * uint(quad.y >= half) != quarter - 1) {
        return;
    }
    const uint a = quad.y * GrassTileSide + quad.x;
    const uint corners[4] = { a, a + 1, a + GrassTileSide + 1, a + GrassTileSide };
    float3 local[4];
    float3 eye[4];
    float3 normal[4];
    for (uint i = 0; i < 4; ++i) {
        local[i] = ReadGrassPosition(draw, firstVertex, corners[i]);
        eye[i] = Transform(d.world, local[i]).xyz;
        normal[i] = ReadGrassNormal(draw, firstVertex, corners[i]);
    }
    const float reach = 3.5 * l.blade.y + 2.0 * l.tuft.y; // un brin au bord de sa case
    const float3 middle = 0.25 * (eye[0] + eye[1] + eye[2] + eye[3]);
    const float radius = max(max(length(eye[0] - middle), length(eye[1] - middle)), max(length(eye[2] - middle), length(eye[3] - middle)));
    // Écrit à l'endroit : une position non finie (sommets pas encore calculés) écarte la maille.
    if (!(length(middle) - radius - reach < l.distances.y) || !InView(middle, radius + reach)) {
        return;
    }
    const uint planetIndex = asuint(d.rim.w);
    const PlanetData planet = frame[0].planets[planetIndex];
    const float4 climate = GrassClimate(draw, firstVertex, a, local[0]);
    const float3 base = GrassBaseColor(planet) * LawnPlanetShade;

    // d.emissive.xyz : première case de la tuile sur la face, et son nombre de niveaux au-dessus du plus fin (bits).
    const uint split = min(asuint(d.emissive.z), LawnMaxSplit);
    const uint side = 1u << split;
    const int2 origin = int2(asuint(d.emissive.x), asuint(d.emissive.y)) + int2(quad << split);
    for (uint n = 0; n < side * side; ++n) {
        const uint2 at = uint2(n & (side - 1), n >> split);
        const float2 low = float2(at) / float(side);
        const float2 high = float2(at + 1) / float(side);
        const float3 p00 = LawnOnCell(eye[0], eye[1], eye[2], eye[3], low);
        const float3 p10 = LawnOnCell(eye[0], eye[1], eye[2], eye[3], float2(high.x, low.y));
        const float3 p11 = LawnOnCell(eye[0], eye[1], eye[2], eye[3], high);
        const float3 p01 = LawnOnCell(eye[0], eye[1], eye[2], eye[3], float2(low.x, high.y));
        const float3 center = 0.5 * (p00 + p11);
        const float around = 0.5 * max(length(p11 - p00), length(p10 - p01)) + reach;
        const float nearest = max(length(center) - around, 0.0);
        if (nearest >= l.distances.y || !InView(center, around)) {
            continue;
        }
        const uint lod = LawnChooseLod(nearest);
        if (lod >= LawnLods) {
            continue;
        }
        const int2 cell = origin + int2(at);
        const int2 wrapped = cell & (LawnCellWrap - 1);
        // Aux quatre coins, 00, 10, 01, 11 : ce que le sol montre d'herbe là, comme fragmentPlanet.
        float4 cover;
        float4 height;
        float4 dryness;
        uint4 normals;
        float3 tint = float3(0.0);
        for (uint k = 0; k < 4; ++k) {
            const uint2 step = uint2(k & 1u, k >> 1);
            const float2 f = lerp(low, high, float2(step));
            const float3 p = LawnOnCell(local[0], local[1], local[2], local[3], f);
            const float3 up = normalize(LawnOnCell(normal[0], normal[1], normal[2], normal[3], f));
            const float3 onPlanet = d.rim.xyz + p;
            const float altitude = length(onPlanet);
            const GroundCover ground = GetGroundCover(planet, onPlanet, dot(up, onPlanet) / altitude, altitude - planet.shape.x, climate.xyz,
                                                      GrassRiverBedAt(firstVertex, float2(quad) + f), climate.w, length(center));
            const bool flooded = planet.water.w > 0.0 && altitude < planet.water.w;
            const float3 patches = LawnPatches(float2(wrapped + int2(step)) * l.tuft.z);
            cover[k] = flooded ? 0.0 : saturate(GrassShare(ground) * 1.5); // comme la couleur du pré (PlanetGBuffer)
            height[k] = patches.y;
            dryness[k] = patches.z;
            normals[k] = PackTileNormal(normalize(d.normal[0].xyz * up.x + d.normal[1].xyz * up.y + d.normal[2].xyz * up.z));
            tint += 0.25 * GrassDryTint(ground, 0.0) * (0.9 + ground.macro * 0.4)
                  * GroundMacroTint(planet, onPlanet, ground.macro, length(center));
        }
        uint slot;
        if (all(cover < 0.02) || !LawnAddInstance(lod, slot)) {
            continue;
        }
        LawnPlanetInstance instance;
        instance.p00 = p00;
        instance.code = LawnCode(cell, lod);
        instance.p10 = p10;
        instance.cover = PackCorners(cover);
        instance.p11 = p11;
        instance.height = PackCorners(height);
        instance.p01 = p01;
        instance.dryness = PackCorners(dryness);
        instance.normals = normals;
        instance.color = PackLawnColor(base * tint);
        instance.cell = uint(wrapped.x) | (uint(wrapped.y) << 16);
        instance.unused = uint2(0);
        planetInstancesOut[slot] = instance;
    }
}

[shader("vertex")]
LawnVertexOutput vertexLawnPlanet(uint vertex : SV_VulkanVertexID, uint instanceIndex : SV_VulkanInstanceID)
{
    const LawnData l = lawn[0];
    const LawnPlanetInstance instance = planetInstances[instanceIndex];
    const uint segments = l.lods[instance.code >> 16].w;
    const uint perBlade = 2 * segments + 1;
    const uint index = vertex / perBlade;
    const uint turn = (instance.code >> 8) & 7u;
    const LawnBlade blade = ReadLawnBlade(instance.code & 255u, index);
    const float2 inPatch = LawnTurn(blade.root, turn);
    const float2 on = inPatch / l.tuft.z + 0.5;
    const float2 f = saturate(on); // un pied de touffe déborde un peu du carré
    LawnPlace place;
    const float3 normal = lerp(lerp(UnpackTileNormal(instance.normals.x), UnpackTileNormal(instance.normals.y), f.x),
                               lerp(UnpackTileNormal(instance.normals.z), UnpackTileNormal(instance.normals.w), f.x), f.y);
    place.normal = normalize(normal);
    // Les brins poussent surtout vers le ciel, un peu selon la pente (comme MakeGrassBlade).
    place.axisY = normalize(lerp(place.normal, l.up.xyz, 0.6));
    place.root = LawnOnCell(instance.p00, instance.p10, instance.p11, instance.p01, on) - 0.01 * place.axisY;
    place.axisX = normalize(instance.p10 - instance.p00);
    place.axisZ = normalize(instance.p01 - instance.p00);
    place.ground = (float2(instance.cell & 0xFFFFu, instance.cell >> 16) + on) * l.tuft.z;
    place.cover = AtCorners(instance.cover, f);
    place.height = AtCorners(instance.height, f);
    place.dryness = AtCorners(instance.dryness, f);
    const float3 green = UnpackLawnColor(instance.color);
    place.green = green * LawnPlanetGreen;
    place.straw = l.dry.rgb;
    // Vers la portée, la couleur et la lumière du pré qui continue au-delà (PlanetGBuffer), sans la paille ni le jaune des
    // brins : sinon la pelouse s'arrête sur une limite olive.
    const float distance = length(place.root);
    place.far = smoothstep(0.25, 0.85, distance / l.distances.y);
    place.meadow = green / LawnPlanetShade * MeadowLight(distance, saturate(dot(place.root, frame[0].toSun.xyz) / max(distance, 1.0e-3)));
    return LawnBladeVertex(vertex % perBlade, index, segments, turn, blade, place);
}

[shader("fragment")]
GBufferOutput fragmentLawnPlanet(LawnVertexOutput input)
{
    return LawnPixel(input);
}

[shader("fragment")]
GBufferOutput fragmentLawnPlanetGeometry(LawnVertexOutput input)
{
    return LawnPixelGeometry(input);
}
