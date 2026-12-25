// Semis des arbres sur le GPU (computeTrees, clearTreeCounts), inclus par PlanetTile.slang : sur le relief de
// PlanetRelief.slang, au détail le plus fin. Comme Planetology::SowPlain (TreeSowing.cpp) : VegetationGpuTests les compare.

// --- Arbres (VegetationRenderer) ---

// Places possibles d'arbres par côté d'une plaine (une tuile de PlanetRenderer, de niveau VegetationRenderer::CellLevel) :
// deux par maille de la grille, chacune décalée au hasard dans sa case.
static const uint TreeGrid = 64;

// Doit correspondre à VegetationRenderer::TreeJob : une plaine à semer.
struct TreeJob
{
    uint4 cell;      // face, niveau, x, y de la tuile (le hasard en dépend : mêmes arbres à chaque fois)
    uint4 options;   // x : case de la plaine (premier arbre : x * TreeGrid²) ; y : graine ; z : cosinus de rockSlope (float)
    float4 shape;    // x : rayon ; y : relief ; z : haut des arbres (sous la neige et l'étage rocheux) ; w : haut de la plage (m)
    float4 climate;  // xyz : températures à l'équateur, aux pôles, humidité ; w : rayon de l'océan (0 : aucun)
};

static const uint MaxSpecies = 32; // VegetationLibrary::MaxSpecies

// Doit correspondre à VegetationRenderer::SowVegetation : biomes et espèces de la planète.
struct SowVegetation
{
    Biome biomes[MaxBiomes];
    uint4 biomeSpecies[MaxBiomes]; // espèces de chaque biome, 4 au plus : première variante (dans species) | nombre << 8
    float4 biomeShares[MaxBiomes]; // leurs parts cumulées (la dernière à 1)
    float4 species[MaxSpecies];    // x, y : tailles extrêmes (x le modèle) ; z : cosinus de la pente maximale ; w : 1 pour une plante (TreeSpecies::plant)
    uint4 counts;                  // x : biomes ; y : côtés de blocs employés (bit k) ; z : taille des bosquets des biomes (float, m)
    uint4 blocks[MaxBiomes / 4];   // côté des blocs de chaque espèce de chaque biome, 4 bits chacune (TreeBlocks)
    uint4 understorySpecies[MaxBiomes]; // comme biomeSpecies, pour le sous-bois
    float4 understoryShares[MaxBiomes];
    float4 variantShares[MaxSpecies / 4]; // part cumulée de chaque variante dans son espèce (Variant::weight)
};

[[vk::binding(2, 0)]] StructuredBuffer<TreeJob> treeJobs;
// Deux float4 par arbre : position relative au point de référence de la tuile, taille ; normale du sol sous lui (repère
// de la planète ; le haut, radial, se déduit de la position), (espèce + MaxSpecies pour le sous-bois) x 8 + angle autour du haut
// (radians, moins de 8). Les arbres d'une plaine puis son sous-bois, TreeGrid² places chacun (TreesPerPlain).
[[vk::binding(3, 0)]] RWStructuredBuffer<float4> trees;
[[vk::binding(4, 0)]] RWStructuredBuffer<uint> treeCounts; // un par case
[[vk::binding(5, 0)]] StructuredBuffer<SowVegetation> sowVegetation;

groupshared uint treeCount;

uint TreeHash(uint x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

float TreeRandom(inout uint state)
{
    state = TreeHash(state + 0x9e3779b9u);
    return float(state >> 8) * (1.0 / 16777216.0);
}

static const uint MaxTreeBlock = 8; // Planetology::MaxTreeBlock

// Le bloc de côté side qui contient la place (x, y) de la face la garde-t-il ? state : son hasard, qui place l'arbre
// dans le bloc. Comme TreeBlockKeeps (Planetology/TreeSowing.cpp).
bool TreeBlockKeeps(uint seed, uint face, uint x, uint y, uint side, out uint state)
{
    state = TreeHash(seed ^ TreeHash(face * 0x632be5abu ^ TreeHash((x / side) * 0x27d4eb2fu + side)
                                     ^ TreeHash(y / side) * 0x85ebca6bu) ^ 0x165667b1u);
    return x % side == state % side && y % side == (state >> 16) % side;
}

// Delta entre deux colonnes et deux lignes (u, v : position dans la grille de la tuile, de 0 à TileQuads) : a et b
// (tangentes) sont presque linéaires sur une maille, l'erreur est sous le micron.
float3 TreeDelta(float u, float v)
{
    const uint ci = min(uint(u), TileQuads - 1);
    const uint cj = min(uint(v), TileQuads - 1);
    const float4 column = lerp(tile.columns[ci + 2], tile.columns[ci + 3], u - float(ci));
    const float4 row = lerp(tile.columns[cj + 2], tile.columns[cj + 3], v - float(cj));
    const float3 dv = tile.axisS.xyz * column.x + tile.axisT.xyz * row.z;
    const float growth = column.x * column.y + row.z * row.w;
    const float lc = tile.center.w;
    const float l = sqrt(lc * lc + growth);
    const float3 vc = tile.center.xyz * lc;
    return dv / l - vc * (growth / (l * lc * (l + lc)));
}

// Avant le semis : les compteurs des plaines de l'image à zéro (constants.job : nombre de plaines), les groupes de
// computeTrees y ajoutent leurs arbres.
[shader("compute")]
[numthreads(GroupSize, 1, 1)]
void clearTreeCounts(uint thread : SV_GroupIndex)
{
    if (thread < constants.job) {
        treeCounts[treeJobs[thread].options.x] = 0;
    }
}

// Valeur d'un bosquet, de 0 à 1 et uniforme : la même dans toute une cellule de size m, aux bords ondulés par un bruit.
// Biome et espèce en sont tirés pour pousser par taches et non arbre par arbre (des espèces mêlées une à une ne font
// pas une forêt). salt sépare les tirages. Comme GroveValue (Planetology/TreeSowing.cpp).
float GroveValue(float3 flatPoint, float size, int salt)
{
    const float3 p = flatPoint / size;
    const float3 warp = float3(ClimateNoise(p * 1.5 + 3.0), ClimateNoise(p * 1.5 + 41.0), ClimateNoise(p * 1.5 + 79.0)) - 0.5;
    return ClimateHash(int3(floor(p + warp)) + int3(salt, 0, 0));
}

static const int SpeciesSalt = 7919; // Planetology::SpeciesSalt

// Ce qui pousse au point : le biome (MaxBiomes : aucun) tiré par le bosquet parmi ceux qui conviennent (weights :
// leurs convenances au point, BiomeFit, chacune sur ce que les précédents ont laissé), puis l'espèce (0 à 3) du
// bosquet de ce biome. La variante est tirée à part, arbre par arbre.
uint GroveBiome(float3 flatPoint, float weights[MaxBiomes], uint biomeCount)
{
    const float pick = GroveValue(flatPoint, asfloat(sowVegetation[0].counts.z), 0);
    float total = 0.0;
    for (uint b = 0; b < biomeCount; ++b) {
        total += weights[b];
        if (pick < total) {
            return b;
        }
    }
    return MaxBiomes;
}

uint GroveSpecies(float3 flatPoint, uint biome)
{
    const float pick = GroveValue(flatPoint, sowVegetation[0].biomes[biome].color.w, SpeciesSalt);
    const float4 shares = sowVegetation[0].biomeShares[biome];
    return pick < shares.x ? 0 : pick < shares.y ? 1 : pick < shares.z ? 2 : 3;
}

// Côté du bloc d'espacement de l'espèce choice (0 à 3) du biome, et la première variante et leur nombre.
uint GroveSide(uint biome, uint choice, out uint first, out uint variants)
{
    const uint entry = sowVegetation[0].biomeSpecies[biome][choice];
    first = entry & 255u;
    variants = max(entry >> 8, 1u);
    return (sowVegetation[0].blocks[biome / 4][biome % 4] >> (4 * choice)) & 15u;
}

static const uint UnderstorySeed = 0x2c1b3c6du;     // Planetology::UnderstorySeed et suivantes (TreeSowing.hpp)
static const float UnderstoryJitter = 0.8;
static const float UnderstoryOpen = 0.3;
static const float UnderstoryClearance = 0.4;
static const float UnderstoryGrove = 0.25;
static const int UnderstorySalt = 104729;

// Espèce (0 à 3) du sous-bois du biome, par bosquets plus petits que ceux des arbres.
uint UnderstoryChoice(float3 flatPoint, uint biome)
{
    const float pick = GroveValue(flatPoint, sowVegetation[0].biomes[biome].color.w * UnderstoryGrove, UnderstorySalt);
    const float4 shares = sowVegetation[0].understoryShares[biome];
    return pick < shares.x ? 0 : pick < shares.y ? 1 : pick < shares.z ? 2 : 3;
}

// Place de l'arbre du bloc de côté side qui contient la place (x, y) de la face, dans la grille de la plaine (u, v de 0
// à TileQuads). state : le hasard du bloc (TreeBlockKeeps), tiré ici de la place pour side 1.
void TreeInBlock(TreeJob job, uint x, uint y, uint side, inout uint state, out float u, out float v)
{
    const float step = float(TileQuads) / float(TreeGrid);
    if (side == 1) {
        // Hasard tiré de la place sur la face et de la graine, pas de la case : mêmes arbres à chaque visite.
        state = TreeHash(job.options.y ^ TreeHash(job.cell.x * 0x632be5abu ^ TreeHash(x) ^ TreeHash(y) * 0x85ebca6bu));
        // Décalage d'au plus 30 % de la case : deux voisins restent à 40 % de l'espacement au moins.
        u = (float(x - job.cell.z * TreeGrid) + 0.5 + (TreeRandom(state) - 0.5) * 0.6) * step;
        v = (float(y - job.cell.w * TreeGrid) + 0.5 + (TreeRandom(state) - 0.5) * 0.6) * step;
        return;
    }
    const float i = float(int(x / side * side - job.cell.z * TreeGrid));
    const float j = float(int(y / side * side - job.cell.w * TreeGrid));
    // Dans la plaine de la place : un bloc à cheval sur deux plaines n'en sort pas son arbre.
    u = clamp((i + float(side) * (0.5 + (TreeRandom(state) - 0.5) * 0.6)) * step, 0.0, float(TileQuads));
    v = clamp((j + float(side) * (0.5 + (TreeRandom(state) - 0.5) * 0.6)) * step, 0.0, float(TileQuads));
}

// La plus haute surface de l'eau d'un lac (tile.lake) aux quatre sommets autour de la place (u, v), NoLake sans
// eau : pas d'arbre sous l'eau (le bord d'un lac n'est pas interpolé pour eux).
float WaterAtSite(float u, float v)
{
    if ((tile.wetness.w & 4u) == 0) {
        return NoLake;
    }
    const uint i = min(uint(clamp(u, 0.0, float(TileQuads))), TileQuads - 1);
    const uint j = min(uint(clamp(v, 0.0, float(TileQuads))), TileQuads - 1);
    return max(max(tile.lake[j * TileSide + i], tile.lake[j * TileSide + i + 1]),
               max(tile.lake[(j + 1) * TileSide + i], tile.lake[(j + 1) * TileSide + i + 1]));
}

// Une place : sa forêt d'abord (avant le relief, cher), puis le sol et le biome qui y pousse (SiteBiome). Comme Site
// dans SowPlain (Planetology/TreeSowing.cpp).
struct SowSite
{
    float u, v;
    float3 delta, flat;
    float noise, wet, moreForest;
    float rockLimit; // cosinus de la pente où la roche ne laisse plus d'arbre (SiteBiome)
    bool inBed; // dans le lit d'une rivière : pas d'arbre
    float3 position, local;
    float weights[MaxBiomes];
};

SowSite PrepareSite(float u, float v, float radius)
{
    SowSite site;
    site.u = u;
    site.v = v;
    site.delta = TreeDelta(u, v);
    // Forêts : taches de 150 m à 1 km, au niveau zéro (le relief ne les déplace pas).
    site.flat = (tile.center.xyz + site.delta) * radius;
    site.noise = ForestNoise(site.flat);
    // Humidité du relief : plus de forêts au fond des vallons, moins sur les crêtes ; humide et boisé sur les berges
    // des rivières (comme UnpackGround et PlanetVertex).
    const float3 river = RiverAtSite(u, v);
    site.wet = lerp(SampleWetness(u, v), 1.0, river.y);
    site.moreForest = ReliefForest * site.wet + RiverForest * river.y;
    site.inBed = river.z > 0.0;
    site.rockLimit = -1.0;
    site.position = float3(0.0);
    site.local = float3(0.0);
    for (uint b = 0; b < MaxBiomes; ++b) {
        site.weights[b] = 0.0;
    }
    return site;
}

// Biome qui pousse sur la place (MaxBiomes : aucun, ou plage, neige).
uint SiteBiome(TreeJob job, inout SowSite site)
{
    const float radius = job.shape.x;
    const float relief = max(job.shape.y, 1.0);
    const uint biomeCount = min(sowVegetation[0].counts.x, MaxBiomes);
    float3 zones;
    const float height = TreeGround(site.delta, tile.options.x, site.u, site.v, zones);
    // Ni plage (ni fond de la mer), ni au-dessus de la limite des arbres (neige, étage rocheux), ni sous l'eau d'un lac.
    if (height < job.shape.w + 2.0 || height > job.shape.z || height < WaterAtSite(site.u, site.v)) {
        return MaxBiomes;
    }
    site.position = Local(site.delta, height);
    site.local = tile.center.xyz * tile.axisN.w + site.position;
    const float altitude = height / relief;
    const float2 climate = ClimateAt(radius, relief, job.climate.xyz, job.climate.w, site.local) + float2(0.0, ReliefHumidity * site.wet);
    const float3 zoneShares = ZoneShares(zones.xy);
    const float3 lithology = Lithology(site.flat, zones.y, zones.z);
    const float4 geology = float4(lithology, SoilDepth(site.wet, lithology));
    // Pas d'arbre là où la roche des pentes prend plus de la moitié du sol (GetGroundCover, sans ses taches).
    site.rockLimit = RockStart(geology.w, asfloat(job.options.z)) - 0.5 * RockWidth;
    float remaining = 1.0;
    for (uint b = 0; b < MaxBiomes; ++b) {
        site.weights[b] = b < biomeCount ? BiomeFit(sowVegetation[0].biomes[b], zoneShares, altitude, climate, geology) * remaining : 0.0;
        remaining -= site.weights[b];
    }
    return GroveBiome(site.flat, site.weights, biomeCount);
}

// Variante tirée parmi celles de l'espèce, pente, taille : l'arbre s'il pousse (ses deux float4, voir trees).
bool Plant(SowSite site, uint firstVariant, uint variants, float scaleFactor, inout uint state, uint layer,
           out float4 first, out float4 second)
{
    first = float4(0.0);
    second = float4(0.0);
    const uint octaves = tile.options.x;
    // Comme plant (TreeSowing.cpp) : la première variante dont la part cumulée dépasse le tirage.
    const float pick = TreeRandom(state);
    uint species = min(firstVariant, MaxSpecies - 1);
    for (uint v = 1; v < variants && species + 1 < MaxSpecies && pick >= sowVegetation[0].variantShares[species / 4][species % 4]; ++v) {
        ++species;
    }
    const float4 traits = sowVegetation[0].species[species];
    // Pente : le sol un quart de maille plus loin le long des deux axes de la face.
    const float e = 0.25;
    const float3 du = Local(TreeDelta(site.u + e, site.v), TreeGround(TreeDelta(site.u + e, site.v), octaves, site.u + e, site.v))
                    - site.position;
    const float3 dv = Local(TreeDelta(site.u, site.v + e), TreeGround(TreeDelta(site.u, site.v + e), octaves, site.u, site.v + e))
                    - site.position;
    const float3 up = normalize(site.local);
    const float3 normal = normalize(cross(du, dv));
    const float cosine = dot(normal, up);
    // <= et borné à 1 : une pente maximale nulle n'en laisse aucun, même là où le float arrondit le sol à plat.
    if (min(abs(cosine), 1.0) <= max(traits.z, site.rockLimit)) {
        return false;
    }
    // Une plante du sous-bois garde sa taille : la réduction du sous-bois fait des jeunes arbres.
    const float factor = layer == 1 && traits.w > 0.5 ? 1.0 : scaleFactor;
    const float scale = lerp(traits.x, traits.y, TreeRandom(state)) * factor;
    first = float4(site.position, scale);
    // Normale du sol, tournée vers le haut : le bas du modèle (pied du tronc) y est plaqué (TreePosition, Mesh.slang).
    second = float4(cosine < 0.0 ? -normal : normal, float(species + MaxSpecies * layer) * 8.0 + TreeRandom(state) * 6.2831853);
    return true;
}

// Une place de la plaine : false sans arbre, sinon ses deux float4 (voir trees).
// Espacement : pour chaque côté de bloc employé, la place qui garde son bloc y pose un arbre au hasard ; l'arbre
// pousse si l'espèce choisie à cet endroit a ce côté. Un arbre trop près d'un bosquet d'une autre espèce (moins d'un
// demi-espacement) est écarté : deux blocs de côtés différents ne se voient pas, leurs arbres se chevaucheraient.
bool SowPlace(TreeJob job, uint c, out float4 first, out float4 second)
{
    first = float4(0.0);
    second = float4(0.0);
    const float radius = job.shape.x;
    const float step = float(TileQuads) / float(TreeGrid);
    const uint x = job.cell.z * TreeGrid + c % TreeGrid;
    const uint y = job.cell.w * TreeGrid + c / TreeGrid;
    const uint used = sowVegetation[0].counts.y;
    const uint biomeCount = min(sowVegetation[0].counts.x, MaxBiomes);
    for (uint side = 1; side <= MaxTreeBlock; ++side) {
        if (((used >> side) & 1u) == 0) {
            continue;
        }
        uint state = 0;
        if (side != 1 && !TreeBlockKeeps(job.options.y, job.cell.x, x, y, side, state)) {
            continue;
        }
        float u, v;
        TreeInBlock(job, x, y, side, state, u, v);
        const float keep = TreeRandom(state);
        // Le tri se fait avant le relief, cher, sur la forêt la plus dense des biomes ; quelques arbres isolés ailleurs.
        SowSite site = PrepareSite(u, v, radius);
        if (site.inBed) {
            continue;
        }
        float densest = 0.0;
        for (uint b = 0; b < biomeCount; ++b) {
            densest = max(densest, sowVegetation[0].biomes[b].humidity.z * max(ForestMask(site.noise, sowVegetation[0].biomes[b].zones.w + site.moreForest), 0.03));
        }
        if (keep >= densest) {
            continue;
        }
        const uint biome = SiteBiome(job, site);
        if (biome == MaxBiomes
            || keep >= sowVegetation[0].biomes[biome].humidity.z * max(ForestMask(site.noise, sowVegetation[0].biomes[biome].zones.w + site.moreForest), 0.03)) {
            continue;
        }
        const uint choice = GroveSpecies(site.flat, biome);
        uint firstVariant, variants;
        if (GroveSide(biome, choice, firstVariant, variants) != side) {
            continue;
        }
        // Bord d'un bosquet : à un demi-espacement dans les quatre directions, le biome (aux convenances d'ici, le
        // climat change peu sur ces distances) et l'espèce doivent garder ce côté et cette espèce.
        bool alone = true;
        const float reach = 0.5 * float(side) * step;
        for (uint k = 0; k < 4 && alone; ++k) {
            const float2 offset = k == 0 ? float2(reach, 0.0) : k == 1 ? float2(-reach, 0.0) : k == 2 ? float2(0.0, reach) : float2(0.0, -reach);
            const float3 beside = (tile.center.xyz + TreeDelta(u + offset.x, v + offset.y)) * radius;
            const uint other = GroveBiome(beside, site.weights, biomeCount);
            if (other != MaxBiomes && sowVegetation[0].biomes[other].humidity.z > 0.0) {
                uint otherFirst, otherVariants;
                const uint otherSide = GroveSide(other, GroveSpecies(beside, other), otherFirst, otherVariants);
                alone = otherSide == side && otherFirst == firstVariant;
            }
        }
        if (!alone) {
            continue;
        }
        // Trop pentu : un autre côté de bloc peut encore y poser le sien.
        if (Plant(site, firstVariant, variants, sowVegetation[0].biomes[biome].humidity.w, state, 0, first, second)) {
            return true;
        }
    }
    return false;
}

// Une place du sous-bois (jeunes arbres, buissons) : sur sa propre grille, sans les blocs d'espacement des arbres, plus
// clairsemé hors des forêts (UnderstoryOpen) ; écartée près du pied de l'arbre que chaque bloc employé pourrait poser,
// qu'il ait poussé ou non (le savoir demanderait le relief de chacun).
bool SowUnderstory(TreeJob job, uint c, out float4 first, out float4 second)
{
    first = float4(0.0);
    second = float4(0.0);
    const float radius = job.shape.x;
    const float step = float(TileQuads) / float(TreeGrid);
    const uint gi = c % TreeGrid;
    const uint gj = c / TreeGrid;
    const uint x = job.cell.z * TreeGrid + gi;
    const uint y = job.cell.w * TreeGrid + gj;
    const uint used = sowVegetation[0].counts.y;
    const uint biomeCount = min(sowVegetation[0].counts.x, MaxBiomes);
    uint state = TreeHash(job.options.y ^ TreeHash(job.cell.x * 0x632be5abu ^ TreeHash(x) ^ TreeHash(y) * 0x85ebca6bu) ^ UnderstorySeed);
    const float u = (float(gi) + 0.5 + (TreeRandom(state) - 0.5) * UnderstoryJitter) * step;
    const float v = (float(gj) + 0.5 + (TreeRandom(state) - 0.5) * UnderstoryJitter) * step;
    const float keep = TreeRandom(state);
    SowSite site = PrepareSite(u, v, radius);
    if (site.inBed) {
        return false;
    }
    float densest = 0.0;
    for (uint b = 0; b < biomeCount; ++b) {
        densest = max(densest, sowVegetation[0].biomes[b].soil.z * max(ForestMask(site.noise, sowVegetation[0].biomes[b].zones.w + site.moreForest), UnderstoryOpen));
    }
    if (keep >= densest) {
        return false;
    }
    for (uint side = 1; side <= MaxTreeBlock; ++side) {
        if (((used >> side) & 1u) == 0) {
            continue;
        }
        uint treeState = 0;
        if (side != 1) {
            TreeBlockKeeps(job.options.y, job.cell.x, x, y, side, treeState);
        }
        float tu, tv;
        TreeInBlock(job, x, y, side, treeState, tu, tv);
        const float2 gap = float2(tu - u, tv - v);
        if (dot(gap, gap) < UnderstoryClearance * UnderstoryClearance * step * step) {
            return false;
        }
    }
    const uint biome = SiteBiome(job, site);
    if (biome == MaxBiomes
        || keep >= sowVegetation[0].biomes[biome].soil.z * max(ForestMask(site.noise, sowVegetation[0].biomes[biome].zones.w + site.moreForest), UnderstoryOpen)) {
        return false;
    }
    const uint entry = sowVegetation[0].understorySpecies[biome][UnderstoryChoice(site.flat, biome)];
    return Plant(site, entry & 255u, max(entry >> 8, 1u), sowVegetation[0].biomes[biome].soil.w, state, 1, first, second);
}


groupshared uint treeBase;

// Semis d'une plaine (constants.job) : une place par thread, 2 TreeGrid² / GroupSize groupes par plaine. Un seul
// groupe par plaine laissait presque tout le GPU sans travail (7,6 ms pour 4 plaines sur une RX 7700 XT). Chaque
// groupe compte ses arbres, en réserve la place d'un coup dans la liste de la plaine (un atomique global par groupe),
// puis les écrit.
[shader("compute")]
[numthreads(GroupSize, 1, 1)]
void computeTrees(uint thread : SV_GroupIndex, uint3 group : SV_GroupID)
{
    const TreeJob job = treeJobs[constants.job];
    for (uint p = thread; p < 128; p += GroupSize) {
        const uint word = tile.permutation[p / 4][p % 4];
        permutation[4 * p + 0] = word & 255u;
        permutation[4 * p + 1] = (word >> 8) & 255u;
        permutation[4 * p + 2] = (word >> 16) & 255u;
        permutation[4 * p + 3] = word >> 24;
    }
    if (thread == 0) {
        treeCount = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    // Humidité du relief de la plaine : une petite grille (9 à 25 points sur une plaine), refaite par chacun de ses groupes.
    const uint wetSamples = WetnessSide() > 0 ? WetnessSamples() : 0;
    for (uint w = thread; w < wetSamples; w += GroupSize) {
        wetHeights[w] = WetnessHeight(w);
    }
    GroupMemoryBarrierWithGroupSync();
    BuildWetnessGrid(thread);
    GroupMemoryBarrierWithGroupSync();

    float4 first;
    float4 second;
    // Les groupes des arbres, puis ceux du sous-bois (TreeGrid² places chacun, un multiple de GroupSize).
    const uint place = group.x * GroupSize + thread;
    const bool sown = place < TreeGrid * TreeGrid ? SowPlace(job, place, first, second)
                                                  : SowUnderstory(job, place - TreeGrid * TreeGrid, first, second);
    uint slot = 0;
    if (sown) {
        InterlockedAdd(treeCount, 1u, slot);
    }
    GroupMemoryBarrierWithGroupSync();
    if (thread == 0) {
        uint base;
        InterlockedAdd(treeCounts[job.options.x], treeCount, base);
        treeBase = base;
    }
    GroupMemoryBarrierWithGroupSync();
    if (sown) {
        const uint at = job.options.x * 2 * TreeGrid * TreeGrid + treeBase + slot;
        trees[at * 2 + 0] = first;
        trees[at * 2 + 1] = second;
    }
}
