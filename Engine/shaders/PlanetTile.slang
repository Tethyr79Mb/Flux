// Tuiles des planètes calculées par le GPU : un groupe de threads par tuile écrit ses sommets (ModelVertex) et leur
// glissement vers la forme de la parente (MorphVertex), les mêmes que Planetology::BuildTile sur le CPU, qui sert de
// référence (Tests/src/PlanetGpuTests.cpp vérifie qu'ils s'accordent). Le travail en double (directions, points de
// départ du bruit, déformation au centre de la tuile) est fait par Planetology::PrepareTileGpu : ici tout est en float,
// relatif au centre de la tuile. La déformation (Warp) vaut 0,06 radian, multipliée ensuite par la fréquence des sommets
// (plusieurs milliers sur une planète comme la Terre) : il lui faut 1e-10 radian, que le float n'a pas sur sa valeur
// entière. Sa valeur au centre est donc calculée en double sur le CPU et rangée dans les points des couches déformées ;
// le GPU ne calcule que son changement depuis le centre (WarpChange), petit : le millimètre près du sol, quelques 1e-5
// de la taille de la tuile sur les plus grandes. Plus de doubles sur le GPU : ils vont 16 à 32 fois moins vite que les
// floats sur les cartes de jeu.
// Ce fichier garde la tuile du cube-sphère (entrées, grille, sommets, glissement, paquets des mesh shaders) ; le relief
// est dans PlanetRelief.slang (Height, le même que Terrain::GetHeight) et le semis des arbres dans PlanetTrees.slang
// (computeTrees : un groupe par plaine de VegetationRenderer, sur ce même relief au détail le plus fin).

#include "PlanetClimate.slang"
#include "TileVertex.slang"

static const uint TileQuads = 32;
static const uint TileSide = TileQuads + 1;
static const uint Wide = TileSide + 2;          // grille avec une rangée de plus autour (normales du bord)
static const uint Coarse = TileQuads / 2 + 3;   // sommets de la parente, de -2 à TileQuads + 2, de deux en deux
static const uint Columns = TileSide + 4;
static const uint OctaveCount = 53;
static const uint GroupSize = 256;
static const uint VertexCount = TileSide * TileSide + 4 * TileSide; // TileVertexCount
static const uint TilesPerPage = 256;                               // PlanetTileCompute::TilesPerPage
static const uint MeshletQuads = 8;                                 // TileMeshletQuads
static const uint MeshletSide = TileQuads / MeshletQuads;
static const uint MeshletCount = MeshletSide * MeshletSide;
static const uint RiverWords = Columns * Columns + 3; // TileGpuInputs::RiverWords

// Doit correspondre à Planetology::TileGpuInputs.
struct TileInputs
{
    float4 center; // xyz : direction du centre ; w : |v_c|
    float4 axisN;  // xyz : normale de la face ; w : rayon
    float4 axisS;  // xyz : axe s ; w : relief
    float4 axisT;  // xyz : axe t ; w : profondeur des jupes
    uint4 options; // x : octaves ; y : octaves de la parente ; z : niveau ; w : décalages des octaves (OctaveShift)
    uint4 wetness; // humidité du relief : x : octaves ; y : mailles de la grille par côté (0 : aucune) ; z : fondu (float) ;
                   // w : bit 0 si carve porte le creusement de l'érosion, bit 1 si river porte des rivières, bit 2 si
                   // lake porte des lacs, bit 3 si lakeLevel… la forme de leur rive, bit 4 si deposit porte des dépôts
    // Réglages de la forme (Terrain::ShapeConstants) : (chainStart, chainEnd, hillStart, hillEnd), (detailPlains,
    // detailHills, detailMountains, hillWeight), (gullyAmplitude, erosion, warpLarge, warpSmall), (peakChance,
    // craterChance, craterGain, tailles de cratères), (craterDepth, craterRim, craterWear, craterComplex).
    float4 shape[6];
    float4 columns[Columns];
    int4 cells[OctaveCount];
    float4 fractions[OctaveCount]; // couches déformées : au point déformé du centre
    uint4 permutation[32];
    // Creusement de la carte d'érosion (m) aux points des colonnes (ci, cj) de la grille, calculé par le CPU comme
    // Terrain::GetHeight ; trois de plus pour l'alignement.
    float carve[Columns * Columns + 3];
    // Lits des rivières aux mêmes points : berges sur les bits 0 à 7, lit sur 8 à 15, part du fond sur 16 à 23 ; et ce
    // fond (m au-dessus du rayon). Planetology::GetTileRivers.
    uint river[RiverWords];
    float riverFloor[RiverWords];
    float riverLevel[RiverWords];
    float riverCeiling[RiverWords];
    float riverBound[RiverWords]; // plancher des berges (Planetology::RiverPoint::bound)
    // Surface des lacs (m au-dessus du rayon) aux sommets de la tuile, si wetness.w a son bit 2 ; NoLake là où il n'y
    // en a pas. Planetology::GetTileLakes.
    float lake[TileSide * TileSide + 3];
    // Forme du sol autour des lacs aux points des colonnes (Terrain::GetLakePoint), si wetness.w a son bit 3 :
    // surface, sol de la carte, part du lac. Planetology::PrepareTileGpu.
    float lakeLevel[Columns * Columns + 3];
    float lakeGround[Columns * Columns + 3];
    float lakeWeight[Columns * Columns + 3];
    // Part du sol lissé par les dépôts de la carte aux mêmes points, si wetness.w a son bit 4 (TileGpuInputs::deposit).
    float deposit[Columns * Columns + 3];
};

struct Constants
{
    uint job;  // indice dans `inputs` et `stats`
    uint tileCase; // case de la tuile (PlanetTileCompute) : sa boîte dans tileBoxes, ses sommets dans sa page
};

[[vk::binding(0, 0)]] StructuredBuffer<TileInputs> inputs;
// Par tuile, distances au centre de la planète de ses sommets (forme de la parente comprise, sans les jupes) : x la
// plus petite (océan), z la plus grande ; y rayon de la sphère englobante (autour du centre de la tuile) ; w hauteur
// de la plus haute surface d'un lac au-dessus d'un sommet (0 : aucun lac). Puis, dans le second float4, x : le plus grand
// écart d'un sommet à la forme de la parente (m, sans les jupes), qui règle la découpe (PlanetRenderer::ReliefFactor).
[[vk::binding(1, 0)]] RWStructuredBuffer<float4> stats;
// Page de tuiles : la tuile écrit ses sommets compacts (TileVertex.slang, deux uint4 chacun) à partir de FirstVertex().
[[vk::binding(0, 1)]] RWStructuredBuffer<uint4> vertices;
// Boîte de quantification de chaque case (TileBox : deux float4), commune à toutes les pages.
[[vk::binding(1, 1)]] RWStructuredBuffer<float4> tileBoxes;
// Boîte de chaque paquet des mesh shaders (PlanetTileCompute::Meshlet : bas, haut) : MeshletCount par tuile.
[[vk::binding(2, 1)]] RWStructuredBuffer<float4> meshlets;
[[vk::push_constant]] ConstantBuffer<Constants> constants;
// Lue directement dans le buffer (une copie locale de 8 Ko déborderait des registres).
#define tile inputs[constants.job]

// Premier sommet de la tuile dans sa page.
uint FirstVertex() { return (constants.tileCase % TilesPerPage) * VertexCount; }

groupshared uint permutation[512];
groupshared float wideHeights[Wide * Wide];
groupshared uint wideZones[Wide * Wide]; // Terrain::Zones, deux demi-floats (packHalf2x16 : sans les types 16 bits
                                         // de f32tof16, qui demandent shaderInt16)
groupshared float coarseHeights[Coarse * Coarse];
// Humidité du relief : hauteurs du point et de ses quatre voisins pour chaque point de la grille, puis la grille.
static const uint MaxWetnessSide = 8; // Planetology::MaxWetnessSide
static const uint MaxWetnessPoints = (MaxWetnessSide + 1) * (MaxWetnessSide + 1);
groupshared float wetHeights[MaxWetnessPoints * 5];
groupshared float wetGrid[MaxWetnessPoints];
groupshared float lowestShared[GroupSize];
groupshared float radiusShared[GroupSize];
groupshared float highestShared[GroupSize];
groupshared float lakeShared[GroupSize];
// Boîtes des paquets en construction : bas xyz puis haut xyz de chacun, en OrderedFloat (min et max atomiques).
groupshared uint meshletBounds[MeshletCount * 6];
// Boîte de la tuile (ses positions, jupes comprises), de la même façon : celle de la quantification (TileBox).
groupshared uint tileBounds[6];

// Écart δ entre la direction du point (colonne ci, ligne cj de inputs.columns) et celle du centre, sans soustraire
// deux vecteurs unitaires voisins : v = v_c + Δv, |v|² = |v_c|² + Δa(a + a_c) + Δb(b + b_c).
float3 Delta(uint ci, uint cj)
{
    const float4 column = tile.columns[ci];
    const float4 row = tile.columns[cj];
    const float3 dv = tile.axisS.xyz * column.x + tile.axisT.xyz * row.z;
    const float growth = column.x * column.y + row.z * row.w;
    const float lc = tile.center.w;
    const float l = sqrt(lc * lc + growth);
    const float3 vc = tile.center.xyz * lc;
    return dv / l - vc * (growth / (l * lc * (l + lc)));
}

// Position relative au centre de la tuile : d.(R + h) - d_c.R = d_c.h + δ.(R + h).
float3 Local(float3 delta, float height)
{
    return tile.center.xyz * height + delta * (tile.axisN.w + height);
}

#include "PlanetRelief.slang"

// Point (i, j) de la grille large (0 à Wide - 1, décalage -1) ; colonne i + 1.
float3 WideLocal(uint i, uint j)
{
    return Local(Delta(i + 1, j + 1), wideHeights[j * Wide + i]);
}

// Sommet (ci, cj) de la parente (0 à Coarse - 1, décalage 2.ci - 2) ; colonne 2.ci.
float3 CoarseLocal(uint ci, uint cj)
{
    return Local(Delta(2 * ci, 2 * cj), coarseHeights[cj * Coarse + ci]);
}

struct TileVertex
{
    float3 position;
    float3 normal;
    float3 morphOffset;
    float3 morphNormal;
};

// Sommet (i, j) de la tuile (0 à TileQuads) et son glissement, comme BuildTile.
float2 WideZones(uint i, uint j)
{
    const uint packed = wideZones[(j + 1) * Wide + (i + 1)];
    return unpackHalf2x16ToFloat(packed);
}

// Où le sommet (i, j) arrive à la forme de la parente : le milieu des deux sommets de la parente dont il est le milieu
// (le même deux fois s'il est à elle).
float3 MorphTarget(uint i, uint j)
{
    const uint i0 = i & ~1u;
    const uint j0 = j & ~1u;
    const uint i1 = i0 + (i & 1u) * 2;
    const uint j1 = j0 + (j & 1u) * 2;
    return (CoarseLocal(i0 / 2 + 1, j0 / 2 + 1) + CoarseLocal(i1 / 2 + 1, j1 / 2 + 1)) * 0.5;
}

// Point de la grille sous la jupe k : le bord parcouru dans le sens trigonométrique (bas, droite, haut, gauche).
uint2 SkirtPoint(uint k)
{
    const uint edge = k / TileSide;
    const uint m = k % TileSide;
    return edge == 0 ? uint2(m, 0) : edge == 1 ? uint2(TileQuads, m) : edge == 2 ? uint2(TileQuads - m, TileQuads) : uint2(0, TileQuads - m);
}

// Descente de la jupe au point (i, j) du bord, vers le centre de la planète.
float3 SkirtDrop(uint2 at)
{
    return (tile.center.xyz + Delta(at.x + 2, at.y + 2)) * tile.axisT.w;
}

TileVertex BuildVertex(uint i, uint j)
{
    TileVertex vertex;
    const uint wi = i + 1;
    const uint wj = j + 1;
    vertex.position = WideLocal(wi, wj);
    const float3 along = WideLocal(wi + 1, wj) - WideLocal(wi - 1, wj);
    const float3 across = WideLocal(wi, wj + 1) - WideLocal(wi, wj - 1);
    vertex.normal = normalize(cross(along, across));
    if (tile.options.z == 0) {
        vertex.morphOffset = float3(0.0, 0.0, 0.0);
        vertex.morphNormal = vertex.normal;
        return vertex;
    }
    // Les deux sommets de la parente dont celui-ci est le milieu (le même deux fois s'il est à elle).
    const uint i0 = i & ~1u;
    const uint j0 = j & ~1u;
    const uint i1 = i0 + (i & 1u) * 2;
    const uint j1 = j0 + (j & 1u) * 2;
    const uint2 c0 = uint2(i0 / 2 + 1, j0 / 2 + 1);
    const uint2 c1 = uint2(i1 / 2 + 1, j1 / 2 + 1);
    const float3 target = MorphTarget(i, j);
    const float3 n0 = normalize(cross(CoarseLocal(c0.x + 1, c0.y) - CoarseLocal(c0.x - 1, c0.y),
                                      CoarseLocal(c0.x, c0.y + 1) - CoarseLocal(c0.x, c0.y - 1)));
    const float3 n1 = normalize(cross(CoarseLocal(c1.x + 1, c1.y) - CoarseLocal(c1.x - 1, c1.y),
                                      CoarseLocal(c1.x, c1.y + 1) - CoarseLocal(c1.x, c1.y - 1)));
    vertex.morphOffset = target - vertex.position;
    vertex.morphNormal = normalize(n0 + n1);
    return vertex;
}

// zones : Terrain::Zones ; wet : l'humidité du relief ; river : la rivière (RiverAt : lit, berges). Rangés dans les
// coordonnées de texture (PackZones, PackGround), lues par vertexPlanet pour les biomes, le climat et le sol.
// lake : MorphVertex::lake (LakeAt), lu par vertexOcean. Rend le sommet tel que les shaders le liront (quantifié).
TileVertexData Write(uint index, TileBox box, TileVertex vertex, float2 zones, float wet, float3 river, float lake)
{
    TileVertexData data;
    data.position = vertex.position;
    data.normal = vertex.normal;
    data.uv = float2(PackZones(zones), PackGround(wet, river.x, river.y));
    data.morphOffset = vertex.morphOffset;
    data.morphNormal = vertex.morphNormal;
    data.lake = lake;
    uint4 a;
    uint4 b;
    PackTileVertex(box, data, a, b);
    const uint v = (FirstVertex() + index) * 2;
    vertices[v] = a;
    vertices[v + 1] = b;
    data.position = TilePosition(box, a);
    data.morphOffset = TileMorphOffset(box, a);
    return data;
}

static const float NoLake = -3.0e38;      // ErosionMap::NoLake
static const float NoLakeDepth = -1.0e4;  // Planetology::NoLakeDepth
static const float ShoreDepth = -1.0;     // Planetology::ShoreDepth

// Surface d'un lac au-dessus du sommet (i, j) de la tuile (m), comme BuildTile : NoLakeDepth loin des lacs.
float LakeAt(uint i, uint j)
{
    if ((tile.wetness.w & 4u) == 0) {
        return NoLakeDepth;
    }
    const float level = tile.lake[j * TileSide + i];
    if (level != NoLake) {
        return level - wideHeights[(j + 1) * Wide + (i + 1)];
    }
    // Voisin d'un sommet mouillé : l'eau juste sous son sol, pour que le bord de l'eau rejoigne la rive au lieu de
    // plonger vers la mer (des parois d'eau à pic). Comme BuildTile.
    for (uint n = 0; n < 9; ++n) {
        const int2 at = int2(i, j) + int2(int(n % 3) - 1, int(n / 3) - 1);
        if (all(at >= 0) && all(at < int(TileSide)) && tile.lake[at.y * TileSide + at.x] != NoLake) {
            return ShoreDepth;
        }
    }
    return NoLakeDepth;
}

// Jupe sous un sommet d'un lac : la même surface que le bord.
float SkirtLake(float lake)
{
    return lake > NoLakeDepth * 0.5 ? lake + tile.axisT.w : lake;
}

// Un float en entier qui garde l'ordre (les négatifs inversés) : InterlockedMin et InterlockedMax s'y appliquent.
uint OrderedFloat(float value)
{
    const uint bits = asuint(value);
    return (bits & 0x80000000u) != 0 ? ~bits : bits | 0x80000000u;
}

float FromOrdered(uint bits)
{
    return asfloat((bits & 0x80000000u) != 0 ? bits & 0x7FFFFFFFu : ~bits);
}

// Le point (sommet, jupe ou forme parente) entre dans la boîte des paquets qui touchent le point (i, j) de la grille :
// jusqu'à quatre sur le bord de deux paquets.
void AddToMeshlets(uint i, uint j, float3 position)
{
    const uint2 last = min(uint2(i, j) / MeshletQuads, MeshletSide - 1);
    const uint2 first = uint2(i % MeshletQuads == 0 && i > 0 ? i / MeshletQuads - 1 : last.x,
                              j % MeshletQuads == 0 && j > 0 ? j / MeshletQuads - 1 : last.y);
    for (uint my = first.y; my <= last.y; ++my) {
        for (uint mx = first.x; mx <= last.x; ++mx) {
            const uint at = (my * MeshletSide + mx) * 6;
            for (uint axis = 0; axis < 3; ++axis) {
                const uint value = OrderedFloat(position[axis]);
                InterlockedMin(meshletBounds[at + axis], value);
                InterlockedMax(meshletBounds[at + 3 + axis], value);
            }
        }
    }
}

// Distance au centre de la planète d'un point relatif au centre de la tuile.
float FromPlanetCenter(float3 local)
{
    return length(tile.center.xyz * tile.axisN.w + local);
}

[shader("compute")]
[numthreads(GroupSize, 1, 1)]
void computeMain(uint thread : SV_GroupIndex)
{
    for (uint p = thread; p < 128; p += GroupSize) {
        const uint word = tile.permutation[p / 4][p % 4];
        permutation[4 * p + 0] = word & 255u;
        permutation[4 * p + 1] = (word >> 8) & 255u;
        permutation[4 * p + 2] = (word >> 16) & 255u;
        permutation[4 * p + 3] = word >> 24;
    }
    for (uint b = thread; b < MeshletCount * 6; b += GroupSize) {
        meshletBounds[b] = b % 6 < 3 ? 0xFFFFFFFFu : 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    // Hauteurs : la grille large avec les octaves de la tuile, celle de la parente avec les siennes, puis celles de
    // l'humidité du relief (relief grossier), dans la même boucle pour occuper tous les threads.
    const uint wetSamples = WetnessSide() > 0 ? WetnessSamples() : 0;
    for (uint p = thread; p < Wide * Wide + Coarse * Coarse + wetSamples; p += GroupSize) {
        if (p >= Wide * Wide + Coarse * Coarse) {
            wetHeights[p - Wide * Wide - Coarse * Coarse] = WetnessHeight(p - Wide * Wide - Coarse * Coarse);
            continue;
        }
        if (p < Wide * Wide) {
            const uint i = p % Wide;
            const uint j = p / Wide;
            float2 zones;
            const float3 delta = Delta(i + 1, j + 1);
            const float fine = Height(delta, tile.options.x, zones);
            wideHeights[p] = ShapedAt(fine, Carve(i + 1, j + 1), delta, tile.options.x, i + 1, j + 1);
            wideZones[p] = packHalf2x16(zones);
        } else {
            const uint c = p - Wide * Wide;
            const uint ci = c % Coarse;
            const uint cj = c / Coarse;
            const float3 delta = Delta(2 * ci, 2 * cj);
            const float fine = Height(delta, tile.options.y);
            coarseHeights[c] = ShapedAt(fine, Carve(2 * ci, 2 * cj), delta, tile.options.y, 2 * ci, 2 * cj);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    BuildWetnessGrid(thread);
    GroupMemoryBarrierWithGroupSync();

    // Boîte de la tuile et plus grand glissement d'abord : les sommets sont rangés en 16 bits dedans (TileVertex.slang).
    if (thread < 6) {
        tileBounds[thread] = thread < 3 ? 0xFFFFFFFFu : 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    float error = 0.0;
    for (uint v = thread; v < VertexCount; v += GroupSize) {
        const bool skirt = v >= TileSide * TileSide;
        const uint2 at = skirt ? SkirtPoint(v - TileSide * TileSide) : uint2(v % TileSide, v / TileSide);
        float3 position = WideLocal(at.x + 1, at.y + 1);
        if (tile.options.z > 0) {
            error = max(error, length(MorphTarget(at.x, at.y) - position)); // les jupes glissent comme leur bord
        }
        if (skirt) {
            position -= SkirtDrop(at);
        }
        for (uint axis = 0; axis < 3; ++axis) {
            const uint value = OrderedFloat(position[axis]);
            InterlockedMin(tileBounds[axis], value);
            InterlockedMax(tileBounds[3 + axis], value);
        }
    }
    lowestShared[thread] = error;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = GroupSize / 2; stride > 0; stride /= 2) {
        if (thread < stride) {
            lowestShared[thread] = max(lowestShared[thread], lowestShared[thread + stride]);
        }
        GroupMemoryBarrierWithGroupSync();
    }
    error = lowestShared[0];
    TileBox box;
    box.low = float3(FromOrdered(tileBounds[0]), FromOrdered(tileBounds[1]), FromOrdered(tileBounds[2]));
    box.step = (float3(FromOrdered(tileBounds[3]), FromOrdered(tileBounds[4]), FromOrdered(tileBounds[5])) - box.low) * (1.0 / 65535.0);
    box.morphStep = error * (1.0 / 32767.0);
    if (thread == 0) {
        tileBoxes[constants.tileCase * 2] = float4(box.low, box.morphStep);
        tileBoxes[constants.tileCase * 2 + 1] = float4(box.step, 0.0);
        stats[constants.job * 2 + 1] = float4(error, 0.0, 0.0, 0.0);
    }
    GroupMemoryBarrierWithGroupSync(); // lowestShared[0] lu par tous avant d'être réécrit

    // Puis les sommets, et les mesures sur ce que les shaders liront (quantifié) : sphères et boîtes des paquets les
    // englobent exactement.
    float lowest = 1.0e30;
    float highest = 0.0;
    float radius = 0.0;
    float lake = 0.0;
    for (uint v = thread; v < TileSide * TileSide; v += GroupSize) {
        const TileVertexData vertex = Write(v, box, BuildVertex(v % TileSide, v / TileSide), WideZones(v % TileSide, v / TileSide),
                                            SampleWetness(float(v % TileSide), float(v / TileSide)),
                                            RiverAt(v % TileSide + 2, v / TileSide + 2), LakeAt(v % TileSide, v / TileSide));
        lake = max(lake, vertex.lake);
        const float3 target = vertex.position + vertex.morphOffset;
        AddToMeshlets(v % TileSide, v / TileSide, vertex.position);
        AddToMeshlets(v % TileSide, v / TileSide, target);
        const float fromCenter = FromPlanetCenter(vertex.position);
        const float targetFromCenter = FromPlanetCenter(target);
        lowest = min(lowest, min(fromCenter, targetFromCenter));
        highest = max(highest, max(fromCenter, targetFromCenter));
        radius = max(radius, max(length(vertex.position), length(target)));
    }
    // Jupes : le bord descendu vers le centre de la planète ; mêmes normale et glissement que leur bord.
    for (uint k = thread; k < 4 * TileSide; k += GroupSize) {
        const uint2 at = SkirtPoint(k);
        TileVertex built = BuildVertex(at.x, at.y);
        built.position -= SkirtDrop(at);
        // L'eau d'un lac y reste à la surface de celle du bord.
        const TileVertexData vertex = Write(TileSide * TileSide + k, box, built, WideZones(at.x, at.y), SampleWetness(float(at.x), float(at.y)),
                                            RiverAt(at.x + 2, at.y + 2), SkirtLake(LakeAt(at.x, at.y)));
        radius = max(radius, length(vertex.position + vertex.morphOffset));
        AddToMeshlets(at.x, at.y, vertex.position);
        AddToMeshlets(at.x, at.y, vertex.position + vertex.morphOffset);
    }

    lowestShared[thread] = lowest;
    radiusShared[thread] = radius;
    highestShared[thread] = highest;
    lakeShared[thread] = lake;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = GroupSize / 2; stride > 0; stride /= 2) {
        if (thread < stride) {
            lowestShared[thread] = min(lowestShared[thread], lowestShared[thread + stride]);
            radiusShared[thread] = max(radiusShared[thread], radiusShared[thread + stride]);
            highestShared[thread] = max(highestShared[thread], highestShared[thread + stride]);
            lakeShared[thread] = max(lakeShared[thread], lakeShared[thread + stride]);
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (thread == 0) {
        stats[constants.job * 2] = float4(lowestShared[0], radiusShared[0], highestShared[0], lakeShared[0]);
    }
    // Les boîtes sont complètes : la réduction ci-dessus a passé des barrières depuis le dernier AddToMeshlets.
    if (thread < MeshletCount) {
        const uint at = thread * 6;
        const uint slot = ((constants.tileCase % TilesPerPage) * MeshletCount + thread) * 2;
        meshlets[slot] = float4(FromOrdered(meshletBounds[at]), FromOrdered(meshletBounds[at + 1]),
                                FromOrdered(meshletBounds[at + 2]), 0.0);
        meshlets[slot + 1] = float4(FromOrdered(meshletBounds[at + 3]), FromOrdered(meshletBounds[at + 4]),
                                    FromOrdered(meshletBounds[at + 5]), 0.0);
    }
}

#include "PlanetTrees.slang"
