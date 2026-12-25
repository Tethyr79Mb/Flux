// Relief des planètes sur le GPU, inclus par PlanetTile.slang (qui déclare tile, la grille et la mémoire partagée) :
// bruit, continents, montagnes, ravines, cratères (Height), creusement de l'érosion, rivières et lacs, sol des arbres
// (TreeGround), humidité du relief. Doit rester le même que Terrain::GetHeight (Sim/src/Planetology/Planet.cpp) :
// PlanetGpuTests les compare.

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
static const float GullyCreaseSoftness = 0.2; // voir Planet.cpp : masque arrondi, pas plié en V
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
static const uint ScaleUndulation = 4;
static const float UndulationLand = 0.5;
static const uint ScaleLandscape = 5;
static const uint ScaleMesa = 6;
static const uint ScaleVale = 7;
// Paysages par région : voir Planet.cpp.
static const float MesaRegionStart = 0.03;
static const float MesaRegionEnd = 0.16;
static const float ValeRegionStart = 0.02;
static const float ValeRegionEnd = 0.16;
static const float MesaRare = 0.3;
static const float MesaCommon = 0.02;
static const float MesaTalus = 0.3;
static const float MesaTalusWidth = 0.07;
static const float MesaCliff = 0.035;
static const float MesaStep = 0.16;
static const float MesaUpper = 0.35;
static const float ValeSoftness = 0.06;
static const float ValeMiddle = 0.35;
static const float SmoothPlains = 0.35;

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
static const Layer Layers[14] = {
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
    { 0, 3, 0.5, ScaleUndulation, 0.0, 0 }, // ondulations des plaines
    { 0, 3, 0.5, ScaleLandscape, 0.0, 0 }, // paysages : régions
    { 0, 5, 0.5, ScaleMesa, 0.0, 0 },      // plateaux
    { 0, 4, 0.45, ScaleVale, 0.0, 0 },     // vallons
};

// Octaves qu'une couche perd plus tôt (Terrain::GetScaleShift, GetZoneShift, GetContinentShift et GetCraterShift, 8 bits
// chacun dans options.w).
uint OctaveShift(uint scale)
{
    if (scale == ScaleUndulation) { return uint(tile.shape[5].z); } // Terrain::GetUndulationShift
    if (scale >= ScaleLandscape) { return uint(tile.shape[7][scale - ScaleLandscape]); } // GetLandscapeShift, GetMesaShift, GetValeShift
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
float Fbm(float3 point, float3 direction, uint layer, uint octaves, float slopeScale)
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
    return sum;
}

float PeakRandom(uint h, uint index) { return float(permutation[h + index]) / 255.0; }
float3 PeakVector(uint h, uint index)
{
    return float3(PeakRandom(h, index), PeakRandom(h, index + 1), PeakRandom(h, index + 2)) - 0.5;
}

// Terrain::Peaks : hauteur des sommets (0 à 1) et sa pente `slope` (par radian, tangente).
float Peaks(float3 point, float3 direction, uint octaves, out float3 slope, out float3 largeSlope)
{
    largeSlope = float3(0.0, 0.0, 0.0);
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
                    gradient += slopeOf * (height * shapeSlope * weight * fraction.w);
                }
            }
        }
        if (k == L.first) { largeSlope = gradient / (1.0 + sum); }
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
        const float soft = sqrt(change * change + GullyCreaseSoftness * GullyCreaseSoftness) - GullyCreaseSoftness;
        const float crease = 1.0 - (1.0 - soft) * (1.0 - soft);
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

// Terrain::GetHeight ; zones : Terrain::Zones (collines, montagnes et piémonts, plateaux).
float Height(float3 delta, uint octaves, out float3 zones)
{
    zones = float3(0.0);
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
    zones = float3(hillZone, smoothstep(zone.x - Foothills, zone.y, chains) * smoothstep(0.0, 0.2, continents), 0.0);
    float peaks = 0.0;
    float3 slope = float3(0.0);
    if (mountainZone > 0.0) {
        float3 peakSlope, largeSlope;
        peaks = Peaks(small, direction, octaves, peakSlope, largeSlope);
        slope += largeSlope * (toSlope * MountainWeight * mountainZone * PeakHeight);
    }
    const float4 detailShape = tile.shape[1];
    const float hills = hillZone > 0.0 ? Fbm(small, direction, 4, octaves, toSlope * detailShape.w * hillZone) : 0.0;
    const float gullies = mountainZone > 0.0 ? Gullies(large, direction, octaves, slope, mountainZone) : 0.0;
    const float roughness = detailShape.x + detailShape.y * hillZone + detailShape.z * mountainZone;
    const float detail = Fbm(delta, direction, 5, octaves, toSlope * roughness);
    // Paysages par région : plateaux et buttes, vallons, plaines lisses.
    const float landscape = tile.shape[6].x * land * (1.0 - mountainZone);
    float mesas = 0.0;
    float vales = 0.0;
    float calm = 1.0;
    if (landscape > 0.0) {
        const float region = Fbm(delta, direction, 11, octaves, 0.0);
        const float mesaRegion = smoothstep(MesaRegionStart, MesaRegionEnd, region) * land * (1.0 - mountainZone);
        const float valeRegion = smoothstep(ValeRegionStart, ValeRegionEnd, -region) * land * (1.0 - mountainZone);
        calm = 1.0 - (1.0 - SmoothPlains) * landscape * (1.0 - valeRegion);
        zones.z = mesaRegion * tile.shape[6].x;
        if (mesaRegion > 0.0) {
            const float threshold = MesaRare + (MesaCommon - MesaRare) * mesaRegion;
            const float above = Fbm(delta, direction, 12, octaves, 0.0) - threshold;
            const float lower = MesaTalus * smoothstep(-MesaTalusWidth, 0.0, above) + (1.0 - MesaTalus) * smoothstep(0.0, MesaCliff, above);
            const float upper = smoothstep(MesaStep, MesaStep + MesaCliff, above);
            mesas = smoothstep(0.0, 0.3, mesaRegion) * ((1.0 - MesaUpper) * lower + MesaUpper * upper);
        }
        if (valeRegion > 0.0) {
            const float n = Fbm(delta, direction, 13, octaves, 0.0);
            vales = valeRegion * (2.0 * (sqrt(n * n + ValeSoftness * ValeSoftness) - ValeSoftness) - ValeMiddle);
        }
    }
    const float undulation = tile.shape[5].y * (UndulationLand + (1.0 - UndulationLand) * land) * (1.0 - mountainZone) * calm;
    const float undulations = undulation > 0.0 ? Fbm(delta, direction, 10, octaves, 0.0) : 0.0;
    const float height = -0.4 + 0.45 * land + 0.15 * continents + MountainWeight * mountainZone * (ChainBase + PeakHeight * peaks)
                       + gullies + detailShape.w * hillZone * hills + roughness * detail + undulation * undulations
                       + tile.shape[6].y * mesas + tile.shape[6].z * vales;
    return relief * clamp(height, -1.0, 1.0) + craters;
}

float Height(float3 delta, uint octaves)
{
    float3 zones;
    return Height(delta, octaves, zones);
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

// La plaine remontée au niveau du cours d'eau, plus RiverBankRise, là où elle passe dessous (Planetology::LiftPlain).
static const float RiverBankRise = 0.5; // Planetology::RiverBankRise
static const float RiverMaxCut = 400.0; // Planetology::RiverMaxCut
static const float RiverMaxLift = 100.0; // Planetology::RiverMaxLift
float LiftPlain(float h, float level, float plain)
{
    return h + max(level + RiverBankRise - h, 0.0) * plain;
}

// Part du sol lissé par les dépôts entre les points (u, v comme CarveAt), en bilinéaire (GetTreeGround).
float DepositAt(float u, float v)
{
    if ((tile.wetness.w & 16u) == 0) {
        return 0.0;
    }
    const float x = clamp(u + 2.0, 0.0, float(Columns - 1));
    const float y = clamp(v + 2.0, 0.0, float(Columns - 1));
    const uint ci = min(uint(x), Columns - 2);
    const uint cj = min(uint(y), Columns - 2);
    const float fu = x - float(ci);
    const float fv = y - float(cj);
    const uint p = cj * Columns + ci;
    return lerp(lerp(tile.deposit[p], tile.deposit[p + 1], fu), lerp(tile.deposit[p + Columns], tile.deposit[p + Columns + 1], fu), fv);
}

// Le même entre les points (u, v comme CarveAt), la plaine en bilinéaire (son niveau pondéré par elle) : le sol des
// arbres.
float TreeGround(float3 delta, uint octaves, float u, float v, out float3 zones)
{
    const float fine = Height(delta, octaves, zones);
    // Dépôts en bilinéaire : le détail fin s'y efface vers le relief aux octaves de la carte (lu une fois au plus).
    const float deposit = DepositAt(u, v);
    float coarse = fine;
    bool hasCoarse = false;
    if (deposit > 0.0) {
        coarse = Height(delta, MapOctaves(octaves));
        hasCoarse = true;
    }
    const float settled = fine + (coarse - fine) * deposit;
    float h = settled + CarveAt(u, v);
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
            if (!hasCoarse) {
                coarse = Height(delta, MapOctaves(octaves));
            }
            h += (coarse - fine) * max(sum * (1.0 / 255.0) - deposit, 0.0);
            h = LiftPlain(h, level, sum * (1.0 / 255.0));
        }
        // Flancs de la vallée (RiverValleyGrade, RiverMaxCut au plus) : plafond en bilinéaire, comme le sol des
        // sommets autour.
        top = lerp(lerp(tile.riverCeiling[p], tile.riverCeiling[p + 1], fu),
                   lerp(tile.riverCeiling[p + Columns], tile.riverCeiling[p + Columns + 1], fu), fv);
        bound = lerp(lerp(tile.riverBound[p], tile.riverBound[p + 1], fu),
                     lerp(tile.riverBound[p + Columns], tile.riverBound[p + Columns + 1], fu), fv);
    }
    const float base = WithLakeAt(settled + CarveAt(u, v), u, v);
    return clamp(min(max(WithLakeAt(h, u, v), bound), top), base - RiverMaxCut, base + RiverMaxLift);
}

float TreeGround(float3 delta, uint octaves, float u, float v)
{
    float3 zones;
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
    // Dépôts et plaine des cours d'eau : le détail fin s'y efface vers le relief aux octaves de la carte, lu une fois.
    const uint p = cj * Columns + ci;
    const float deposit = (tile.wetness.w & 16u) != 0 ? tile.deposit[p] : 0.0;
    const float plain = (tile.wetness.w & 2u) != 0 ? float(tile.river[p] >> 24) * (1.0 / 255.0) : 0.0;
    const float coarse = max(deposit, plain) > 0.0 ? Height(delta, MapOctaves(octaves)) : fine;
    const float settled = fine + (coarse - fine) * deposit;
    const float base = WithLake(settled + carve, ci, cj);
    if ((tile.wetness.w & 2u) == 0) {
        return base;
    }
    // Plaine du cours d'eau (sur un dépôt, déjà en partie lissée), remontée à son niveau ; plancher des berges après
    // le lac (déjà sans effet dans son eau), avant le lit : Terrain::GetShapedHeight.
    const float plained = settled + carve + (coarse - fine) * max(plain - deposit, 0.0);
    const float lifted = plain > 0.0 ? LiftPlain(plained, tile.riverLevel[p], plain) : plained;
    const float banked = max(WithLake(lifted, ci, cj), tile.riverBound[p]);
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

