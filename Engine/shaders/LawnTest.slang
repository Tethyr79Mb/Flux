// Pelouse instanciée (essai, LawnTestComponent, LawnTestRenderer.cpp ; scène Rendu/Pelouse) : au lieu de fabriquer
// chaque brin à chaque image (Grass.slang), quelques carrés de pelouse sont fabriqués UNE fois et gardés en mémoire, puis
// répétés.
// 1. computeLawnBlades, seulement quand un réglage change : LawnVariants carrés de LawnPatchSize m, brin par brin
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
// Limites de l'essai : pelouse à plat (translation seule de l'entité), relief en formule, sans collision ni ombre portée.

#include "MeshCulling.slang"

static const uint LawnMaxBlades = 8192;  // par carré (LawnTestRenderer::MaxBlades)
static const uint LawnBladeWords = 3;    // float4 par brin
static const float LawnPatchSize = 2.0;  // m (LawnTestRenderer::PatchSize)
static const uint LawnLods = 12;         // LawnTestRenderer::Lods
static const uint LawnCullGroup = 64;
static const float LawnFadeShare = 0.15; // dernière part de la portée où les brins rapetissent
static const float LawnMaxWiden = 8.0;
static const uint LawnGroundQuads = 256; // LawnTestRenderer::GroundQuads

// Doit correspondre à LawnFrame dans LawnTestRenderer.cpp.
struct LawnData
{
    float4 origin;    // xyz : centre de la pelouse relatif à la caméra ; w : demi-côté (m)
    float4 blade;     // brins par carré ; hauteur (m) ; largeur (m) ; désordre (0 à 1)
    float4 distances; // tous les brins jusque-là ; portée ; vent jusque-là (m) ; force du vent
    float4 relief;    // hauteur (m) ; 2 pi / longueur d'onde ; terre nue ; part de brins secs
    float4 green;     // couleurs linéaires
    float4 dry;
    float4 earth;
    float4 tuft;      // brins par touffe ; rayon du pied (m)
    int4 cells;       // première case (x, z) ; cases par rangée ; cases en tout
    uint4 counts;     // variantes ; instances par niveau au plus
    // Par niveau : indices, premier indice, brins, segments.
    uint4 lods[LawnLods];
};

struct LawnInstance
{
    float2 center;  // dans la pelouse (m)
    uint code;      // variante | quart de tour << 8 | miroir << 10 | niveau << 16
    uint cover;     // aux coins (-x-z, +x-z, -x+z, +x+z), 8 bits chacun : part de sol couvert d'herbe
    uint height;    // de même : hauteur, de 0,5 à 1,5
    uint dryness;   // de même : part de brins secs
    uint2 unused;
};

[[vk::binding(0, 3)]] StructuredBuffer<LawnData> lawn;
// Mêmes buffers en écriture (calcul) et en lecture (sommets) : un vertex shader ne déclare pas de buffer inscriptible.
[[vk::binding(1, 3)]] RWStructuredBuffer<float4> bladesOut;
[[vk::binding(2, 3)]] StructuredBuffer<float4> blades;
[[vk::binding(3, 3)]] RWStructuredBuffer<uint> commandsOut; // RHI::DrawIndexedCommand, une par niveau
[[vk::binding(4, 3)]] RWStructuredBuffer<LawnInstance> instancesOut;
[[vk::binding(5, 3)]] StructuredBuffer<LawnInstance> lawnInstances;

// ---- Terrain et taches : fonctions de la place seule.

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

uint LawnHash(int2 cell, uint salt)
{
    return GroundHash(uint(cell.x) * 0x8DA6B343u ^ GroundHash(uint(cell.y) * 0xD8163841u + salt));
}

// Bruit de valeur lissé, de 0 à 1.
float LawnNoise(float2 p, uint salt)
{
    const float2 base = floor(p);
    const float2 f = p - base;
    const float2 w = f * f * (3.0 - 2.0 * f);
    const int2 c = int2(base);
    return lerp(lerp(GroundRandom(LawnHash(c, salt)).x, GroundRandom(LawnHash(c + int2(1, 0), salt)).x, w.x),
                lerp(GroundRandom(LawnHash(c + int2(0, 1), salt)).x, GroundRandom(LawnHash(c + int2(1, 1), salt)).x, w.x), w.y);
}

// x : part couverte d'herbe ; y : hauteur (0 à 1) ; z : part de brins secs. Des taches de quelques pas, d'autres plus
// larges : vert et sec se mêlent partout, dans des proportions qui changent.
float3 LawnPatches(float2 p)
{
    const float bare = lawn[0].relief.z;
    const float hole = 0.65 * LawnNoise(p / 4.7, 11u) + 0.35 * LawnNoise(p / 1.9, 12u);
    const float cover = bare <= 0.0 ? 1.0 : smoothstep(bare * 0.8 - 0.06, bare * 0.8 + 0.12, hole);
    const float height = 0.6 * LawnNoise(p / 3.1, 21u) + 0.4 * LawnNoise(p / 13.0, 22u);
    const float spread = 0.5 * LawnNoise(p / 2.6, 31u) + 0.5 * LawnNoise(p / 17.0, 32u);
    const float share = lawn[0].relief.w;
    const float dryness = saturate(share + (spread - 0.5) * 2.4 * min(share, 1.0 - share) + (1.0 - cover) * 0.4);
    return float3(cover, height, dryness);
}

// ---- Brins d'un carré.

struct LawnBlade
{
    float2 root;   // dans le carré, de -LawnPatchSize / 2 à LawnPatchSize / 2 (m)
    float2 side;   // demi-largeur au pied (m), horizontale
    float3 bend;   // point de courbure et pointe (Bézier), depuis le pied (m)
    float3 tip;
    float4 random; // sécheresse, clarté, nuance, couverture
    float shape;   // forme du ruban (LawnLeaf, LawnEar, LawnClover) + place dans la touffe, du cœur (0) au tour (0,99)
};

static const float LawnLeaf = 0.0;   // feuille en pointe
static const float LawnEar = 1.0;    // tige fine portant un épi
static const float LawnClover = 2.0; // queue fine portant une foliole ronde

// Brin `index` de la variante. Tous sauf quelques-uns poussent en touffes : des dizaines de brins sortis du même pied, ceux
// du milieu hauts et droits, ceux du tour plus courts et retombant vers l'extérieur, comme une gerbe. Le brin appartient à la
// touffe index % touffes : éclaircir de loin (les premiers rangs gardés) dégarnit donc toutes les touffes également.
LawnBlade MakeLawnBlade(uint variant, uint index)
{
    const LawnData l = lawn[0];
    const uint h0 = GroundHash(index * 0x9E3779B9u ^ GroundHash(variant + 0x6A09E667u));
    const uint h1 = GroundHash(h0 + 0x3C6EF372u);
    const uint h2 = GroundHash(h1 + 0x510E527Fu);
    const uint h3 = GroundHash(h2 + 0x9B05688Cu);
    const float2 r0 = GroundRandom(h0);
    const float2 r1 = GroundRandom(h1);
    const float2 r2 = GroundRandom(h2);
    const float2 r3 = GroundRandom(h3);
    const float disorder = l.blade.w;

    // Une touffe par case d'une grille, déplacée au hasard dans la sienne : ni trou ni tas. Prises dans le désordre (nombre
    // premier) : de très loin, où il reste moins d'un brin par touffe, le carré ne se vide pas d'un seul côté.
    const uint side = max(uint(sqrt(l.blade.x / l.tuft.x) + 0.5), 1u);
    const uint cell = ((index % (side * side)) * 7919u) % (side * side);
    const uint seed = GroundHash(cell * 0x85EBCA6Bu ^ GroundHash(variant * 0xC2B2AE35u + 7u));
    const float2 jitter = GroundRandom(seed);
    const float2 shape = GroundRandom(seed + 1u);
    const float2 nature = GroundRandom(seed + 2u);
    const float2 center = (float2(cell % side, cell / side) + lerp(0.08, 0.92, jitter)) / float(side);
    const float size = lerp(0.75, 1.4, shape.x * shape.x); // peu de grosses, beaucoup de petites

    // Quatre sortes de touffes : fine et souple, large et ouverte, paille à épis, trèfle.
    const float kind = GroundRandom(seed + 3u).x;
    const bool fine = kind < 0.45;
    const bool straw = kind >= 0.78 && kind < 0.88;
    const bool clover = kind >= 0.88;
    const float3 kindScale = fine ? float3(0.7, 1.0, 1.0)         // largeur, hauteur, ouverture
                             : straw ? float3(0.75, 1.3, 0.65)
                             : clover ? float3(1.0, 0.45, 1.2)
                                      : float3(1.35, 0.85, 1.15);

    const float around = r0.x * 6.2831853;
    const float rim = sqrt(r0.y); // du milieu (0) au tour (1) du pied
    float2 root = (center - 0.5) * LawnPatchSize + float2(cos(around), sin(around)) * (rim * size * l.tuft.y);
    float angle = around + (r1.x - 0.5) * lerp(0.5, 2.2, disorder);
    float lean = lerp(0.06, 0.55 + 0.75 * disorder, rim * lerp(0.6, 1.0, r1.y)) * kindScale.z; // radians depuis la verticale
    float height = l.blade.y * size * kindScale.y * lerp(1.15, 0.8, rim) * lerp(0.7, 1.15, r2.x);
    // Quelques brins couchés entre les touffes : le feutrage, sans quoi chacune semblerait plantée sur un sol lisse.
    const bool loose = GroundRandom(h3 + 0x2545F491u).x < 0.2;
    if (loose) {
        root = (r0 - 0.5) * LawnPatchSize;
        lean = lerp(1.05, 1.4, r1.y);
        height = l.blade.y * lerp(0.4, 0.8, r2.x);
    }
    LawnBlade blade;
    blade.root = root;
    blade.shape = 0.99 * (loose ? 0.3 : rim);
    if (clover && !loose) {
        blade.shape += LawnClover;
    } else if (straw && !loose && r3.x < 0.22) {
        blade.shape += LawnEar;
        height *= 1.2;
        lean *= 0.6;
    }
    const float2 direction = float2(cos(angle), sin(angle));
    const float early = lean * 0.3; // le bas presque droit, la pointe qui retombe : le brin s'arque
    blade.bend = float3(direction.x * sin(early), cos(early), direction.y * sin(early)) * (height * 0.6);
    blade.tip = float3(direction.x * sin(lean), cos(lean), direction.y * sin(lean)) * height;
    if (blade.shape >= LawnClover) {
        // La queue monte, la foliole s'étale à plat.
        blade.bend = float3(direction.x * 0.1, 1.0, direction.y * 0.1) * height;
        blade.tip = float3(direction.x * 0.75, 0.85 + 0.2 * r1.y, direction.y * 0.75) * height;
    }
    // Ruban vrillé au hasard, pas toujours à plat sur sa courbure.
    const float twist = angle + 1.5707963 + (r2.y - 0.5) * 1.4;
    blade.side = float2(cos(twist), sin(twist)) * (0.5 * l.blade.z * kindScale.x * lerp(0.6, 1.4, r3.x));
    // Une touffe est surtout verte ou surtout sèche, plus ou moins claire, là ou absente d'un seul tenant.
    blade.random = float4(lerp(nature.x, r3.y, 0.5), lerp(shape.y, GroundRandom(h3 ^ 0x68E31DA4u).x, 0.6),
                          lerp(nature.y, GroundRandom(h3 ^ 0x68E31DA4u).y, 0.4), jitter.x);
    if (!loose) {
        blade.random.x = clover ? 1.0 : straw ? blade.random.x * 0.35 : blade.random.x;
    }
    return blade;
}

// Grandes taches plus claires et plus foncées : sans elles, une pelouse lointaine n'est qu'un grain régulier.
float LawnTone(float height)
{
    return lerp(0.6, 1.35, height);
}

// Au loin (0 : de près, 1), un brin élargi en vaut des dizaines : il prend leur clarté moyenne, celle que prend aussi le sol
// (fragmentLawnGround). Sinon, vus d'en haut, les pieds sombres des derniers brins piquaient de noir un sol plus clair.
float LawnFar(float distance)
{
    return smoothstep(lawn[0].distances.x, 6.0 * lawn[0].distances.x, distance);
}

static const float LawnMeanHeight = 0.55; // hauteur relative dont l'ombre (LawnShade) vaut la moyenne d'un brin

// Pied dans l'ombre des voisins, pointe en pleine lumière : x pour la couleur, y pour la lumière du ciel.
float2 LawnShade(float height)
{
    return float2(lerp(0.08, 1.0, smoothstep(0.0, 0.85, height)), lerp(0.15, 0.9, height));
}

// Part de brins secs que donnent MakeLawnBlade et LawnVertex pour une sécheresse locale : la paille d'abord, le trèfle jamais.
float LawnDryShare(float dryness)
{
    const float wet = 1.0 - dryness;
    const float leaves = dryness < 0.5 ? 2.0 * dryness * dryness : 1.0 - 2.0 * wet * wet;
    return 0.1 * saturate(4.5 * dryness) + 0.78 * leaves;
}

uint PackCorners(float4 v)
{
    const uint4 b = uint4(saturate(v) * 255.0 + 0.5);
    return b.x | (b.y << 8) | (b.z << 16) | (b.w << 24);
}

float4 UnpackCorners(uint v)
{
    return float4(uint4(v, v >> 8, v >> 16, v >> 24) & 255u) * (1.0 / 255.0);
}

float AtCorners(uint packed, float2 f)
{
    const float4 v = UnpackCorners(packed);
    return lerp(lerp(v.x, v.y, f.x), lerp(v.z, v.w, f.x), f.y);
}

LawnBlade ReadLawnBlade(uint variant, uint index)
{
    const uint at = (variant * LawnMaxBlades + index) * LawnBladeWords;
    const float4 a = blades[at];
    const float4 b = blades[at + 1];
    const float4 c = blades[at + 2];
    LawnBlade blade;
    blade.root = a.xy;
    blade.side = a.zw;
    blade.bend = b.xyz;
    blade.tip = c.xyz;
    blade.random = UnpackCorners(asuint(b.w));
    blade.shape = c.w;
    return blade;
}

// SV_GroupID.y : la variante.
[shader("compute")]
[numthreads(LawnCullGroup, 1, 1)]
void computeLawnBlades(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= uint(lawn[0].blade.x)) {
        return;
    }
    const LawnBlade blade = MakeLawnBlade(id.y, id.x);
    const uint at = (id.y * LawnMaxBlades + id.x) * LawnBladeWords;
    bladesOut[at] = float4(blade.root, blade.side);
    bladesOut[at + 1] = float4(blade.bend, asfloat(PackCorners(blade.random)));
    bladesOut[at + 2] = float4(blade.tip, blade.shape);
}

// ---- Choix des carrés.

// Part des brins gardés à cette distance : tous jusqu'à distances.x, puis distance^-1,5, chacun élargi d'autant
// (LawnWiden) ; les derniers rapetissent au bout de la portée. Comme GrassKeep.
float LawnKeep(float distance)
{
    const float4 d = lawn[0].distances;
    return min(pow(d.x / max(distance, 1.0e-3), 1.5), 1.0) * smoothstep(d.y, (1.0 - LawnFadeShare) * d.y, distance);
}

float LawnWiden(float keep)
{
    return min(1.0 / max(keep, 0.02), LawnMaxWiden);
}

// Un peu plus que `keep` : ceux qui rapetissent avant de partir.
float LawnKept(float keep)
{
    return min(keep * 1.25, 1.0);
}

[shader("compute")]
[numthreads(LawnLods, 1, 1)]
void computeLawnClear(uint id : SV_GroupIndex)
{
    commandsOut[id * 5] = lawn[0].lods[id].x;
    commandsOut[id * 5 + 1] = 0;
    commandsOut[id * 5 + 2] = lawn[0].lods[id].y;
    commandsOut[id * 5 + 3] = 0;
    commandsOut[id * 5 + 4] = id * lawn[0].counts.y;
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
    const float2 center = (float2(cell) + 0.5) * LawnPatchSize;
    if (any(abs(center) > l.origin.w)) {
        return;
    }
    const float3 ground = LawnGround(center);
    const float3 position = l.origin.xyz + float3(center.x, ground.y, center.y);
    // Demi-diagonale du carré sur sa pente, plus un brin.
    const float radius = 0.7072 * LawnPatchSize * sqrt(1.0 + dot(ground.xz, ground.xz)) + 3.5 * l.blade.y + 2.0 * l.tuft.y;
    const float nearest = max(length(position) - radius, 0.0);
    if (nearest >= l.distances.y || !InView(position, radius)) {
        return;
    }
    const float h = 0.5 * LawnPatchSize;
    const float3 c0 = LawnPatches(center + float2(-h, -h));
    const float3 c1 = LawnPatches(center + float2(h, -h));
    const float3 c2 = LawnPatches(center + float2(-h, h));
    const float3 c3 = LawnPatches(center + float2(h, h));
    const float4 cover = float4(c0.x, c1.x, c2.x, c3.x);
    if (all(cover < 0.02)) {
        return;
    }
    // Le niveau le plus léger qui a encore tous les brins gardés au point le plus proche ; 3 segments (le premier niveau)
    // seulement à quelques mètres, où l'arc se voit.
    const float wanted = LawnKept(LawnKeep(nearest)) * l.blade.x;
    if (wanted < 1.0 && nearest > l.distances.x) {
        return;
    }
    uint lod = nearest < 5.0 ? 0u : 1u;
    while (lod > 0u && lod + 1u < LawnLods && float(l.lods[lod + 1u].z) >= wanted) {
        ++lod;
    }
    uint slot;
    InterlockedAdd(commandsOut[lod * 5 + 1], 1, slot);
    const uint random = LawnHash(cell, 41u);
    LawnInstance instance;
    instance.center = center;
    instance.code = (random % l.counts.x) | (((random >> 8) & 7u) << 8) | (lod << 16);
    instance.cover = PackCorners(cover);
    instance.height = PackCorners(float4(c0.y, c1.y, c2.y, c3.y));
    instance.dryness = PackCorners(float4(c0.z, c1.z, c2.z, c3.z));
    instance.unused = uint2(0);
    instancesOut[lod * l.counts.y + slot] = instance;
}

// ---- Dessin.

struct LawnVertexOutput
{
    float4 position : SV_Position;
    float3 worldPosition : POSITION; // relatif à la caméra
    float4 normalAcross : NORMAL;    // w : place sur la largeur, de -1 à 1
    float4 tintHeight : TINT;        // rgb : couleur du brin ; a : hauteur relative
    nointerpolation float3 side : SIDE;
};

// Quart de tour (bits 0 et 1) et miroir (bit 2) : le carré retombe exactement sur sa case.
float2 LawnTurn(float2 p, uint turn)
{
    if ((turn & 4u) != 0) {
        p.x = -p.x;
    }
    if ((turn & 2u) != 0) {
        p = -p;
    }
    return (turn & 1u) != 0 ? float2(-p.y, p.x) : p;
}

LawnVertexOutput LawnNothing()
{
    LawnVertexOutput output;
    output.position = float4(0.0, 0.0, 0.0, 1.0);
    output.worldPosition = float3(0.0);
    output.normalAcross = float4(0.0, 1.0, 0.0, 0.0);
    output.tintHeight = float4(0.0);
    output.side = float3(1.0, 0.0, 0.0);
    return output;
}

LawnVertexOutput LawnVertex(uint vertex, LawnInstance instance, bool direct)
{
    const LawnData l = lawn[0];
    const uint segments = l.lods[instance.code >> 16].w;
    const uint perBlade = 2 * segments + 1;
    const uint index = vertex / perBlade;
    const uint k = vertex % perBlade;
    const uint variant = instance.code & 255u;
    LawnBlade blade = direct ? MakeLawnBlade(variant, index) : ReadLawnBlade(variant, index);
    const uint turn = (instance.code >> 8) & 7u;
    const float2 inPatch = LawnTurn(blade.root, turn);
    const float2 place = instance.center + inPatch;
    const float2 f = saturate(inPatch / LawnPatchSize + 0.5); // un pied de touffe déborde un peu du carré

    const float3 ground = LawnGround(place);
    // Pied 1 cm sous le sol : pas de jour sous le brin entre deux sommets du sol.
    const float3 root = l.origin.xyz + float3(place.x, ground.y - 0.01, place.y);
    const float distance = length(root);
    const float keep = LawnKeep(distance);
    const float rank = (float(index) + 0.5) / l.blade.x;
    float grow = saturate((LawnKept(keep) - rank) / max(0.25 * keep, 1.0e-4));
    if (keep >= 1.0) {
        grow = 1.0;
    }
    // Plus courts, puis absents, au bord de la terre nue.
    grow *= saturate((AtCorners(instance.cover, f) - blade.random.w * 0.9) * 4.0);
    if (grow < 0.05) {
        return LawnNothing();
    }
    const float scale = grow * lerp(0.6, 1.4, AtCorners(instance.height, f));
    float3 bend = float3(LawnTurn(blade.bend.xz, turn), blade.bend.y).xzy * scale;
    float3 tip = float3(LawnTurn(blade.tip.xz, turn), blade.tip.y).xzy * scale;
    // Vent, près de la caméra seulement : rien à calculer au-delà, et effacé en fondu avant.
    const float windShare = smoothstep(l.distances.z, 0.6 * l.distances.z, distance) * l.distances.w;
    if (windShare > 0.0) {
        const float time = frame[0].cameraForward.w;
        const float wave = sin(dot(place, float2(0.9, 0.55)) - time * 1.7) * 0.5 + 0.5;
        const float gust = sin(dot(place, float2(0.17, -0.11)) - time * 0.45) * 0.5 + 0.5;
        const float flutter = sin(time * 5.0 + blade.random.y * 40.0) * 0.12;
        const float push = windShare * (0.15 + 0.85 * wave * gust + flutter);
        const float reach = length(tip) * push;
        const float2 direction = float2(0.88, 0.47);
        tip.xz += direction * reach;
        tip.y -= 0.35 * reach * push;
        bend.xz += direction * (0.35 * reach);
    }
    // Le long de la pente.
    tip.y += dot(ground.xz, tip.xz);
    bend.y += dot(ground.xz, bend.xz);
    const float2 side2 = LawnTurn(blade.side, turn) * (sqrt(grow) * LawnWiden(keep));
    const float3 side = float3(side2.x, dot(ground.xz, side2), side2.y);

    const bool end = k >= 2 * segments;
    // Épi et foliole tiennent dans le haut du ruban : la tige d'un seul tenant, les autres étages pour eux.
    const bool leaf = blade.shape < LawnEar;
    const bool ear = !leaf && blade.shape < LawnClover;
    const uint level = k / 2;
    float t = end ? 1.0 : float(level) / float(segments);
    float width = 1.0 - 0.55 * t * t;
    if (!leaf) {
        if (!end && level > 0u) {
            t = level + 1u == segments ? (ear ? 0.84 : 0.8) : (ear ? 0.7 : 0.6);
        }
        width = level > 0u && level + 1u == segments ? (ear ? 1.3 : 2.6) : (segments == 1u ? 1.0 : 0.35);
    }
    const float across = end ? 0.0 : ((k & 1u) == 0 ? -1.0 : 1.0);
    const float3 center = root + 2.0 * t * (1.0 - t) * bend + t * t * tip;
    LawnVertexOutput output;
    output.worldPosition = center + side * (across * width);
    output.position = Transform(frame[0].viewProjection, output.worldPosition);
    // Normale au pied du calcul (la pointe et le bas du brin s'éclairent un peu différemment), penchée vers le ciel : debout
    // face à un soleil bas, les brins sortiraient sinon bien plus sombres que le sol.
    const float3 along = lerp(bend, tip - bend, t);
    const float3 sideDirection = normalize(side);
    float3 facing = normalize(cross(sideDirection, along) + 1.0e-6);
    facing = dot(facing, root) > 0.0 ? -facing : facing;
    // Penchée aussi du côté où le brin retombe, donc vers l'extérieur de sa touffe : un flanc au soleil, l'autre à l'ombre,
    // et la touffe se lit comme un volume.
    const float far = LawnFar(distance);
    const float3 outward = float3(tip.x, 0.0, tip.z) / max(length(tip), 1.0e-4);
    output.normalAcross = float4(normalize(facing * 0.7 + LawnNormal(ground) * 0.8 + outward * (0.9 - 0.5 * far)), across);
    // Vert ou sec, brin par brin selon la part locale : les deux se mêlent comme dans une vraie pelouse. Les verts
    // hésitent entre le jaune et le bleu, les secs entre paille et brun.
    const float dryness = AtCorners(instance.dryness, f);
    const float isDry = smoothstep(-0.08, 0.08, dryness - blade.random.x);
    const float3 green = l.green.rgb * lerp(float3(0.75, 0.95, 1.05), float3(1.45, 1.12, 0.75), blade.random.z);
    const float3 straw = l.dry.rgb * lerp(float3(0.75, 0.68, 0.6), float3(1.15, 1.15, 1.1), blade.random.z);
    // Bout jauni même chez les verts.
    const float3 color = lerp(lerp(green, straw, 0.25 * t * t * dryness * 2.0), straw, isDry) * lerp(0.7, 1.3, blade.random.y)
                         * LawnTone(AtCorners(instance.height, f))
                         // Le cœur de la touffe à l'ombre de ses propres brins.
                         * lerp(lerp(0.45, 1.0, frac(blade.shape)), 1.0, lerp(t, 0.7, far));
    output.tintHeight = float4(color, lerp(t, LawnMeanHeight, 0.6 * far));
    output.side = sideDirection;
    return output;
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
    float3 normal = normalize(input.normalAcross.xyz);
    // Deux moitiés pliées sur la nervure (Grass.slang, GrassFold), effacées quand le brin est plus fin que le pixel.
    const float across = input.normalAcross.w;
    const float pixel = max(fwidth(across), 1.0e-3);
    const float facet = clamp(across / max(pixel, 0.05), -1.0, 1.0);
    normal = normalize(normal - input.side * (0.3 * facet * saturate(2.0 - pixel)));
    // Le contraste entre pied et pointe donne la profondeur.
    const float2 shade = LawnShade(input.tintHeight.a);
    const float3 diffuse = input.tintHeight.rgb * shade.x;
    const float occlusion = shade.y;
    return GBufferResult(float3(0.0), float2(0.0), diffuse, GBufferGrass, normal, normal, float4(0.4, 0.55, occlusion, 0.35));
}

// Mesure (« Sol et herbe sans pixels ») : les brins sans leur éclairage, comme fragmentGrassGeometry.
[shader("fragment")]
GBufferOutput fragmentLawnGeometry(LawnVertexOutput input)
{
    const float unused = dot(input.worldPosition + input.normalAcross.xyz + input.side, float3(1.0)) + input.normalAcross.w;
    return GBufferUnlit(input.tintHeight.rgb * (0.3 + 0.7 * input.tintHeight.a) + unused * 1.0e-30);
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

static const float LawnTuftCell = 0.16; // m : une touffe, à la densité par défaut (40 par m²)

// Touffes peintes sur le sol, 2^level fois plus grandes que nature : x, hauteur (0 entre elles, 1 au milieu) ; y et z, le
// hasard de la touffe (sécheresse, clarté).
float3 LawnPaintedTuft(float2 place, uint level)
{
    // Grille tournée d'un angle à chaque taille : alignée, ses rangées se verraient de loin.
    float2 turn;
    sincos(0.6 + 1.1 * float(level), turn.x, turn.y);
    float2 p = float2(turn.y * place.x - turn.x * place.y, turn.x * place.x + turn.y * place.y) / (LawnTuftCell * float(1u << level));
    // Bords déchiquetés : des ronds nets feraient des pastilles.
    p += 0.8 * (float2(LawnNoise(p * 2.7, 81u), LawnNoise(p * 2.7, 82u)) - 0.5);
    const int2 first = int2(floor(p - 0.5));
    float3 best = float3(0.0, 0.5, 0.5);
    for (int k = 0; k < 4; ++k) {
        const int2 cell = first + int2(k & 1, k >> 1);
        const uint seed = LawnHash(cell, 71u + level);
        const float2 a = GroundRandom(seed);
        const float2 b = GroundRandom(seed + 1u);
        const float2 d = p - (float2(cell) + 0.2 + 0.6 * a);
        const float height = saturate(1.0 - dot(d, d) / lerp(0.3, 0.75, b.x)) * lerp(0.6, 1.0, b.x);
        if (height > best.x) {
            best = float3(height, frac(b.y * 7.0 + a.x), b.y);
        }
    }
    return best;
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
