// Arbres des planètes (Planetology::VegetationRenderer), à chaque image : un groupe par plaine semée en vue
// (computeCull) range ses arbres dans des listes : détaillés de près, simplifiés plus loin, imposteurs au loin, et pour
// les ombres (modèle simplifié) une liste par cascade qu'ils touchent, en comptant ceux de chaque espèce.
// computeFinalize donne à chaque espèce sa part de sa liste et l'écrit dans ses commandes (une par primitive de son
// modèle), puis computeScatter y range les arbres, espèce par espèce, pour vertexTree.
// Les arbres eux-mêmes (place, haut, taille, espèce, angle) ont été semés une fois par computeTrees
// (shaders/PlanetTrees.slang).
// Un arbre caché derrière ce que voyait l'image précédente (relief, autres arbres, objets : pyramide de profondeur
// d'OcclusionCulling) n'entre dans aucune liste de la caméra ; ses ombres restent (cascades, et carte des forêts par la
// liste des arbres hors du champ), il peut en jeter une dans le champ.

#include "DepthPyramid.slang"

static const uint ListCount = 8;     // VegetationRenderer::ListCount
static const float ImpostorFadeShare = 0.3;  // VegetationRenderer::ImpostorFadeShare
static const uint MaxSpecies = 32;   // VegetationRenderer::MaxSpecies
static const uint MaxCommands = 1024; // VegetationRenderer::MaxCommands
static const uint SpeciesLists = ListCount * MaxSpecies;
static const uint TreesPerCell = 2 * 64 * 64; // VegetationRenderer::TreesPerPlain
static const uint GroupSize = 256;

// Doit correspondre à VegetationRenderer::CullFrame.
struct CullFrame
{
    float4 forward;   // de la caméra ; w : tangente du demi-champ horizontal
    float4 right;     // w : tangente du demi-champ vertical
    float4 up;        // w : 1 / sqrt(1 + tangente horizontale²)
    float4 distances; // x : simplifiés au-delà ; y : imposteurs au-delà ; z : plus rien au-delà ; w : 1 / sqrt(1 + tangente verticale²)
    float4 spheres[MaxSpecies]; // sphère du modèle détaillé de chaque espèce : centre (repère du modèle), rayon
    float4 tints[MaxSpecies / 4]; // écart de teinte de chaque espèce (TreeSpecies::tint)
    float4 widths[MaxSpecies / 4]; // écart de largeur (TreeSpecies::widthVariation)
    float4 leans[MaxSpecies / 4];  // inclinaison la plus forte (radians, TreeSpecies::lean)
    float4 rotation;  // de la planète (quaternion xyzw)
    float4 cascades[16];    // comme FrameData::cascades (shaders/Mesh.slang)
    float4 cascadeLimits[4]; // x : 1 / demi-côté ; y : 1 / profondeur couverte ; z : rayon minimal (m) ; w : fin de la tranche (m)
    float4 receiverSides[4]; // bords du champ (ShadowReceivers::GetSides)
    float4 toSun;            // w : distance des obstacles vers le soleil (ShadowCasterDistance)
    uint4 firstInstances[2]; // de chaque liste
    uint4 capacities[2];
    uint4 commandLists[MaxCommands / 4]; // liste x MaxSpecies + espèce de chaque commande
    uint4 counts;            // x : commandes ; y : plaines ; z : plantes (TreeSpecies::plant), bit de chaque espèce
    float4 forest;           // x, y : tranche des ombres des forêts au loin (m) ; z : fin du sous-bois (m)
    // Pyramide de profondeur de l'image précédente (OcclusionCulling) : sa vue sans décalage, le déplacement de la
    // caméra depuis (relatif à la caméra -> relatif à l'ancienne), sa taille (x, y : pixels ; z : niveaux ; w : 0 sans
    // pyramide, rien n'est caché) et le premier texel de chaque niveau.
    float4 previousViewProjection[4];
    float4 cameraDelta;
    uint4 pyramidSize;
    uint4 pyramidOffsets[4];
    float4 keep;             // x : part des arbres gardée dans la liste des imposteurs ; y : dans celle des ombres des
                             // forêts (VegetationRenderer::NextKeep), tirée par arbre selon sa place
};

// Doit correspondre à VegetationRenderer::CullCell : une plaine semée en vue.
struct CullCell
{
    float4 origin; // point de référence de sa tuile, relatif à la caméra ; w : sa case (bits d'un entier)
    float4 appear; // x : de 0 (tout juste semée) à 1 (VegetationRenderer::FadeTime plus tard, tous ses arbres) ;
                   // yzw : son point de référence, repère de la planète (centre à l'origine), d'où le haut des arbres
};

[[vk::binding(0, 0)]] StructuredBuffer<CullFrame> cullFrame;
[[vk::binding(1, 0)]] StructuredBuffer<CullCell> cells;
[[vk::binding(2, 0)]] StructuredBuffer<float4> trees;  // computeTrees : 2 par arbre
[[vk::binding(3, 0)]] StructuredBuffer<uint> treeCounts;
// Deux float4 par arbre retenu, rangés par espèce : position relative à la caméra, taille (largeur et couleur dans ses
// derniers bits, PackScale) ; rotation (quaternion de w positif : xyz seulement), w : espèce, teinte et pente du sol rangées en bits (PackTree). Lus par vertexTree.
[[vk::binding(4, 0)]] RWStructuredBuffer<float4> instances;
// Commandes de dessin (5 entiers chacune, RHI::DrawIndexedCommand), puis les compteurs : arbres de chaque liste, de
// chaque espèce de chaque liste, place suivante de chaque espèce (computeScatter).
[[vk::binding(5, 0)]] RWStructuredBuffer<uint> commands;
[[vk::binding(6, 0)]] RWStructuredBuffer<uint> stats; // arbres de chaque liste, relus par le CPU
// Les mêmes que instances, dans l'ordre du tri.
[[vk::binding(7, 0)]] RWStructuredBuffer<float4> staged;
[[vk::binding(8, 0)]] StructuredBuffer<float> depthPyramid; // OcclusionCulling, celle de l'image précédente

static const uint ListCounters = MaxCommands * 5;
static const uint SpeciesCounters = ListCounters + ListCount;
static const uint Cursors = SpeciesCounters + SpeciesLists;
static const uint HiddenCounter = Cursors + SpeciesLists; // arbres en vue cachés

#define frame cullFrame[0]

float3 Rotate(float4 q, float3 v)
{
    return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v);
}

float4 Multiply(float4 a, float4 b)
{
    return float4(a.w * b.xyz + b.w * a.xyz + cross(a.xyz, b.xyz), a.w * b.w - dot(a.xyz, b.xyz));
}

// Rotation qui amène +y (le haut du modèle) sur `up`.
float4 Align(float3 up)
{
    if (up.y < -0.9999) {
        return float4(1.0, 0.0, 0.0, 0.0);
    }
    return normalize(float4(up.z, 0.0, -up.x, 1.0 + up.y));
}

// w de la rotation d'un arbre (instances, staged) : un float de 0,5 à 2 dont les 23 bits de la mantisse et le dernier de
// l'exposant (126 ou 127) portent l'espèce (5 bits, du bit 19 au bit 23), la teinte (5 bits, de -0,5 à 0,5) et la normale du sol dans le repère de l'arbre (x et z, 7 bits chacun, de -0,75 à
// 0,75 : pentes jusqu'à 48°). Jamais un NaN ni un nombre dénormalisé. Lu par TreeTint et TreeGround (Tree.slang).
float PackTree(uint species, float tint, float3 ground)
{
    const uint t = uint(saturate(tint + 0.5) * 31.0 + 0.5);
    const uint2 g = uint2(saturate(ground.xz / 1.5 + 0.5) * 127.0 + 0.5);
    return asfloat(0x3F000000u | (min(species, 31u) << 19) | (t << 14) | (g.x << 7) | g.y);
}

// Forme propre à un arbre, tirée de son angle (radians) : largeur (x celle du modèle) et direction du tronc dans son
// repère (y : le haut). Comme GetTreeShape (Planetology/TreeSowing.cpp), qui en fait la collision.
float TreeShape(uint species, float angle, out float3 trunk)
{
    const float bend = frac(angle * 41.7);
    const float lean = frame.leans[species / 4][species % 4] * bend * bend; // au carré : peu d'arbres vraiment penchés
    const float side = frac(angle * 17.9) * 6.2831853;
    trunk = float3(sin(lean) * cos(side), cos(lean), sin(lean) * sin(side));
    return 1.0 + frame.widths[species / 4][species % 4] * (2.0 * frac(angle * 7.3) - 1.0);
}

// Taille dont les 12 derniers bits de la mantisse portent la largeur (7 bits, de 0,5 à 1,5) et l'écart de couleur
// (5 bits, de -0,5 à 0,5) : elle se lit toujours telle quelle, à 0,05 % près. Lus par TreeWidth et TreeTint (Tree.slang).
uint PackShape(float width, float hue)
{
    return (min(uint(saturate(width - 0.5) * 128.0 + 0.5), 127u) << 5) | uint(saturate(hue + 0.5) * 31.0 + 0.5);
}

float PackScale(float scale, uint shape) { return asfloat((asuint(scale) & ~0xFFFu) | shape); }

uint TreeSpecies(float packed) { return (asuint(packed) >> 19) & 31u; }

// La sphère touche le champ de la caméra (comme ViewCone dans MeshRenderer.cpp).
bool InView(float3 center, float radius)
{
    const float depth = dot(center, frame.forward.xyz);
    if (depth < -radius) {
        return false;
    }
    return (abs(dot(center, frame.right.xyz)) - depth * frame.forward.w) * frame.up.w <= radius
        && (abs(dot(center, frame.up.xyz)) - depth * frame.right.w) * frame.distances.w <= radius;
}

// Comme MeshRenderer::CastsShadow.
bool InCascade(float3 p, float radius, uint c)
{
    const float4 limits = frame.cascadeLimits[c];
    if (radius < limits.z) {
        return false;
    }
    const float4 m0 = frame.cascades[c * 4 + 0];
    const float4 m1 = frame.cascades[c * 4 + 1];
    const float4 m2 = frame.cascades[c * 4 + 2];
    const float4 m3 = frame.cascades[c * 4 + 3];
    const float3 x = m0.xyz * p.x + m1.xyz * p.y + m2.xyz * p.z + m3.xyz;
    const float side = radius * limits.x;
    const float depth = radius * limits.y;
    return abs(x.x) <= 1.0 + side && abs(x.y) <= 1.0 + side && x.z >= -depth && x.z <= 1.0 + depth;
}

// L'ombre de la sphère, prolongée de `length` mètres à l'opposé du soleil, peut tomber dans le champ avant la fin de la
// tranche c
// (comme ShadowReceivers::Reaches).
bool ReachesView(float3 center, float radius, float length, uint c)
{
    const float3 end = center - frame.toSun.xyz * length;
    [unroll]
    for (uint s = 0; s < 4; ++s) {
        const float3 side = frame.receiverSides[s].xyz;
        if (dot(center, side) > radius && dot(end, side) > radius) {
            return false;
        }
    }
    // Depuis la caméra (ShadowReceivers::Reaches) : les tranches plus proches filtrent leurs pénombres larges ici.
    const float start = -radius - 1.0;
    const float stop = frame.cascadeLimits[c].w + radius + 1.0;
    const float depthA = dot(center, frame.forward.xyz);
    const float depthB = dot(end, frame.forward.xyz);
    return max(depthA, depthB) >= start && min(depthA, depthB) <= stop;
}

// Comme ReachesView, pour la tranche [start, stop] (mètres devant la caméra).
bool ReachesSlice(float3 center, float radius, float length, float start, float stop)
{
    const float3 end = center - frame.toSun.xyz * length;
    [unroll]
    for (uint s = 0; s < 4; ++s) {
        const float3 side = frame.receiverSides[s].xyz;
        if (dot(center, side) > radius && dot(end, side) > radius) {
            return false;
        }
    }
    const float depthA = dot(center, frame.forward.xyz);
    const float depthB = dot(end, frame.forward.xyz);
    return max(depthA, depthB) >= start - radius && min(depthA, depthB) <= stop + radius;
}

// Nombre de 0 à 1 tiré de la place d'un arbre.
float Random(float3 p)
{
    uint x = asuint(p.x) * 0x9e3779b1u ^ asuint(p.y) * 0x85ebca6bu ^ asuint(p.z) * 0xc2b2ae35u;
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return float(x >> 8) * (1.0 / 16777216.0);
}

// La sphère (relative à la caméra) est cachée derrière ce que voyait l'image précédente. Le rayon grandit du déplacement
// de la caméra, comme pour le sol (PlanetMesh.slang).
bool Hidden(float3 center, float radius)
{
    if (frame.pyramidSize.w == 0) {
        return false;
    }
    const float3 delta = frame.cameraDelta.xyz;
    return OccludedInPyramid(depthPyramid, frame.previousViewProjection, frame.pyramidSize, frame.pyramidOffsets,
                             center + delta, radius + length(delta));
}

uint FirstInstance(uint list) { return frame.firstInstances[list / 4][list % 4]; }
uint Capacity(uint list) { return frame.capacities[list / 4][list % 4]; }

void Append(uint list, uint species, float packed, float3 position, float scale, uint shape, float4 rotation)
{
    uint index;
    InterlockedAdd(commands[ListCounters + list], 1u, index);
    if (index < Capacity(list)) {
        const uint at = (FirstInstance(list) + index) * 2;
        staged[at + 0] = float4(position, PackScale(scale, shape));
        staged[at + 1] = float4(rotation.xyz * (rotation.w < 0.0 ? -1.0 : 1.0), packed);
        InterlockedAdd(commands[SpeciesCounters + list * MaxSpecies + species], 1u);
    }
}

groupshared uint hiddenInGroup;

[shader("compute")]
[numthreads(GroupSize, 1, 1)]
void computeCull(uint thread : SV_GroupIndex, uint3 group : SV_GroupID)
{
    if (thread == 0) {
        hiddenInGroup = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    const CullCell cell = cells[group.x];
    const uint slot = asuint(cell.origin.w);
    const uint count = treeCounts[slot];
    const float4 planet = frame.rotation;
    const float4 distances = frame.distances;
    const float shadowEnd = frame.cascadeLimits[3].w;
    const float appear = cell.appear.x;
    for (uint t = thread; t < count; t += GroupSize) {
        const uint at = (slot * TreesPerCell + t) * 2;
        const float4 placed = trees[at + 0];
        const float4 up = trees[at + 1];
        const float3 position = cell.origin.xyz + Rotate(planet, placed.xyz);
        // Espèce, + MaxSpecies pour le sous-bois (computeTrees), qui s'arrête plus près ; une plante, à la fin des modèles
        // simplifiés (pas d'imposteur).
        const uint packed = uint(up.w / 8.0);
        const uint species = min(packed % MaxSpecies, MaxSpecies - 1);
        const float turn = up.w - float(packed) * 8.0;
        const float angle = 0.5 * turn;
        const bool plant = ((frame.counts.z >> species) & 1u) != 0u;
        const float end = plant ? distances.y : packed >= MaxSpecies ? frame.forest.z : distances.z;
        const float4 sphere = frame.spheres[species];
        const float variation = frame.tints[species / 4][species % 4] * 2.0;
        const float tint = (Random(placed.xyz + 0.37) - 0.5) * variation;
        float3 trunk;
        const float width = TreeShape(species, turn, trunk);
        const uint shape = PackShape(width, (Random(placed.xyz + 0.19) - 0.5) * variation);
        // Haut de l'arbre : radial (le semis garde la normale du sol à sa place), puis un peu penché.
        // Calculé dans le repère de la planète, comme la collision (PlanetGround.cpp), puis tourné avec elle.
        const float3 localUp = normalize(cell.appear.yzw + placed.xyz);
        const float3 normal = Rotate(planet, localUp);
        const float4 standing = Multiply(Multiply(Align(localUp), Align(trunk)), float4(0.0, sin(angle), 0.0, cos(angle)));
        const float4 rotation = Multiply(planet, standing);
        // Normale du sol dans le repère de l'arbre : le bas du modèle y est plaqué (TreePosition, Tree.slang).
        const float3 ground = Rotate(float4(-rotation.xyz, rotation.w), Rotate(planet, up.xyz));
        const float bits = PackTree(species, tint, ground);
        // Plaine tout juste semée en vue : chaque arbre apparaît à son heure (tirée de sa place), en grandissant vite,
        // plutôt que toute la plaine d'un coup. Un fondu tramé au pixel demanderait un discard à l'écorce, qui perdrait
        // le test de profondeur précoce de tous les arbres.
        const float grow = saturate((appear - 0.7 * Random(placed.xyz + 0.71)) / 0.3);
        // Listes des imposteurs et des ombres des forêts pleines : toujours les mêmes arbres en moins.
        const float draw = Random(placed.xyz + 0.53);
        if (grow <= 0.0) {
            continue;
        }
        const float scale = placed.w * grow;
        const float3 center = position + Rotate(rotation, sphere.xyz * float3(width, 1.0, width) * scale);
        const float radius = sphere.w * max(width, 1.0) * scale;
        const float distance = length(center);
        if (distance - radius > end) {
            continue;
        }
        const bool inView = InView(center, radius);
        const bool hidden = inView && Hidden(center, radius);
        if (hidden) {
            InterlockedAdd(hiddenInGroup, 1u);
        }
        if (inView && !hidden) {
            if (distance < distances.y) {
                // Une plante rapetisse jusqu'à disparaître avant la fin des modèles simplifiés (elle n'a pas d'imposteur).
                const float fade = plant ? saturate((end - distance) / max(0.2 * end, 1.0)) : 1.0;
                Append(distance < distances.x ? 0 : 1, species, bits, position, scale * fade, shape, rotation);
            }
            // Dans la bande avant farDistance, l'imposteur aussi, qui s'efface en approchant (ImpostorFade).
            if (!plant && distance >= distances.y * (1.0 - ImpostorFadeShare) && draw < frame.keep.x) {
                // Au loin, l'imposteur (vertexImpostor, deux triangles) : tous gardés, aucun arbre n'apparaît en
                // approchant (on n'en gardait qu'une part, qui grandissait avec la proximité). Près de la portée, ils
                // rapetissent jusqu'à disparaître ; la couleur des forêts sur le sol (fragmentPlanet) prend le relais.
                const float shrink = saturate((end - distance) / max(0.15 * end, 1.0));
                Append(2, species, bits, position, scale * shrink, shape, rotation);
            }
        } else if (!plant && distance + radius > frame.forest.x && distance - radius < frame.forest.y && draw < frame.keep.y) {
            // Hors du champ ou caché, au loin : son ombre peut tomber dans le champ (soleil de côté, arbre derrière une
            // crête) ; sans elle, les ombres apparaissaient et disparaissaient en tournant. Imposteur vu du soleil
            // seulement (carte des forêts, qui ne prend sinon que les listes de la caméra).
            const float sunHeight = dot(frame.toSun.xyz, normal);
            const float top = dot(center - position, normal) + radius;
            const float length = sunHeight > 0.0 ? min(frame.toSun.w, 2.0 * top / sunHeight) : frame.toSun.w;
            if (ReachesSlice(center, radius, length, frame.forest.x, frame.forest.y)) {
                const float shrink = saturate((end - distance) / max(0.15 * end, 1.0));
                Append(7, species, bits, position, scale * shrink, shape, rotation);
            }
        }
        // Ombres : le modèle simplifié, dans chaque cascade qu'il touche et dont la tranche peut recevoir son ombre.
        // Elle s'arrête au sol : pas plus loin que la cime divisée par la hauteur du soleil, doublée pour un sol qui
        // descend (au-delà, sur une pente plus raide, elle serait coupée).
        if (distance - radius < shadowEnd) {
            const float sunHeight = dot(frame.toSun.xyz, normal);
            const float top = dot(center - position, normal) + radius;
            const float length = sunHeight > 0.0 ? min(frame.toSun.w, 2.0 * top / sunHeight) : frame.toSun.w;
            [unroll]
            for (uint c = 0; c < 4; ++c) {
                if (InCascade(center, radius, c) && ReachesView(center, radius, length, c)) {
                    Append(3 + c, species, bits, position, scale, shape, rotation);
                }
            }
        }
    }
    // Un seul ajout par groupe au compteur commun.
    GroupMemoryBarrierWithGroupSync();
    if (thread == 0 && hiddenInGroup > 0) {
        InterlockedAdd(commands[HiddenCounter], hiddenInGroup);
    }
}

groupshared uint speciesOffsets[SpeciesLists];

[shader("compute")]
[numthreads(GroupSize, 1, 1)]
void computeFinalize(uint thread : SV_GroupIndex)
{
    // Part de chaque espèce dans sa liste : après les espèces d'avant.
    if (thread < SpeciesLists) {
        const uint list = thread / MaxSpecies;
        uint offset = 0;
        for (uint s = 0; s < thread % MaxSpecies; ++s) {
            offset += commands[SpeciesCounters + list * MaxSpecies + s];
        }
        speciesOffsets[thread] = offset;
        commands[Cursors + thread] = offset;
    }
    GroupMemoryBarrierWithGroupSync();
    // Plus de commandes que de fils (MaxCommands) : chaque fil en prend une sur GroupSize.
    for (uint command = thread; command < frame.counts.x; command += GroupSize) {
        const uint speciesList = frame.commandLists[command / 4][command % 4];
        commands[command * 5 + 1] = commands[SpeciesCounters + speciesList];
        commands[command * 5 + 4] = FirstInstance(speciesList / MaxSpecies) + speciesOffsets[speciesList];
    }
    if (thread < ListCount) {
        stats[thread] = commands[ListCounters + thread];
    }
    if (thread == ListCount) {
        stats[ListCount] = commands[HiddenCounter];
    }
}

[shader("compute")]
[numthreads(GroupSize, 1, 1)]
void computeScatter(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    uint list = ListCount;
    for (uint l = 0; l < ListCount; ++l) {
        if (index >= FirstInstance(l) && index < FirstInstance(l) + Capacity(l)) {
            list = l;
        }
    }
    if (list == ListCount || index - FirstInstance(list) >= min(commands[ListCounters + list], Capacity(list))) {
        return;
    }
    const float4 placed = staged[index * 2 + 0];
    const float4 rotation = staged[index * 2 + 1];
    const uint species = min(TreeSpecies(rotation.w), MaxSpecies - 1);
    uint at;
    InterlockedAdd(commands[Cursors + list * MaxSpecies + species], 1u, at);
    const uint target = (FirstInstance(list) + at) * 2;
    instances[target + 0] = placed;
    instances[target + 1] = rotation;
}
