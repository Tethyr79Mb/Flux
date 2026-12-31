// Pelouse instanciée, ce que partagent la pelouse à plat (LawnTest.slang) et celle des planètes (LawnPlanet.slang) : les
// carrés de touffes gardés en mémoire, leurs niveaux de détail, le sommet et le pixel d'un brin. Inclus après
// MeshCulling.slang. L'emplacement 0 du groupe 3 est à la page de tuiles des planètes (Grass.slang).

static const uint LawnMaxBlades = 18432; // par carré (LawnTestRenderer::MaxBlades)
static const uint LawnBladeWords = 3;    // float4 par brin
static const uint LawnLods = 16;         // LawnTestRenderer::Lods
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
    float4 tuft;      // brins par touffe ; rayon du pied (m) ; côté d'un carré (m)
    float4 up;        // planète : la verticale sous la caméra, dans le monde
    int4 cells;       // pelouse à plat : première case (x, z) ; cases par rangée ; cases en tout
    uint4 counts;     // variantes
    // Par niveau : indices, premier indice, brins, segments.
    uint4 lods[LawnLods];
    // Par niveau : sa première instance, et combien il en tient.
    uint4 places[LawnLods];
};

[[vk::binding(1, 3)]] StructuredBuffer<LawnData> lawn;
// Mêmes buffers en écriture (calcul) et en lecture (sommets) : un vertex shader ne déclare pas de buffer inscriptible.
[[vk::binding(2, 3)]] RWStructuredBuffer<float4> bladesOut;
[[vk::binding(3, 3)]] StructuredBuffer<float4> blades;
[[vk::binding(4, 3)]] RWStructuredBuffer<uint> commandsOut; // RHI::DrawIndexedCommand, une par niveau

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
    float2 root;   // dans le carré, 0 en son milieu (m)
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
    float2 root = (center - 0.5) * lawn[0].tuft.z + float2(cos(around), sin(around)) * (rim * size * l.tuft.y);
    float angle = around + (r1.x - 0.5) * lerp(0.5, 2.2, disorder);
    float lean = lerp(0.06, 0.55 + 0.75 * disorder, rim * lerp(0.6, 1.0, r1.y)) * kindScale.z; // radians depuis la verticale
    float height = l.blade.y * size * kindScale.y * lerp(1.15, 0.8, rim) * lerp(0.7, 1.15, r2.x);
    // Quelques brins couchés entre les touffes : le feutrage, sans quoi chacune semblerait plantée sur un sol lisse.
    const bool loose = GroundRandom(h3 + 0x2545F491u).x < 0.2;
    if (loose) {
        root = (r0 - 0.5) * lawn[0].tuft.z;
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

// Niveau d'un carré dont le point le plus proche est à `nearest` : le plus léger qui a encore tous les brins gardés là ;
// 3 segments (le premier niveau) seulement à quelques mètres, où l'arc se voit. LawnLods : aucun brin, rien à dessiner.
uint LawnChooseLod(float nearest)
{
    const LawnData l = lawn[0];
    const float wanted = LawnKept(LawnKeep(nearest)) * l.blade.x;
    if (wanted < 1.0 && nearest > l.distances.x) {
        return LawnLods;
    }
    uint lod = nearest < 5.0 ? 0u : 1u;
    while (lod > 0u && lod + 1u < LawnLods && float(l.lods[lod + 1u].z) >= wanted) {
        ++lod;
    }
    return lod;
}

// Place d'une instance de plus dans son niveau ; faux s'il est plein (son compte s'arrête alors à places.y).
bool LawnAddInstance(uint lod, out uint slot)
{
    const uint4 places = lawn[0].places[lod];
    const uint most = places.y;
    InterlockedAdd(commandsOut[lod * 5 + 1], 1u, slot);
    if (slot >= most) {
        InterlockedAdd(commandsOut[lod * 5 + 1], 0xFFFFFFFFu);
        return false;
    }
    slot += places.x;
    return true;
}

// Variante, quart de tour et miroir d'une case, tirés de sa place ; niveau.
uint LawnCode(int2 cell, uint lod)
{
    const uint random = LawnHash(cell, 41u);
    return (random % lawn[0].counts.x) | (((random >> 8) & 7u) << 8) | (lod << 16);
}

[shader("compute")]
[numthreads(LawnLods, 1, 1)]
void computeLawnClear(uint id : SV_GroupIndex)
{
    commandsOut[id * 5] = lawn[0].lods[id].x;
    commandsOut[id * 5 + 1] = 0;
    commandsOut[id * 5 + 2] = lawn[0].lods[id].y;
    commandsOut[id * 5 + 3] = 0;
    commandsOut[id * 5 + 4] = lawn[0].places[id].x;
}

// ---- Dessin.

struct LawnVertexOutput
{
    float4 position : SV_Position;
    float3 worldPosition : POSITION; // relatif à la caméra
    float4 normalAcross : NORMAL;    // w : place sur la largeur, de -1 à 1
    float4 tintHeight : TINT;        // rgb : couleur du brin ; a : hauteur relative
    nointerpolation float4 side : SIDE; // w : LawnPlace::far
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
    output.side = float4(1.0, 0.0, 0.0, 0.0);
    return output;
}

// Où pousse le brin, dans le repère de son carré : x et z le long du sol, y vers le haut.
struct LawnPlace
{
    float3 root;     // relatif à la caméra
    float3 axisX;    // les axes du carré dans le monde ; x et z suivent la pente
    float3 axisY;
    float3 axisZ;
    float3 normal;   // du sol
    float2 ground;   // place sur le sol (m), pour le vent
    float cover;     // part d'herbe, hauteur (0 à 1), sécheresse en ce point
    float height;
    float dryness;
    float3 green;    // couleurs linéaires
    float3 straw;
    float far;       // 0 : chaque brin sa couleur et sa lumière ; 1 : celles du pré peint au sol (`meadow`)
    float3 meadow;
};

float3 LawnToWorld(LawnPlace place, float3 v)
{
    return place.axisX * v.x + place.axisY * v.y + place.axisZ * v.z;
}

LawnVertexOutput LawnBladeVertex(uint k, uint index, uint segments, uint turn, LawnBlade blade, LawnPlace place)
{
    const LawnData l = lawn[0];
    const float distance = length(place.root);
    const float keep = LawnKeep(distance);
    const float rank = (float(index) + 0.5) / l.blade.x;
    float grow = saturate((LawnKept(keep) - rank) / max(0.25 * keep, 1.0e-4));
    if (keep >= 1.0) {
        grow = 1.0;
    }
    // Plus courts, puis absents, au bord de la terre nue.
    grow *= saturate((place.cover - blade.random.w * 0.9) * 4.0);
    if (grow < 0.05) {
        return LawnNothing();
    }
    const float scale = grow * lerp(0.6, 1.4, place.height);
    float3 bend = float3(LawnTurn(blade.bend.xz, turn), blade.bend.y).xzy * scale;
    float3 tip = float3(LawnTurn(blade.tip.xz, turn), blade.tip.y).xzy * scale;
    // Vent, près de la caméra seulement : rien à calculer au-delà, et effacé en fondu avant.
    const float windShare = smoothstep(l.distances.z, 0.6 * l.distances.z, distance) * l.distances.w;
    if (windShare > 0.0) {
        const float time = frame[0].cameraForward.w;
        const float wave = sin(dot(place.ground, float2(0.9, 0.55)) - time * 1.7) * 0.5 + 0.5;
        const float gust = sin(dot(place.ground, float2(0.17, -0.11)) - time * 0.45) * 0.5 + 0.5;
        const float flutter = sin(time * 5.0 + blade.random.y * 40.0) * 0.12;
        const float push = windShare * (0.15 + 0.85 * wave * gust + flutter);
        const float reach = length(tip) * push;
        const float2 direction = float2(0.88, 0.47);
        tip.xz += direction * reach;
        tip.y -= 0.35 * reach * push;
        bend.xz += direction * (0.35 * reach);
    }
    const float3 outward = LawnToWorld(place, float3(tip.x, 0.0, tip.z)) / max(length(tip), 1.0e-4);
    tip = LawnToWorld(place, tip);
    bend = LawnToWorld(place, bend);
    const float2 side2 = LawnTurn(blade.side, turn) * (sqrt(grow) * LawnWiden(keep));
    const float3 side = LawnToWorld(place, float3(side2.x, 0.0, side2.y));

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
    const float3 center = place.root + 2.0 * t * (1.0 - t) * bend + t * t * tip;
    LawnVertexOutput output;
    output.worldPosition = center + side * (across * width);
    output.position = Transform(frame[0].viewProjection, output.worldPosition);
    // Normale au pied du calcul (la pointe et le bas du brin s'éclairent un peu différemment), penchée vers le ciel : debout
    // face à un soleil bas, les brins sortiraient sinon bien plus sombres que le sol.
    const float3 along = lerp(bend, tip - bend, t);
    const float3 sideDirection = normalize(side);
    float3 facing = normalize(cross(sideDirection, along) + 1.0e-6);
    facing = dot(facing, place.root) > 0.0 ? -facing : facing;
    // Penchée aussi du côté où le brin retombe, donc vers l'extérieur de sa touffe : un flanc au soleil, l'autre à l'ombre,
    // et la touffe se lit comme un volume.
    const float far = LawnFar(distance);
    const float3 bladeNormal = normalize(facing * 0.7 + place.normal * 0.8 + outward * (0.9 - 0.5 * far));
    output.normalAcross = float4(normalize(lerp(bladeNormal, place.normal, place.far)), across);
    // Vert ou sec, brin par brin selon la part locale : les deux se mêlent comme dans une vraie pelouse. Les verts
    // hésitent entre le jaune et le bleu, les secs entre paille et brun.
    const float dryness = place.dryness;
    const float isDry = smoothstep(-0.08, 0.08, dryness - blade.random.x);
    const float3 green = place.green * lerp(float3(0.75, 0.95, 1.05), float3(1.45, 1.12, 0.75), blade.random.z);
    const float3 straw = place.straw * lerp(float3(0.75, 0.68, 0.6), float3(1.15, 1.15, 1.1), blade.random.z);
    // Bout jauni même chez les verts.
    const float3 color = lerp(lerp(green, straw, 0.25 * t * t * dryness * 2.0), straw, isDry) * lerp(0.7, 1.3, blade.random.y)
                         * LawnTone(place.height)
                         // Le cœur de la touffe à l'ombre de ses propres brins.
                         * lerp(lerp(0.45, 1.0, frac(blade.shape)), 1.0, lerp(t, 0.7, far));
    output.tintHeight = float4(lerp(color, place.meadow, place.far), lerp(t, LawnMeanHeight, 0.6 * far));
    output.side = float4(sideDirection, place.far);
    return output;
}

GBufferOutput LawnPixel(LawnVertexOutput input)
{
    float3 normal = normalize(input.normalAcross.xyz);
    // Deux moitiés pliées sur la nervure (Grass.slang, GrassFold), effacées quand le brin est plus fin que le pixel.
    const float across = input.normalAcross.w;
    const float pixel = max(fwidth(across), 1.0e-3);
    const float facet = clamp(across / max(pixel, 0.05), -1.0, 1.0);
    // Au loin, éclairé comme le sol du pré qui prend la suite : l'ombre des voisins cachait le ciel, donc le bleu, et la
    // pelouse virait à l'olive juste avant sa limite.
    const float own = 1.0 - input.side.w;
    normal = normalize(normal - input.side.xyz * (0.3 * own * facet * saturate(2.0 - pixel)));
    // Le contraste entre pied et pointe donne la profondeur.
    const float2 shade = lerp(float2(1.0), LawnShade(input.tintHeight.a), own);
    const float3 diffuse = input.tintHeight.rgb * shade.x;
    const float occlusion = shade.y;
    return GBufferResult(float3(0.0), float2(0.0), diffuse, GBufferGrass, normal, normal, float4(0.4 * own, lerp(1.0, 0.55, own), occlusion, 0.35 * own));
}

// Mesure (« Sol et herbe sans pixels ») : les brins sans leur éclairage, comme fragmentGrassGeometry.
GBufferOutput LawnPixelGeometry(LawnVertexOutput input)
{
    const float unused = dot(input.worldPosition + input.normalAcross.xyz + input.side.xyz, float3(1.0)) + input.normalAcross.w;
    return GBufferUnlit(input.tintHeight.rgb * (0.3 + 0.7 * input.tintHeight.a) + unused * 1.0e-30);
}
