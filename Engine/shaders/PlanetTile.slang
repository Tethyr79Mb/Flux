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
// Le relief (Height) doit rester le même que Terrain::GetHeight dans Engine/src/Planetology/Planet.cpp.
// Arbres (computeTrees) : un groupe par plaine de VegetationRenderer sème ses arbres sur ce même relief, au détail le
// plus fin (celui du sol vu de près).

#include "PlanetClimate.slang"

static const uint TileQuads = 32;
static const uint TileSide = TileQuads + 1;
static const uint Wide = TileSide + 2;          // grille avec une rangée de plus autour (normales du bord)
static const uint Coarse = TileQuads / 2 + 3;   // sommets de la parente, de -2 à TileQuads + 2, de deux en deux
static const uint Columns = TileSide + 4;
static const uint OctaveCount = 53;
static const uint GroupSize = 256;
static const uint VertexCount = TileSide * TileSide + 4 * TileSide; // TileVertexCount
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
                   // lake porte des lacs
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
};

struct Constants
{
    uint job;         // indice dans `inputs` et `stats`
    uint firstVertex; // premier sommet de la tuile dans les buffers de sa page (PlanetTileCompute)
};

[[vk::binding(0, 0)]] StructuredBuffer<TileInputs> inputs;
// Par tuile, distances au centre de la planète de ses sommets (forme de la parente comprise, sans les jupes) : x la
// plus petite (océan), z la plus grande ; y rayon de la sphère englobante (autour du centre de la tuile) ; w hauteur
// de la plus haute surface d'un lac au-dessus d'un sommet (0 : aucun lac).
[[vk::binding(1, 0)]] RWStructuredBuffer<float4> stats;
// Page de tuiles : la tuile écrit à partir de constants.firstVertex.
[[vk::binding(0, 1)]] RWStructuredBuffer<float> vertices; // ModelVertex : position, normale, uv (8 floats)
[[vk::binding(1, 1)]] RWStructuredBuffer<float> morph;    // MorphVertex : décalage, normale, lac (7 floats)
// Boîte de chaque paquet des mesh shaders (PlanetTileCompute::Meshlet : bas, haut) : MeshletCount par tuile.
[[vk::binding(2, 1)]] RWStructuredBuffer<float4> meshlets;
[[vk::push_constant]] ConstantBuffer<Constants> constants;
// Lue directement dans le buffer (une copie locale de 8 Ko déborderait des registres).
#define tile inputs[constants.job]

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

// Réglages du relief, comme dans Planet.cpp ; ceux que la planète peut changer sont dans tile.shape.
static const float Foothills = 0.05;
static const float ChainBase = 0.2;
static const float PeakHeight = 0.85;
static const float PeakSecondary = 0.45;
static const float PeakSlabInner = 0.35;
static const float PeakSlabOuter = 0.5;
static const float PeakLowest = 0.35;
static const float PeakRadius = 0.75;
static const float PeakShape = 1.6;
static const float PeakTop = 0.5;
static const float PeakTip = 0.05;
static const float PeakAsymmetry = 0.2;
static const float PeakElongation = 0.1;
static const float PeakSpurs = 0.25;
static const float PeakSpurSharpness = 6.0;
static const uint PeakSpurCount = 4;
static const float PeakStretchSoftness = 0.2;
static const float PeakBlend = 0.04;
static const float GullyStartSlope = 0.08;
static const float GullyFullSlope = 0.35;
static const float GullyGain = 0.5;
static const float GullyBranch = 1.5;
static const float GullyJitter = 0.5;
static const float GullySharpness = 4.0;
static const float GullyWeight = 0.5;
static const float HillGullies = 0.5;
static const float PeakRidgeHeight = 0.3;
static const float MountainWeight = 0.85;
static const float CraterRadius = 0.18;
static const float CraterReach = 2.5;
static const float CraterSlabInner = 0.15;
static const float CraterSlabOuter = 0.2;
static const uint CraterCopies = 4;
static const float3 CraterCopyCell = float3(17.0, 31.0, 47.0);
static const float3 CraterCopyShift = float3(0.37, 0.71, 0.53);
static const float CraterFloor = 0.5;
static const float CraterPeak = 0.35;
static const float CraterPeakRadius = 0.25;
static const float CraterWorn = 0.8;

// Échelle d'une couche (LayerScale dans Planet.cpp) : largeur des continents, des zones, des montagnes ou rayon des
// plus grands cratères.
static const uint ScaleContinent = 0;
static const uint ScaleZone = 1;
static const uint ScaleMountain = 2;
static const uint ScaleCrater = 3;

// Couches du relief, comme Layers dans Planet.cpp : premières et dernières octaves, gain, échelle, érosion et octaves
// dont la pente compte.
struct Layer
{
    uint first;
    uint last;
    float gain;
    uint scale;
    float erosion;
    uint erodedOctaves;
};
static const Layer Layers[10] = {
    { 0, 5, 0.5, ScaleContinent, 0.0, 0 },   // continents
    { 1, 3, 0.5, ScaleZone, 0.0, 0 },     // zones des chaînes de montagnes
    { 2, 5, 0.5, ScaleZone, 0.0, 0 },     // zones de collines
    { 2, 4, 0.5, ScaleMountain, 0.0, 0 }, // sommets
    { 4, 9, 0.5, ScaleMountain, 4.0, 5 }, // collines
    { 6, 22, 0.58, ScaleZone, 3.0, 6 },   // détail
    { 0, 3, 0.5, ScaleZone, 0.0, 0 },     // grande déformation
    { 3, 6, 0.5, ScaleZone, 0.0, 0 },     // petite déformation
    { 3, 7, 0.5, ScaleMountain, 0.0, 0 }, // ravines
    { 0, 10, 0.5, ScaleCrater, 0.0, 0 },  // cratères
};

// Octaves qu'une couche perd plus tôt (Terrain::GetScaleShift, GetZoneShift, GetContinentShift et GetCraterShift, 8 bits
// chacun dans options.w).
uint OctaveShift(uint scale)
{
    const uint at = scale == ScaleMountain ? 0u : scale == ScaleZone ? 8u : scale == ScaleContinent ? 16u : 24u;
    return (tile.options.w >> at) & 0xFFu;
}

float Fade(float t) { return t * t * t * (t * (t * 6.0 - 15.0) + 10.0); }
float FadeSlope(float t) { return 30.0 * t * t * (t * (t - 2.0) + 1.0); }

// Vecteur du gradient de Perlin choisi par hash (GradientVector dans Planet.cpp).
float3 GradientVector(uint hash)
{
    const uint h = hash & 15u;
    const float su = (h & 1u) != 0 ? -1.0 : 1.0;
    const float sv = (h & 2u) != 0 ? -1.0 : 1.0;
    float3 g = float3(0.0, 0.0, 0.0);
    if (h < 8) { g.x += su; } else { g.y += su; }
    if (h < 4) { g.y += sv; } else if (h == 12 || h == 14) { g.x += sv; } else { g.z += sv; }
    return g;
}

// Bruit de Perlin dans la maille `cell` (non masquée) en f (0 à 1) : x la valeur, yzw sa pente (Terrain::Noise).
float4 Noise(int3 cell, float3 f)
{
    typealias V = float3;
    typealias T = float;
    const int3 c = cell & 255;
    const V u = V(Fade(f.x), Fade(f.y), Fade(f.z));
    const V du = V(FadeSlope(f.x), FadeSlope(f.y), FadeSlope(f.z));
    const uint A = permutation[c.x] + uint(c.y);
    const uint AA = permutation[A] + uint(c.z);
    const uint AB = permutation[A + 1] + uint(c.z);
    const uint B = permutation[c.x + 1] + uint(c.y);
    const uint BA = permutation[B] + uint(c.z);
    const uint BB = permutation[B + 1] + uint(c.z);
    const V ga = V(GradientVector(permutation[AA])), gb = V(GradientVector(permutation[BA]));
    const V gc = V(GradientVector(permutation[AB])), gd = V(GradientVector(permutation[BB]));
    const V ge = V(GradientVector(permutation[AA + 1])), gf = V(GradientVector(permutation[BA + 1]));
    const V gg = V(GradientVector(permutation[AB + 1])), gh = V(GradientVector(permutation[BB + 1]));
    const V x = V(T(1.0), T(0.0), T(0.0)), y = V(T(0.0), T(1.0), T(0.0)), z = V(T(0.0), T(0.0), T(1.0));
    const T va = dot(ga, f), vb = dot(gb, f - x), vc = dot(gc, f - y);
    const T vd = dot(gd, f - x - y), ve = dot(ge, f - z), vf = dot(gf, f - x - z);
    const T vg = dot(gg, f - y - z), vh = dot(gh, f - x - y - z);
    const T k1 = vb - va, k2 = vc - va, k3 = ve - va;
    const T k4 = va - vb - vc + vd, k5 = va - vc - ve + vg, k6 = va - vb - ve + vf;
    const T k7 = -va + vb + vc - vd + ve - vf - vg + vh;
    const T value = va + u.x * k1 + u.y * k2 + u.z * k3 + u.x * u.y * k4 + u.y * u.z * k5 + u.z * u.x * k6
                  + u.x * u.y * u.z * k7;
    V gradient = ga + (gb - ga) * u.x + (gc - ga) * u.y + (ge - ga) * u.z + (ga - gb - gc + gd) * (u.x * u.y)
               + (ga - gc - ge + gg) * (u.y * u.z) + (ga - gb - ge + gf) * (u.z * u.x)
               + (-ga + gb + gc - gd + ge - gf - gg + gh) * (u.x * u.y * u.z);
    gradient += V(du.x * (k1 + u.y * k4 + u.z * k6 + u.y * u.z * k7),
                  du.y * (k2 + u.z * k5 + u.x * k4 + u.z * u.x * k7),
                  du.z * (k3 + u.x * k6 + u.y * k5 + u.x * u.y * k7));
    return vector<T, 4>(value, gradient.x, gradient.y, gradient.z);
}

// Valeur au point de départ (v) et son changement jusqu'au point d'arrivée (d) : les opérations ne mêlent jamais les
// deux, si bien que le changement reste précis par rapport à lui-même même quand la valeur est grande (WarpChange).
struct Shifted
{
    float v;
    float d;
};
struct Shifted3
{
    float3 v;
    float3 d;
};
Shifted MakeShifted(float v, float d) { Shifted r; r.v = v; r.d = d; return r; }
Shifted3 MakeShifted3(float3 v, float3 d) { Shifted3 r; r.v = v; r.d = d; return r; }
Shifted operator+(Shifted a, Shifted b) { return MakeShifted(a.v + b.v, a.d + b.d); }
Shifted operator-(Shifted a, Shifted b) { return MakeShifted(a.v - b.v, a.d - b.d); }
Shifted operator+(Shifted a, float b) { return MakeShifted(a.v + b, a.d); }
Shifted operator*(Shifted a, float b) { return MakeShifted(a.v * b, a.d * b); }
Shifted operator*(Shifted a, Shifted b) { return MakeShifted(a.v * b.v, a.v * b.d + a.d * (b.v + b.d)); }
Shifted3 operator+(Shifted3 a, Shifted3 b) { return MakeShifted3(a.v + b.v, a.d + b.d); }
Shifted3 operator-(Shifted3 a, Shifted3 b) { return MakeShifted3(a.v - b.v, a.d - b.d); }
Shifted3 operator-(Shifted3 a, float3 b) { return MakeShifted3(a.v - b, a.d); }
Shifted3 operator*(float3 a, Shifted b) { return MakeShifted3(a * b.v, a * b.d); }
Shifted3 operator*(Shifted3 a, Shifted b) { return MakeShifted3(a.v * b.v, a.v * b.d + a.d * (b.v + b.d)); }
Shifted Dot(float3 a, Shifted3 b) { return MakeShifted(dot(a, b.v), dot(a, b.d)); }
Shifted Dot(Shifted3 a, Shifted3 b) { return MakeShifted(dot(a.v, b.v), dot(a.v, b.d) + dot(a.d, b.v + b.d)); }
Shifted At(Shifted3 a, uint i) { return MakeShifted(a.v[i], a.d[i]); }
Shifted3 Join(Shifted x, Shifted y, Shifted z) { return MakeShifted3(float3(x.v, y.v, z.v), float3(x.d, y.d, z.d)); }
Shifted Fade(Shifted t) { return t * t * t * ((t * (t * 6.0 + -15.0)) + 10.0); }
Shifted FadeSlope(Shifted t) { return t * t * ((t * (t + -2.0)) + 1.0) * 30.0; }

// Pente du bruit (Noise) dans la maille `cell` au point f et son changement jusqu'à f + e, sur les mêmes formules.
Shifted3 GradientChange(int3 cell, float3 f, float3 e)
{
    const int3 c = cell & 255;
    const Shifted3 p = MakeShifted3(f, e);
    const Shifted ux = Fade(At(p, 0)), uy = Fade(At(p, 1)), uz = Fade(At(p, 2));
    const Shifted dux = FadeSlope(At(p, 0)), duy = FadeSlope(At(p, 1)), duz = FadeSlope(At(p, 2));
    const uint A = permutation[c.x] + uint(c.y);
    const uint AA = permutation[A] + uint(c.z);
    const uint AB = permutation[A + 1] + uint(c.z);
    const uint B = permutation[c.x + 1] + uint(c.y);
    const uint BA = permutation[B] + uint(c.z);
    const uint BB = permutation[B + 1] + uint(c.z);
    const float3 ga = GradientVector(permutation[AA]), gb = GradientVector(permutation[BA]);
    const float3 gc = GradientVector(permutation[AB]), gd = GradientVector(permutation[BB]);
    const float3 ge = GradientVector(permutation[AA + 1]), gf = GradientVector(permutation[BA + 1]);
    const float3 gg = GradientVector(permutation[AB + 1]), gh = GradientVector(permutation[BB + 1]);
    const float3 x = float3(1.0, 0.0, 0.0), y = float3(0.0, 1.0, 0.0), z = float3(0.0, 0.0, 1.0);
    const Shifted va = Dot(ga, p), vb = Dot(gb, p - x), vc = Dot(gc, p - y);
    const Shifted vd = Dot(gd, p - (x + y)), ve = Dot(ge, p - z), vf = Dot(gf, p - (x + z));
    const Shifted vg = Dot(gg, p - (y + z)), vh = Dot(gh, p - (x + y + z));
    const Shifted k1 = vb - va, k2 = vc - va, k3 = ve - va;
    const Shifted k4 = va - vb - vc + vd, k5 = va - vc - ve + vg, k6 = va - vb - ve + vf;
    const Shifted k7 = vb + vc - vd + ve - vf - vg + vh - va;
    const Shifted xy = ux * uy, yz = uy * uz, zx = uz * ux;
    Shifted3 gradient = MakeShifted3(ga, float3(0.0)) + (gb - ga) * ux + (gc - ga) * uy + (ge - ga) * uz
                      + (ga - gb - gc + gd) * xy + (ga - gc - ge + gg) * yz + (ga - gb - ge + gf) * zx
                      + (-ga + gb + gc - gd + ge - gf - gg + gh) * (xy * uz);
    gradient = gradient + Join(dux * (k1 + uy * k4 + uz * k6 + yz * k7),
                               duy * (k2 + uz * k5 + ux * k4 + zx * k7),
                               duz * (k3 + ux * k6 + uy * k5 + xy * k7));
    return gradient;
}

// Pente du bruit au point f0 de la maille `cell` (d'une octave de la déformation, au centre de la tuile) et son
// changement jusqu'à f0 + e. Quand le trajet change de maille, il passe par la face commune, où les deux mailles donnent
// la même pente : chaque bout reste un petit changement dans une seule maille. Au-delà d'une maille d'écart (grandes
// tuiles, dont les sommets sont loin les uns des autres), les deux pentes directement.
Shifted3 NoiseGradientChange(int3 cell, float3 f0, float3 e)
{
    const float3 crossing = floor(f0 + e);
    if (any(abs(crossing) > 1.0)) {
        const float3 start = Noise(cell, f0).yzw;
        const float3 f = f0 + e;
        const float3 floored = floor(f);
        return MakeShifted3(start, Noise(cell + int3(floored), f - floored).yzw - start);
    }
    Shifted3 change = GradientChange(cell, f0, float3(0.0));
    int3 at = cell;
    float3 from = f0;
    float3 step = float3(0.0);
    for (uint axis = 0; axis < 3; ++axis) {
        if (crossing[axis] == 0.0) {
            step[axis] = e[axis];
            continue;
        }
        // Jusqu'à la face (soustraction exacte : f0 est près d'elle), puis le reste de l'autre côté.
        const float face = crossing[axis] > 0.0 ? 1.0 : 0.0;
        step[axis] = face - from[axis];
        change.d += GradientChange(at, from, step).d;
        from += step;
        from[axis] = 1.0 - face;
        step = float3(0.0);
        step[axis] = (f0[axis] - face) + e[axis];
        at[axis] += int(crossing[axis]);
    }
    change.d += GradientChange(at, from, step).d;
    return change;
}

// Octave o au point `point` (écart au point du centre de la tuile) : sa maille (cell, non masquée) et la place dedans
// (f). `shift` 0,5 : la maille la plus proche plutôt que celle d'en dessous.
void Lattice(uint o, float3 point, float shift, out int3 cell, out float3 f)
{
    const float4 fraction = tile.fractions[o];
    const float3 q = fraction.xyz + point * fraction.w;
    const float3 floored = floor(q + shift);
    cell = tile.cells[o].xyz + int3(floored);
    f = q - floored;
}

uint FirstOctaveIndex(uint layer)
{
    uint index = 0;
    for (uint l = 0; l < layer; ++l) { index += Layers[l].last - Layers[l].first; }
    return index;
}

float3 Tangent(float3 v, float3 direction) { return v - direction * dot(v, direction); }

// Terrain::Fbm : `point` = direction (déformée ou non) - direction du centre de la tuile.
// Terrain::Fbm ; slopeOut : pente des octaves érodées (par radian).
float Fbm(float3 point, float3 direction, uint layer, uint octaves, float slopeScale, out float3 slopeOut)
{
    const Layer L = Layers[layer];
    const float total = (1.0 - pow(L.gain, float(L.last - L.first))) / (1.0 - L.gain);
    // Fréquences déjà multipliées dans fractions.w ; la couche perd ses octaves OctaveShift niveaux plus tôt.
    const uint shift = OctaveShift(L.scale);
    const uint last = min(L.last, octaves > shift ? octaves - shift : 0);
    const uint base = FirstOctaveIndex(layer);
    float sum = 0.0;
    float amplitude = 1.0 / total;
    float3 slope = float3(0.0, 0.0, 0.0);
    for (uint k = L.first; k < last; ++k) {
        const uint o = base + k - L.first;
        int3 cell;
        float3 f;
        Lattice(o, point, 0.0, cell, f);
        const float4 n = Noise(cell, f);
        if (k - L.first < L.erodedOctaves) {
            slope += Tangent(n.yzw, direction) * (tile.fractions[o].w * amplitude);
        }
        const float steep = slopeScale * length(slope);
        sum += amplitude * n.x / (1.0 + L.erosion * tile.shape[2].y * steep * steep);
        amplitude *= L.gain;
    }
    slopeOut = slope;
    return sum;
}

float Fbm(float3 point, float3 direction, uint layer, uint octaves, float slopeScale)
{
    float3 slope;
    return Fbm(point, direction, layer, octaves, slopeScale, slope);
}

float PeakRandom(uint h, uint index) { return float(permutation[h + index]) / 255.0; }
float3 PeakVector(uint h, uint index)
{
    return float3(PeakRandom(h, index), PeakRandom(h, index + 1), PeakRandom(h, index + 2)) - 0.5;
}

// Terrain::Peaks : hauteur des sommets (0 à 1) et sa pente `slope` (par radian, tangente).
float Peaks(float3 point, float3 direction, uint octaves, out float3 slope, out float3 largeSlope, out float largeRidge)
{
    largeSlope = float3(0.0, 0.0, 0.0);
    largeRidge = 1.0;
    float first = 0.0, second = -1.0;
    const Layer L = Layers[3];
    const uint shift = OctaveShift(ScaleMountain);
    const uint last = min(L.last, octaves > shift ? octaves - shift : 0);
    const uint base = FirstOctaveIndex(3);
    float sum = 0.0;
    float3 gradient = float3(0.0, 0.0, 0.0);
    float scale = 1.0;
    for (uint k = L.first; k < last; ++k) {
        const uint o = base + k - L.first;
        const float4 fraction = tile.fractions[o];
        int3 cell;
        float3 f;
        Lattice(o, point, 0.0, cell, f);
        for (int i = -1; i <= 1; ++i) {
            for (int j = -1; j <= 1; ++j) {
                for (int l = -1; l <= 1; ++l) {
                    const int3 c = (cell + int3(i, j, l)) & 255;
                    const uint h = permutation[permutation[permutation[c.x] + uint(c.y)] + uint(c.z)];
                    if (float(permutation[h + 3]) >= tile.shape[3].x) { continue; }
                    const float3 e = f - float3(i, j, l) - PeakVector(h, 0) * 0.7 - 0.5;
                    const float radial = dot(e, direction);
                    const float slab = 1.0 - smoothstep(PeakSlabInner, PeakSlabOuter, abs(radial));
                    const float3 flat = e - direction * radial;
                    const float r2 = dot(flat, flat);
                    if (slab <= 0.0 || r2 >= 1.0) { continue; }
                    const float raw = PeakRandom(h, 4);
                    const float height = (PeakLowest + (1.0 - PeakLowest) * raw) * slab * scale;
                    const float radius = PeakRadius * (0.6 + 0.4 * raw) * (0.8 + 0.4 * PeakRandom(h, 5));
                    const float r = sqrt(r2);
                    float3 slopeOf = float3(0.0, 0.0, 0.0);
                    float t = 0.0;
                    if (r > 1e-9) {
                        const float3 u = flat / r;
                        const float3 a1 = PeakVector(h, 6);
                        const float3 a2 = PeakVector(h, 9);
                        const float along2 = dot(u, a2);
                        float stretch = 1.0 + 2.0 * PeakAsymmetry * dot(u, a1) + PeakElongation * (4.0 * along2 * along2 - 0.5)
                                      - 0.4 * PeakSpurs;
                        float3 stretchSlope = a1 * (2.0 * PeakAsymmetry) + a2 * (8.0 * PeakElongation * along2);
                        for (uint n = 0; n < PeakSpurCount; ++n) {
                            const float3 spur = PeakVector(h, 12 + 3 * n);
                            const float spurLength = length(spur);
                            const float cosine = spurLength > 0.0 ? dot(u, spur) / spurLength : 0.0;
                            if (cosine > 0.0) {
                                const float lobe = pow(cosine, PeakSpurSharpness - 1.0);
                                stretch += PeakSpurs * lobe * cosine;
                                stretchSlope += spur * (PeakSpurs * PeakSpurSharpness * lobe / spurLength);
                            }
                        }
                        const float gap = stretch - 1.0 / radius;
                        const float root = sqrt(gap * gap + PeakStretchSoftness * PeakStretchSoftness);
                        const float clamped = 0.5 * (stretch + 1.0 / radius - root);
                        t = r / (radius * clamped);
                        if (t >= 1.0) { continue; }
                        const float3 g = stretchSlope - u * dot(u, stretchSlope) - direction * dot(direction, stretchSlope);
                        slopeOf = u / (radius * clamped) - g * (0.5 * (1.0 - gap / root) * t / (clamped * r));
                    }
                    const float tip = sqrt(t * t + PeakTip * PeakTip);
                    const float norm = sqrt(1.0 + PeakTip * PeakTip) - PeakTip;
                    const float rounded = (tip - PeakTip) / norm;
                    slopeOf *= t / (tip * norm);
                    const float rest = 1.0 - rounded;
                    const float lower = pow(rest, PeakShape - 1.0);
                    const float shape = lower * rest * (1.0 + PeakTop * PeakShape * rounded);
                    const float shapeSlope = PeakShape * lower * (rest * PeakTop - (1.0 + PeakTop * PeakShape * rounded));
                    const float weight = exp(height * shape / PeakBlend);
                    sum += weight - 1.0;
                    if (k == L.first) {
                        const float lifted = height * shape;
                        second = max(second, min(first, lifted));
                        first = max(first, lifted);
                    }
                    gradient += slopeOf * (height * shapeSlope * weight * fraction.w);
                }
            }
        }
        if (k == L.first) {
            largeSlope = gradient / (1.0 + sum);
            largeRidge = smoothstep(0.0, PeakRidgeHeight, first - second);
        }
        scale *= PeakSecondary;
    }
    slope = gradient / (1.0 + sum);
    return PeakBlend * log(1.0 + sum);
}

// Terrain::Gullies : ravines sur la pente `slope` (m/m), fraction du relief.
float Gullies(float3 point, float3 direction, uint octaves, float3 slope, float amount)
{
    const Layer L = Layers[8];
    const uint shift = OctaveShift(ScaleMountain);
    const uint last = min(L.last, octaves > shift ? octaves - shift : 0);
    const uint base = FirstOctaveIndex(8);
    const float relief = tile.axisS.w;
    const float radius = tile.axisN.w;
    const float detail = tile.shape[5].x;
    float sum = 0.0;
    float amplitude = tile.shape[2].x * amount;
    const float start = saturate((length(slope) - GullyStartSlope) / (GullyFullSlope - GullyStartSlope));
    float mask = 1.0 - (1.0 - start) * (1.0 - start);
    float target = 0.0;
    for (uint k = L.first; k < last; ++k, amplitude *= GullyGain) {
        const float steep = length(slope);
        if (mask <= 0.0 || steep <= 0.0) {
            sum += amplitude * target;
            continue;
        }
        const uint o = base + k - L.first;
        const float4 fraction = tile.fractions[o];
        const float3 along = cross(direction, slope) / steep;
        int3 cell;
        float3 f;
        Lattice(o, point, 0.5, cell, f);
        float value = 0.0, change = 0.0, weights = 0.0;
        for (int i = -1; i <= 1; ++i) {
            for (int j = -1; j <= 1; ++j) {
                for (int l = -1; l <= 1; ++l) {
                    const int3 c = (cell + int3(i, j, l)) & 255;
                    const uint h = permutation[permutation[permutation[c.x] + uint(c.y)] + uint(c.z)];
                    const float3 jitter = float3(permutation[h], permutation[h + 1], permutation[h + 2]) / 255.0 - 0.5;
                    const float3 d = f - float3(i, j, l) - jitter * GullyJitter;
                    const float w = exp(-GullySharpness * dot(d, d));
                    const float phase = 2.0 * 3.14159265 * dot(d, along);
                    value += cos(phase) * w;
                    change -= sin(phase) * w;
                    weights += w;
                }
            }
        }
        value *= 2.0 / weights;
        change *= 2.0 / weights;
        const float wave = sqrt(value * value + change * change);
        if (wave > 1.0) {
            value /= wave;
            change /= wave;
        }
        const float steady = saturate((steep - GullyStartSlope) / (GullyFullSlope - GullyStartSlope));
        const float weight = mask * (1.0 - (1.0 - steady) * (1.0 - steady));
        const float faded = target + (GullyWeight * value - target) * weight;
        sum += amplitude * faded;
        slope += along * (GullyBranch * relief * amplitude * weight * GullyWeight * change * 2.0 * 3.14159265 * fraction.w / radius);
        target = faded;
        const float crease = 1.0 - (1.0 - abs(change)) * (1.0 - abs(change));
        mask = (1.0 - pow(1.0 - mask, detail)) * crease;
    }
    return sum;
}

// Terrain::Warp au point moins sa valeur au centre de la tuile (déjà comptée dans les points des couches déformées),
// en radians.
float3 WarpChange(float3 delta, uint layer, float amount)
{
    const Layer L = Layers[layer];
    const uint base = FirstOctaveIndex(layer);
    // Somme des amplitudes par multiplications (exacte avec un gain de 0,5), pas par pow.
    float total = 0.0;
    float amplitude = 1.0;
    for (uint k = L.first; k < L.last; ++k) {
        total += amplitude;
        amplitude *= L.gain;
    }
    // Plus fine de m_zoneScale sur une grande planète, elle pousse d'autant moins loin (Terrain::Warp) : l'échelle se lit
    // dans la fréquence de la première octave, BaseFrequency (1,5) x 2^first x m_zoneScale.
    const float scale = tile.fractions[base].w / (1.5 * float(1u << L.first));
    // Direction du point : celle du centre, plus δ.
    const Shifted3 direction = MakeShifted3(tile.center.xyz, delta);
    float3 change = float3(0.0);
    amplitude = amount / (total * scale);
    for (uint k = L.first; k < L.last; ++k) {
        const uint o = base + k - L.first;
        const float4 fraction = tile.fractions[o];
        const Shifted3 slope = NoiseGradientChange(tile.cells[o].xyz, fraction.xyz, delta * fraction.w);
        change += (slope - direction * Dot(slope, direction)).d * amplitude;
        amplitude *= L.gain;
    }
    return change;
}

// CraterProfile (Planet.cpp) : profil d'un cratère de rayon `radius` (m) à x rayons de son centre.
float CraterProfile(float x, float radius, float age)
{
    const float4 crater = tile.shape[4];
    const float complex = crater.w;
    const float size = radius > complex ? 2.0 * complex * sqrt(radius / complex) : 2.0 * radius;
    const float worn = crater.z * age;
    const float depth = crater.x * size * (1.0 - CraterWorn * worn);
    const float rim = crater.y * size * (1.0 - worn);
    if (x >= 1.0) {
        const float tail = 1.0 / (CraterReach * CraterReach * CraterReach);
        return rim * (1.0 / (x * x * x) - tail) / (1.0 - tail);
    }
    const float grown = saturate(radius / complex - 1.0);
    const float floorPart = CraterFloor * grown;
    const float s = max(x - floorPart, 0.0) / (1.0 - floorPart);
    const float peak = max(1.0 - x / CraterPeakRadius, 0.0);
    return rim - depth + depth * s * s + CraterPeak * grown * depth * peak * peak;
}

// Terrain::Craters : hauteur (m) des cratères au point delta.
float Craters(float3 delta, float3 direction, uint octaves)
{
    const uint shift = OctaveShift(ScaleCrater);
    const uint last = min(uint(tile.shape[3].w), octaves > shift ? octaves - shift : 0);
    const uint base = FirstOctaveIndex(9);
    const float radius = tile.axisN.w;
    float density = tile.shape[3].y;
    float sum = 0.0;
    for (uint k = 0; k < last; ++k) {
        const uint o = base + k;
        const float4 fraction = tile.fractions[o];
        const float cellSize = radius / fraction.w;
        for (uint copy = 0; copy < CraterCopies && density > float(copy); ++copy) {
            // Réseau décalé de la copie (CraterCopyCell, CraterCopyShift), puis les 2 x 2 x 2 mailles dont un point
            // peut tomber à moins d'une demi-maille de celui-ci.
            const float c = float(copy);
            const float3 q = fraction.xyz + delta * fraction.w + frac(CraterCopyShift * c);
            const float3 floored = floor(q - 0.5);
            const int3 cell = tile.cells[o].xyz + int3(floored) + int3(CraterCopyCell) * int(copy);
            const float3 f = q - floored;
            const float threshold = min(density - c, 1.0) * 256.0;
            for (int i = 0; i <= 1; ++i) {
                for (int j = 0; j <= 1; ++j) {
                    for (int l = 0; l <= 1; ++l) {
                        const int3 n = (cell + int3(i, j, l)) & 255;
                        const uint h = permutation[permutation[permutation[n.x] + uint(n.y)] + uint(n.z)];
                        if (float(permutation[h + 3]) >= threshold) { continue; }
                        const float3 e = float3(i, j, l) + float3(PeakRandom(h, 0), PeakRandom(h, 1), PeakRandom(h, 2)) - f;
                        const float radial = dot(e, direction);
                        const float slab = 1.0 - smoothstep(CraterSlabInner, CraterSlabOuter, abs(radial));
                        const float3 flat = e - direction * radial;
                        const float size = CraterRadius * (0.5 + 0.5 * PeakRandom(h, 4));
                        const float r2 = dot(flat, flat);
                        if (slab <= 0.0 || r2 >= size * size * (CraterReach * CraterReach)) { continue; }
                        sum += slab * CraterProfile(sqrt(r2) / size, size * cellSize, PeakRandom(h, 5));
                    }
                }
            }
        }
        density = min(density * tile.shape[3].z, float(CraterCopies));
    }
    return sum;
}

// Terrain::GetHeight ; zones : Terrain::Zones (collines, montagnes et piémonts).
float Height(float3 delta, uint octaves, out float2 zones)
{
    zones = float2(0.0);
    const float relief = tile.axisS.w;
    const float craters = tile.shape[3].w > 0.0 ? Craters(delta, tile.center.xyz + delta, octaves) : 0.0;
    if (relief <= 0.0) { return craters; }
    const float toSlope = relief / tile.axisN.w;
    const float3 direction = tile.center.xyz + delta;
    // Points déformés, relatifs à ceux du centre de la tuile (Terrain::GetWarpedPoints).
    const float3 large = delta + WarpChange(delta, 6, tile.shape[2].z);
    const float3 small = large + WarpChange(delta, 7, tile.shape[2].w);
    const float continents = Fbm(large, direction, 0, octaves, 0.0);
    const float land = smoothstep(-0.26, 0.06, continents);
    const float4 zone = tile.shape[0];
    const float hillZone = smoothstep(zone.z, zone.w, Fbm(large, direction, 2, octaves, 0.0));
    const float chains = 1.0 - abs(Fbm(large, direction, 1, octaves, 0.0));
    const float mountainZone = smoothstep(zone.x, zone.y, chains) * smoothstep(0.0, 0.2, continents);
    zones = float2(hillZone, smoothstep(zone.x - Foothills, zone.y, chains) * smoothstep(0.0, 0.2, continents));
    float peaks = 0.0;
    float ridge = 1.0;
    float3 slope = float3(0.0);
    if (mountainZone > 0.0) {
        float3 peakSlope, largeSlope;
        peaks = Peaks(small, direction, octaves, peakSlope, largeSlope, ridge);
        slope += largeSlope * (toSlope * MountainWeight * mountainZone * PeakHeight);
    }
    const float4 detailShape = tile.shape[1];
    float hills = 0.0;
    if (hillZone > 0.0) {
        float3 hillSlope;
        hills = Fbm(small, direction, 4, octaves, toSlope * detailShape.w * hillZone, hillSlope);
        slope += hillSlope * (toSlope * detailShape.w * hillZone);
    }
    const float gullyAmount = max(mountainZone, HillGullies * hillZone) * ridge;
    const float gullies = gullyAmount > 0.0 ? Gullies(large, direction, octaves, slope, gullyAmount) : 0.0;
    const float roughness = detailShape.x + detailShape.y * hillZone + detailShape.z * mountainZone;
    const float detail = Fbm(delta, direction, 5, octaves, toSlope * roughness);
    const float height = -0.4 + 0.45 * land + 0.15 * continents + MountainWeight * mountainZone * (ChainBase + PeakHeight * peaks)
                       + gullies + detailShape.w * hillZone * hills + roughness * detail;
    return relief * clamp(height, -1.0, 1.0) + craters;
}

float Height(float3 delta, uint octaves)
{
    float2 zones;
    return Height(delta, octaves, zones);
}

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

// Creusement de l'érosion au point des colonnes (ci, cj), comme Delta ; à ajouter à Height.
float Carve(uint ci, uint cj)
{
    return (tile.wetness.w & 1u) != 0 ? tile.carve[cj * Columns + ci] : 0.0;
}

// Rivière au point des colonnes (ci, cj) : x : part du lit ; y : des berges ; z : du fond (ApplyRiver).
float3 RiverAt(uint ci, uint cj)
{
    if ((tile.wetness.w & 2u) == 0) {
        return float3(0.0);
    }
    const uint bits = tile.river[cj * Columns + ci];
    return float3(float((bits >> 8) & 255u), float(bits & 255u), float((bits >> 16) & 255u)) * (1.0 / 255.0);
}

// ApplyLake (ErosionMap.hpp) : sous l'eau, le fond lisse de la carte ; sur la rive, les creux remontés juste au-dessus
// de l'eau.
static const float LakeShoreRise = 0.5; // Planetology::LakeShoreRise
float LakeStep(float x)
{
    x = saturate(x);
    return x * x * (3.0 - 2.0 * x);
}

float ApplyLake(float h, float level, float ground, float weight)
{
    if (weight <= 0.0) {
        return h;
    }
    const float depth = level - ground;
    const float share = LakeStep(weight * 2.0);
    if (depth <= 0.0) {
        return h + max(min(ground, level + LakeShoreRise) - h, 0.0) * share;
    }
    const float change = ground - h;
    return h + (min(change, 0.0) * LakeStep(depth) + max(change, 0.0) * (1.0 - LakeStep(depth * 0.5))) * share;
}

// Le sol h au point des colonnes (ci, cj), près d'un lac.
float WithLake(float h, uint ci, uint cj)
{
    if ((tile.wetness.w & 8u) == 0) {
        return h;
    }
    const uint p = cj * Columns + ci;
    return ApplyLake(h, tile.lakeLevel[p], tile.lakeGround[p], tile.lakeWeight[p]);
}

// Le même entre les points (u, v comme CarveAt) : surface la plus haute des quatre (constante par maille de la carte),
// sol et part du lac en bilinéaire.
float WithLakeAt(float h, float u, float v)
{
    if ((tile.wetness.w & 8u) == 0) {
        return h;
    }
    const float x = clamp(u + 2.0, 0.0, float(Columns - 1));
    const float y = clamp(v + 2.0, 0.0, float(Columns - 1));
    const uint ci = min(uint(x), Columns - 2);
    const uint cj = min(uint(y), Columns - 2);
    const float fu = x - float(ci);
    const float fv = y - float(cj);
    const uint p = cj * Columns + ci;
    const float level = max(max(tile.lakeLevel[p], tile.lakeLevel[p + 1]), max(tile.lakeLevel[p + Columns], tile.lakeLevel[p + Columns + 1]));
    const float ground = lerp(lerp(tile.lakeGround[p], tile.lakeGround[p + 1], fu), lerp(tile.lakeGround[p + Columns], tile.lakeGround[p + Columns + 1], fu), fv);
    const float weight = lerp(lerp(tile.lakeWeight[p], tile.lakeWeight[p + 1], fu), lerp(tile.lakeWeight[p + Columns], tile.lakeWeight[p + Columns + 1], fu), fv);
    return ApplyLake(h, level, ground, weight);
}

// Octaves du relief de la carte d'érosion (Terrain::GetMapOctaves) : celles de la plaine des cours d'eau.
uint MapOctaves(uint octaves)
{
    return min(octaves, (tile.wetness.w >> 8) & 255u);
}

// Plaine d'un cours d'eau (RiverPoint::smooth) au point des colonnes (ci, cj) : le relief fine (h le contient, avec le
// creusement) y perd ses octaves plus fines que la carte, comme Terrain::GetShapedHeight.
float WithPlain(float h, float fine, float3 delta, uint octaves, uint ci, uint cj)
{
    if ((tile.wetness.w & 2u) == 0) {
        return h;
    }
    const uint p = cj * Columns + ci;
    const float plain = float(tile.river[p] >> 24) * (1.0 / 255.0);
    if (plain <= 0.0) {
        return h;
    }
    h += (Height(delta, MapOctaves(octaves)) - fine) * plain;
    return LiftPlain(h, tile.riverLevel[p], plain);
}

// La plaine remontée au niveau du cours d'eau, plus RiverBankRise, là où elle passe dessous (Planetology::LiftPlain).
static const float RiverBankRise = 0.5; // Planetology::RiverBankRise
static const float RiverMaxCut = 400.0; // Planetology::RiverMaxCut
static const float RiverMaxLift = 100.0; // Planetology::RiverMaxLift
float LiftPlain(float h, float level, float plain)
{
    return h + max(level + RiverBankRise - h, 0.0) * plain;
}

// Le même entre les points (u, v comme CarveAt), la plaine en bilinéaire (son niveau pondéré par elle) : le sol des
// arbres.
float TreeGround(float3 delta, uint octaves, float u, float v, out float2 zones)
{
    const float fine = Height(delta, octaves, zones);
    float h = fine + CarveAt(u, v);
    float top = 1.0e7; // plafond des flancs de la vallée, après le lac comme ApplyRiver
    float bound = -1.0e7; // plancher des berges (Planetology::NoRiverBound)
    if ((tile.wetness.w & 2u) != 0) {
        const float x = clamp(u + 2.0, 0.0, float(Columns - 1));
        const float y = clamp(v + 2.0, 0.0, float(Columns - 1));
        const uint ci = min(uint(x), Columns - 2);
        const uint cj = min(uint(y), Columns - 2);
        const uint p = cj * Columns + ci;
        const float a = float(tile.river[p] >> 24);
        const float b = float(tile.river[p + 1] >> 24);
        const float c = float(tile.river[p + Columns] >> 24);
        const float d = float(tile.river[p + Columns + 1] >> 24);
        const float fu = x - float(ci);
        const float fv = y - float(cj);
        const float4 w = float4((1.0 - fu) * (1.0 - fv) * a, fu * (1.0 - fv) * b, (1.0 - fu) * fv * c, fu * fv * d);
        const float sum = w.x + w.y + w.z + w.w;
        if (sum > 0.0) {
            // Le niveau n'est donné que là où la plaine l'est : pondéré par elle.
            const float level = dot(w, float4(tile.riverLevel[p], tile.riverLevel[p + 1], tile.riverLevel[p + Columns],
                                              tile.riverLevel[p + Columns + 1])) / sum;
            h += (Height(delta, MapOctaves(octaves)) - fine) * (sum * (1.0 / 255.0));
            h = LiftPlain(h, level, sum * (1.0 / 255.0));
        }
        // Flancs de la vallée (RiverValleyGrade, RiverMaxCut au plus) : plafond en bilinéaire, comme le sol des
        // sommets autour.
        top = lerp(lerp(tile.riverCeiling[p], tile.riverCeiling[p + 1], fu),
                   lerp(tile.riverCeiling[p + Columns], tile.riverCeiling[p + Columns + 1], fu), fv);
        bound = lerp(lerp(tile.riverBound[p], tile.riverBound[p + 1], fu),
                     lerp(tile.riverBound[p + Columns], tile.riverBound[p + Columns + 1], fu), fv);
    }
    const float base = WithLakeAt(fine + CarveAt(u, v), u, v);
    return clamp(min(max(WithLakeAt(h, u, v), bound), top), base - RiverMaxCut, base + RiverMaxLift);
}

float TreeGround(float3 delta, uint octaves, float u, float v)
{
    float2 zones;
    return TreeGround(delta, octaves, u, v, zones);
}

// Le sol h au point des colonnes (ci, cj), avec le lit d'une rivière : il ne fait que creuser vers son fond, comme
// ApplyRiver (ErosionMap.hpp).
float WithRiver(float h, uint ci, uint cj)
{
    if ((tile.wetness.w & 2u) == 0) {
        return h;
    }
    const float flat = float((tile.river[cj * Columns + ci] >> 16) & 255u) * (1.0 / 255.0);
    const uint p = cj * Columns + ci;
    const float cut = min(h, tile.riverCeiling[p]);
    return cut + min(tile.riverFloor[p] - cut, 0.0) * flat;
}

// Le sol au point des colonnes (ci, cj) : creusé par la carte, puis plaine, lac et lit (Terrain::GetShapedHeight),
// ce que le cours d'eau change borné par BoundRiver.
float ShapedAt(float fine, float carve, float3 delta, uint octaves, uint ci, uint cj)
{
    const float base = WithLake(fine + carve, ci, cj);
    if ((tile.wetness.w & 2u) == 0) {
        return base;
    }
    // Plancher des berges après le lac (déjà sans effet dans son eau), avant le lit : Terrain::GetShapedHeight.
    const float banked = max(WithLake(WithPlain(fine + carve, fine, delta, octaves, ci, cj), ci, cj), tile.riverBound[cj * Columns + ci]);
    const float shaped = WithRiver(banked, ci, cj);
    return clamp(shaped, base - RiverMaxCut, base + RiverMaxLift);
}

// La même entre les points (u, v comme CarveAt) : lit et berges en bilinéaire ; z : 1 si le fond du lit touche l'un
// des quatre points autour (pas d'arbre : le lit entre les points n'est pas interpolé pour eux).
float3 RiverAtSite(float u, float v)
{
    if ((tile.wetness.w & 2u) == 0) {
        return float3(0.0);
    }
    const float x = clamp(u + 2.0, 0.0, float(Columns - 1));
    const float y = clamp(v + 2.0, 0.0, float(Columns - 1));
    const uint ci = min(uint(x), Columns - 2);
    const uint cj = min(uint(y), Columns - 2);
    const float fu = x - float(ci);
    const float fv = y - float(cj);
    const float3 a = RiverAt(ci, cj);
    const float3 b = RiverAt(ci + 1, cj);
    const float3 c = RiverAt(ci, cj + 1);
    const float3 d = RiverAt(ci + 1, cj + 1);
    const float2 mixed = lerp(lerp(a.xy, b.xy, fu), lerp(c.xy, d.xy, fu), fv);
    return float3(mixed, max(max(a.z, b.z), max(c.z, d.z)) > 0.0 ? 1.0 : 0.0);
}

// Le même entre les points (u, v : position dans la grille, comme TreeDelta) : bilinéaire entre les sommets, à moins
// d'un centimètre du creusement exact sur les tuiles fines où poussent les arbres (la carte a des mailles de ~1 km).
float CarveAt(float u, float v)
{
    if ((tile.wetness.w & 1u) == 0) {
        return 0.0;
    }
    const float x = clamp(u + 2.0, 0.0, float(Columns - 1));
    const float y = clamp(v + 2.0, 0.0, float(Columns - 1));
    const uint ci = min(uint(x), Columns - 2);
    const uint cj = min(uint(y), Columns - 2);
    const float fu = x - float(ci);
    const float fv = y - float(cj);
    const float bottom = lerp(tile.carve[cj * Columns + ci], tile.carve[cj * Columns + ci + 1], fu);
    const float top = lerp(tile.carve[(cj + 1) * Columns + ci], tile.carve[(cj + 1) * Columns + ci + 1], fu);
    return lerp(bottom, top, fv);
}

// Position relative au centre de la tuile : d.(R + h) - d_c.R = d_c.h + δ.(R + h).
float3 Local(float3 delta, float height)
{
    return tile.center.xyz * height + delta * (tile.axisN.w + height);
}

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

// --- Humidité du relief (Planetology/ReliefWetness.hpp, à garder pareil) ---

static const float WetnessReach = 300.0; // m

uint WetnessSide() { return tile.wetness.y; }
uint WetnessSamples() { return (WetnessSide() + 1) * (WetnessSide() + 1) * 5; }

// Hauteur w de la grille : point w / 5, puis lui-même (0) ou un voisin à WetnessReach (1 à 4) le long de l'axe s de
// la face et de sa perpendiculaire, dans le plan tangent. Le voisin d' = (d + t.ε) / √(1 + ε²) s'écrit en écart au
// centre de la tuile sans perdre ses chiffres : (δ + t.ε) / s - c.ε² / (s.(1 + s)).
float WetnessHeight(uint w)
{
    const uint side = WetnessSide();
    const uint point = w / 5;
    const uint k = w % 5;
    const uint step = TileQuads / side;
    const float3 delta = Delta((point % (side + 1)) * step + 2, (point / (side + 1)) * step + 2);
    if (k == 0) {
        return Height(delta, tile.wetness.x);
    }
    const float3 d = tile.center.xyz + delta;
    const float3 t1 = normalize(tile.axisS.xyz - d * dot(d, tile.axisS.xyz));
    const float3 t = (k <= 2 ? t1 : cross(d, t1)) * ((k % 2 == 1 ? 1.0 : -1.0) * (WetnessReach / tile.axisN.w));
    const float epsilon2 = dot(t, t);
    const float s = sqrt(1.0 + epsilon2);
    return Height((delta + t) / s - tile.center.xyz * (epsilon2 / (s * (1.0 + s))), tile.wetness.x);
}

// La grille, une fois wetHeights rempli : creux (moyenne des voisins plus haute) vers 1, crête vers -1.
void BuildWetnessGrid(uint thread)
{
    const uint points = (WetnessSide() + 1) * (WetnessSide() + 1);
    if (WetnessSide() > 0 && thread < points) {
        const uint at = thread * 5;
        const float hollow = 0.25 * (wetHeights[at + 1] + wetHeights[at + 2] + wetHeights[at + 3] + wetHeights[at + 4]) - wetHeights[at];
        const float depth = max(0.01 * tile.axisS.w, 2.0);
        wetGrid[thread] = hollow / (abs(hollow) + depth);
    }
}

// Humidité du relief au point (u, v) de la grille de la tuile (0 à TileQuads), fondu compris.
float SampleWetness(float u, float v)
{
    const uint side = WetnessSide();
    if (side == 0) {
        return 0.0;
    }
    const float x = clamp(u, 0.0, float(TileQuads)) * float(side) / float(TileQuads);
    const float y = clamp(v, 0.0, float(TileQuads)) * float(side) / float(TileQuads);
    const uint a = min(uint(x), side - 1);
    const uint b = min(uint(y), side - 1);
    const float fx = x - float(a);
    const float fy = y - float(b);
    const uint row = side + 1;
    const float low = lerp(wetGrid[b * row + a], wetGrid[b * row + a + 1], fx);
    const float high = lerp(wetGrid[(b + 1) * row + a], wetGrid[(b + 1) * row + a + 1], fx);
    return lerp(low, high, fy) * asfloat(tile.wetness.z);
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
    const float3 target = (CoarseLocal(c0.x, c0.y) + CoarseLocal(c1.x, c1.y)) * 0.5;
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
// lake : MorphVertex::lake (LakeAt), lu par vertexOcean.
void Write(uint index, float3 position, float3 normal, float3 morphOffset, float3 morphNormal, float2 zones, float wet, float3 river,
           float lake)
{
    index += constants.firstVertex;
    const uint v = index * 8;
    vertices[v + 0] = position.x;
    vertices[v + 1] = position.y;
    vertices[v + 2] = position.z;
    vertices[v + 3] = normal.x;
    vertices[v + 4] = normal.y;
    vertices[v + 5] = normal.z;
    vertices[v + 6] = PackZones(zones);
    vertices[v + 7] = PackGround(wet, river.x, river.y);
    const uint m = index * 7;
    morph[m + 0] = morphOffset.x;
    morph[m + 1] = morphOffset.y;
    morph[m + 2] = morphOffset.z;
    morph[m + 3] = morphNormal.x;
    morph[m + 4] = morphNormal.y;
    morph[m + 5] = morphNormal.z;
    morph[m + 6] = lake;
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

    float lowest = 1.0e30;
    float highest = 0.0;
    float radius = 0.0;
    float lake = 0.0;
    for (uint v = thread; v < TileSide * TileSide; v += GroupSize) {
        const TileVertex vertex = BuildVertex(v % TileSide, v / TileSide);
        const float lakeDepth = LakeAt(v % TileSide, v / TileSide);
        Write(v, vertex.position, vertex.normal, vertex.morphOffset, vertex.morphNormal, WideZones(v % TileSide, v / TileSide),
              SampleWetness(float(v % TileSide), float(v / TileSide)), RiverAt(v % TileSide + 2, v / TileSide + 2), lakeDepth);
        lake = max(lake, lakeDepth);
        const float3 target = vertex.position + vertex.morphOffset;
        AddToMeshlets(v % TileSide, v / TileSide, vertex.position);
        AddToMeshlets(v % TileSide, v / TileSide, target);
        const float fromCenter = FromPlanetCenter(vertex.position);
        const float targetFromCenter = FromPlanetCenter(target);
        lowest = min(lowest, min(fromCenter, targetFromCenter));
        highest = max(highest, max(fromCenter, targetFromCenter));
        radius = max(radius, max(length(vertex.position), length(target)));
    }
    // Jupes : le bord parcouru dans le sens trigonométrique (bas, droite, haut, gauche), descendu vers le centre de
    // la planète ; mêmes normale et glissement que leur bord.
    for (uint k = thread; k < 4 * TileSide; k += GroupSize) {
        const uint edge = k / TileSide;
        const uint m = k % TileSide;
        const uint2 at = edge == 0 ? uint2(m, 0) : edge == 1 ? uint2(TileQuads, m)
                       : edge == 2 ? uint2(TileQuads - m, TileQuads) : uint2(0, TileQuads - m);
        const TileVertex vertex = BuildVertex(at.x, at.y);
        const float3 direction = tile.center.xyz + Delta(at.x + 2, at.y + 2);
        const float3 position = vertex.position - direction * tile.axisT.w;
        // L'eau d'un lac y reste à la surface de celle du bord.
        Write(TileSide * TileSide + k, position, vertex.normal, vertex.morphOffset, vertex.morphNormal, WideZones(at.x, at.y),
              SampleWetness(float(at.x), float(at.y)), RiverAt(at.x + 2, at.y + 2), SkirtLake(LakeAt(at.x, at.y)));
        radius = max(radius, length(position + vertex.morphOffset));
        AddToMeshlets(at.x, at.y, position);
        AddToMeshlets(at.x, at.y, position + vertex.morphOffset);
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
        stats[constants.job] = float4(lowestShared[0], radiusShared[0], highestShared[0], lakeShared[0]);
    }
    // Les boîtes sont complètes : la réduction ci-dessus a passé des barrières depuis le dernier AddToMeshlets.
    if (thread < MeshletCount) {
        const uint at = thread * 6;
        const uint slot = (constants.firstVertex / VertexCount * MeshletCount + thread) * 2;
        meshlets[slot] = float4(FromOrdered(meshletBounds[at]), FromOrdered(meshletBounds[at + 1]),
                                FromOrdered(meshletBounds[at + 2]), 0.0);
        meshlets[slot + 1] = float4(FromOrdered(meshletBounds[at + 3]), FromOrdered(meshletBounds[at + 4]),
                                    FromOrdered(meshletBounds[at + 5]), 0.0);
    }
}

// --- Arbres (VegetationRenderer) ---

// Places possibles d'arbres par côté d'une plaine (une tuile de PlanetRenderer, de niveau VegetationRenderer::CellLevel) :
// deux par maille de la grille, chacune décalée au hasard dans sa case.
static const uint TreeGrid = 64;

// Doit correspondre à VegetationRenderer::TreeJob : une plaine à semer.
struct TreeJob
{
    uint4 cell;      // face, niveau, x, y de la tuile (le hasard en dépend : mêmes arbres à chaque fois)
    uint4 options;   // x : case de la plaine (premier arbre : x * TreeGrid²) ; y : graine
    float4 shape;    // x : rayon ; y : relief ; z : altitude de la neige ; w : haut de la plage (m)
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
    float2 zones;
    const float height = TreeGround(site.delta, tile.options.x, site.u, site.v, zones);
    // Ni plage (ni fond de la mer), ni neige (en dessous, la limite des arbres), ni sous l'eau d'un lac.
    if (height < job.shape.w + 2.0 || height > job.shape.z - 0.1 * relief || height < WaterAtSite(site.u, site.v)) {
        return MaxBiomes;
    }
    site.position = Local(site.delta, height);
    site.local = tile.center.xyz * tile.axisN.w + site.position;
    const float altitude = height / relief;
    const float2 climate = ClimateAt(radius, relief, job.climate.xyz, job.climate.w, site.local) + float2(0.0, ReliefHumidity * site.wet);
    const float3 zoneShares = ZoneShares(zones);
    const float3 lithology = Lithology(site.flat, zones.y);
    const float4 geology = float4(lithology, SoilDepth(site.wet, lithology));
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
    if (min(abs(cosine), 1.0) <= traits.z) {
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
