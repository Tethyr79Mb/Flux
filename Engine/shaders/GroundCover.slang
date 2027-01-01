// Matières du sol des planètes : leurs images (GroundTextures), lues à plusieurs échelles sans répétition, et leur part en
// chaque point (GroundCover). Morceau de Mesh.slang, inclus par lui seul ; l'herbe et la litière s'en servent aussi.

// Matières, dans l'ordre des couches (GroundLayer dans GroundTextures.hpp).
static const uint GroundRock = 0;
static const uint GroundGrass = 1;
static const uint GroundSoil = 2;
static const uint GroundSand = 3;
static const uint GroundSnow = 4;
static const uint GroundMoon = 5; // sol des planètes sans zones (lunes) : régolithe, ou la roche sans son image
static const uint GroundScree = 6; // éboulis : cailloux tombés des parois, ou la roche sans son image
static const uint GroundLitter = 7; // litière des forêts (feuilles, brindilles), ou la terre sans son image
static const uint GroundDry = 8;    // terre sèche craquelée, ou la terre sans son image
static const uint GroundCliff = 9;  // falaise de grès aux bancs horizontaux, ou la roche sans son image
static const uint GroundLayers = 10;
// Le sol lit chaque image à quatre tailles, PlanetData::ground.x puis x4, x16 et x64 (m), de près à loin : la
// répétition se voit moins et l'image garde à peu près la même taille à l'écran pendant une descente. GroundPeriod
// (1024 m) en est un multiple pair (voir GroundTriangleSide).
static const uint GroundScaleCount = 4;
static const float GroundPeriod = 1024.0; // même valeur que MeshRenderer::GroundPeriod (C++)
// Contre la répétition de l'image (un quadrillage visible à chaque image) : pavage en triangles
// presque équilatéraux (« hex tiling », Mikkelsen 2022), chaque sommet lit l'image décalée et tournée au hasard, et
// chaque point mêle les trois sommets de son triangle, poids durcis (le plus proche l'emporte vite). Pas de carrés :
// les zones forment des hexagones aux bords fondus. Triangles de côté GroundTriangleSide images, hauteur 1/2 : choisi
// pour que le pavage se répète exactement sur GroundPeriod, comme les coordonnées du sol (pas de couture entre tuiles).
static const float GroundTriangleSide = 4.0 / 7.0;
static const float GroundTriangleHeight = 0.5;
static const float GroundBlendSharpness = 4.0;
// Poids sous lequel un sommet du pavage, ou la deuxième matière, n'est pas lu (les autres sont remis à 1) : sous 5 %,
// on ne voit pas sa part, et chaque lecture évitée en épargne deux (couleur et normale).
static const float GroundMinimumWeight = 0.05;

struct GroundSample
{
    float3 color;
    float3 normal;    // repère de la planète, non normalisée
    float2 occlusionRoughness;
    float height;     // 0 à 1 (image -hauteur) ; 0,5 sans image : neutre dans GroundHeightBlend
};

// Hachage entier (lowbias32).
uint GroundHash(uint x)
{
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

float2 GroundRandom(uint x)
{
    const uint h = GroundHash(x);
    return float2(float(h & 0xffffU), float(h >> 16)) * (1.0 / 65536.0);
}

// Une version de l'image (décalage et rotation tirés de `variant`, rotation dans [-maxAngle, maxAngle]) ; normale
// ramenée dans le repère du plan de projection (rotation inverse).
void SampleGroundVariant(out float3 color, out float3 tangentNormal, out float2 occlusionRoughness, out float height,
                         uint layer, float2 uv, float2 gx, float2 gy, uint variant, float maxAngle)
{
    const float2 random = GroundRandom(variant * 0x68e31da4U + 17u);
    const float angle = (random.x * 2.0 - 1.0) * maxAngle;
    const float c = cos(angle);
    const float s = sin(angle);
    const float2x2 rotation = float2x2(c, -s, s, c);
    float2 shift = GroundRandom(variant * 0xb5297a4dU + 71u);
    if (layer == GroundCliff) {
        shift.y = 0.0; // les bancs se suivent d'une zone du pavage à l'autre
    }
    const float3 at = float3(mul(rotation, uv) + shift, float(layer));
    const float2 rgx = mul(rotation, gx);
    const float2 rgy = mul(rotation, gy);
    const float4 colorRoughness = groundColorTexture.SampleGrad(at, rgx * MipScale(), rgy * MipScale());
    const float4 normalOcclusion = groundNormalTexture.SampleGrad(at, rgx * ReliefMipScale(), rgy * ReliefMipScale());
    color = colorRoughness.rgb;
    occlusionRoughness = float2(normalOcclusion.z, colorRoughness.a);
    height = normalOcclusion.w;
    const float2 xy = normalOcclusion.xy * 2.0 - 1.0;
    tangentNormal = float3(xy, sqrt(saturate(1.0 - dot(xy, xy))));
    tangentNormal.xy = mul(tangentNormal.xy, rotation); // transposée : rotation inverse
}

// Une matière dans un plan de projection, sans répétition visible : les sommets du triangle du point (voir
// GroundTriangleSide), une ou deux lectures selon les poids. Le plus faible des trois est retiré des autres : il ne
// compte jamais, et le passage d'un sommet à l'autre reste continu.
void SampleGroundNoRepeat(out float3 color, out float3 tangentNormal, out float2 occlusionRoughness, out float height,
                          uint layer, float2 uv, float2 gx, float2 gy, int period, float maxAngle)
{
    // Repère du pavage : a le long d'un côté, b le long de l'autre (60° environ). Décaler uv d'une période change a et
    // b d'entiers ; la clé (2a + b, b), ramenée dans sa période, donne le même tirage aux deux points.
    const float bf = uv.y / GroundTriangleHeight;
    const float af = uv.x / GroundTriangleSide - 0.5 * bf;
    const int2 base = int2(floor(float2(af, bf)));
    const float2 f = float2(af, bf) - float2(base);
    // Triangle du bas (f.x + f.y < 1) : sommets (0,0), (1,0), (0,1) ; du haut : (1,1), (0,1), (1,0).
    const bool upper = f.x + f.y > 1.0;
    const int2 v0 = base + (upper ? int2(1, 1) : int2(0, 0));
    const int2 v1 = base + (upper ? int2(0, 1) : int2(1, 0));
    const int2 v2 = base + (upper ? int2(1, 0) : int2(0, 1));
    float3 w = upper ? float3(f.x + f.y - 1.0, 1.0 - f.x, 1.0 - f.y) : float3(1.0 - f.x - f.y, f.x, f.y);
    w = pow(max(w, 0.0), GroundBlendSharpness);
    w = max(w - min(w.x, min(w.y, w.z)), 0.0) + 1.0e-6; // au centre exact, les trois
    w /= w.x + w.y + w.z;

    const int periodU = int(2.0 * float(period) / GroundTriangleSide + 0.5); // 2a + b sur une période en x
    const int periodB = int(float(period) / GroundTriangleHeight + 0.5);
    color = float3(0.0);
    tangentNormal = float3(0.0);
    occlusionRoughness = float2(0.0);
    height = 0.0;
    [unroll]
    for (int i = 0; i < 3; ++i) {
        if (w[i] > GroundMinimumWeight) {
            const int2 v = i == 0 ? v0 : i == 1 ? v1 : v2;
            const int u = ((2 * v.x + v.y) % periodU + periodU) % periodU;
            const int b = (v.y % periodB + periodB) % periodB;
            float3 c, n;
            float2 surface;
            float h;
            SampleGroundVariant(c, n, surface, h, layer, uv, gx, gy, uint(u) * 0x9e3779b1U ^ GroundHash(uint(b) + 101u),
                                maxAngle);
            color += c * w[i];
            tangentNormal += n * w[i];
            occlusionRoughness += surface * w[i];
            height += h * w[i];
        }
    }
    const float kept = (w.x > GroundMinimumWeight ? w.x : 0.0) + (w.y > GroundMinimumWeight ? w.y : 0.0)
                     + (w.z > GroundMinimumWeight ? w.z : 0.0);
    color /= kept;
    tangentNormal /= kept;
    occlusionRoughness /= kept;
    height /= kept;
}

// Où est la verticale, pour la falaise (GroundCliff) dont l'image a un haut : les axes de la planète n'en ont pas.
struct GroundUp
{
    float3 up;      // repère de la planète
    float altitude; // m, précise
    float bed;      // altitude dans les bancs (m), plissée comme les strates
};

// Une falaise : l'image plaquée debout, sa hauteur le long des bancs, sa largeur le long d'un axe de la planète (celui
// que la paroi suit, deux en fondu). L'axe est redressé de l'altitude (sinon les fissures pencheraient) ; il garde la
// période du sol (GroundPeriod), donc pas de couture entre deux tuiles.
GroundSample SampleCliff(float3 p, float3 dpdx, float3 dpdy, float3 n, GroundUp vertical, float scale)
{
    GroundSample result;
    result.color = float3(0.0);
    result.normal = float3(0.0);
    result.occlusionRoughness = float2(0.0);
    result.height = 0.0;
    const float inverse = 1.0 / scale;
    const int period = int(GroundPeriod / scale + 0.5);
    const float3 up = vertical.up;
    const float3 side = normalize(cross(up, n) + 1.0e-5);
    const float3 slope = cross(n, side); // vers le haut de la paroi
    float3 blend = pow(abs(side), float3(4.0));
    blend = max(blend - min(blend.x, min(blend.y, blend.z)), 0.0) + 1.0e-6;
    blend /= blend.x + blend.y + blend.z;
    blend = saturate((blend - 0.05) / 0.95);
    blend /= blend.x + blend.y + blend.z;
    const float2 climb = float2(dot(dpdx, up), dot(dpdy, up));
    [unroll]
    for (int axis = 0; axis < 3; ++axis) {
        if (blend[axis] > 0.0) {
            // Le haut de l'image (v = 0) vers le haut de la paroi : v descend.
            const float2 uv = float2(p[axis] - up[axis] * vertical.altitude, -vertical.bed) * inverse;
            const float2 gx = float2(dpdx[axis] - up[axis] * climb.x, -climb.x) * inverse;
            const float2 gy = float2(dpdy[axis] - up[axis] * climb.y, -climb.y) * inverse;
            float3 color;
            float3 t;
            float2 occlusionRoughness;
            float height;
            SampleGroundNoRepeat(color, t, occlusionRoughness, height, GroundCliff, uv, gx, gy, period, 0.0);
            result.color += color * blend[axis];
            result.occlusionRoughness += occlusionRoughness * blend[axis];
            result.height += height * blend[axis];
            result.normal += (n * t.z + side * (t.x * sign(side[axis])) + slope * t.y) * blend[axis];
        }
    }
    return result;
}

// Une matière plaquée selon les trois axes de la planète (triplanaire), chaque projection pesée par l'orientation de
// la surface ; les projections presque de profil ne sont pas lues. Normales mêlées façon « whiteout » (Ben Golus).
// Pentes données (SampleGrad) : lu dans une branche qui varie d'un pixel à l'autre, le mip reste juste.
GroundSample SampleGround(uint layer, float3 p, float3 dpdx, float3 dpdy, float3 n, float3 blend, GroundUp vertical, float scale)
{
    if (layer == GroundCliff) {
        return SampleCliff(p, dpdx, dpdy, n, vertical, scale);
    }
    GroundSample result;
    result.color = float3(0.0);
    result.normal = float3(0.0);
    result.occlusionRoughness = float2(0.0);
    result.height = 0.0;
    const float inverse = 1.0 / scale;
    const int period = int(GroundPeriod / scale + 0.5); // images par période
    const float maxAngle = frame[0].groundRotations[layer / 4][layer % 4];
    const float3 axisSign = sign(n);
    [unroll]
    for (int axis = 0; axis < 3; ++axis) {
        if (blend[axis] > 0.0) {
            // Plan de projection : (z, y) pour x, (x, z) pour y, (x, y) pour z.
            const float2 uv = (axis == 0 ? p.zy : axis == 1 ? p.xz : p.xy) * inverse;
            const float2 gx = (axis == 0 ? dpdx.zy : axis == 1 ? dpdx.xz : dpdx.xy) * inverse;
            const float2 gy = (axis == 0 ? dpdy.zy : axis == 1 ? dpdy.xz : dpdy.xy) * inverse;
            float3 color;
            float3 t;
            float2 occlusionRoughness;
            float height;
            SampleGroundNoRepeat(color, t, occlusionRoughness, height, layer, uv, gx, gy, period, maxAngle);
            result.color += color * blend[axis];
            result.occlusionRoughness += occlusionRoughness * blend[axis];
            result.height += height * blend[axis];
            t.z *= axisSign[axis];
            const float2 base = axis == 0 ? n.zy : axis == 1 ? n.xz : n.xy;
            const float3 w = float3(t.xy + base, abs(t.z) * n[axis]);
            result.normal += (axis == 0 ? w.zyx : axis == 1 ? w.xzy : w) * blend[axis];
        }
    }
    return result;
}

// Couleur moyenne d'une matière (plus petit mip), lue seulement là où elle sert (au loin, voir SampleGroundScales).
GroundSample GroundAverage(uint layer, float3 n)
{
    GroundSample average;
    const float3 center = float3(0.5, 0.5, float(layer));
    const float4 colorRoughness = groundColorTexture.SampleLevel(center, 16.0);
    average.color = colorRoughness.rgb;
    const float4 normalOcclusion = groundNormalTexture.SampleLevel(center, 16.0);
    average.occlusionRoughness = float2(normalOcclusion.z, colorRoughness.a);
    average.height = normalOcclusion.w;
    average.normal = n;
    return average;
}

GroundSample LerpGround(GroundSample a, GroundSample b, float t)
{
    a.color = lerp(a.color, b.color, t);
    a.normal = lerp(a.normal, b.normal, t);
    a.occlusionRoughness = lerp(a.occlusionRoughness, b.occlusionRoughness, t);
    a.height = lerp(a.height, b.height, t);
    return a;
}

// La matière à l'échelle de sa distance (GroundScaleCount tailles, x4 de l'une à l'autre) : la plus petite jusqu'à
// ground.y, chaque suivante à une distance 4 fois plus grande. Chaque échelle passe à la suivante en fondu sur la
// dernière part de sa plage (groundRotations[2].w, en distance logarithmique) : deux lectures là seulement, et jamais
// de saut (l'ancien passage de 4 à 32 m se voyait en anneau autour du vaisseau qui descend). Au-delà de ground.z,
// la couleur moyenne (plus petit mip) : de très haut, les cellules du pavage dessinaient un motif régulier de points
// sombres ; les taches (macro, GroundMacroTint) gardent le sol varié.
GroundSample SampleGroundScales(PlanetData planet, uint layer, float3 p, float3 dpdx, float3 dpdy, float3 n, float3 blend,
                                GroundUp vertical, float distance)
{
    const float averageEnd = planet.ground.z;
    const float faded = smoothstep(0.4 * averageEnd, averageEnd, distance);
    if (faded >= 1.0) {
        return GroundAverage(layer, n);
    }
    // Rang continu de l'échelle (log en base 4 de la distance), décalé pour que le fondu de la plus petite commence à
    // ground.y.
    const float band = frame[0].groundRotations[2].w;
    const float rank = clamp(0.5 * log2(max(distance, 1.0e-3) / planet.ground.y) + 1.0 - band, 0.0,
                             float(GroundScaleCount - 1));
    const float lower = floor(rank);
    const float next = lower < float(GroundScaleCount - 1) ? smoothstep(1.0 - band, 1.0, rank - lower) : 0.0;
    const float scale = planet.ground.x * exp2(2.0 * lower);
    GroundSample result = SampleGround(layer, p, dpdx, dpdy, n, blend, vertical, next < 1.0 ? scale : scale * 4.0);
    if (next > 0.0 && next < 1.0) {
        result = LerpGround(result, SampleGround(layer, p, dpdx, dpdy, n, blend, vertical, scale * 4.0), next);
    }
    if (faded > 0.0) {
        result = LerpGround(result, GroundAverage(layer, n), faded);
    }
    return result;
}

// Variations de teinte du sol (PlanetData::ground.w) à deux échelles, les taches de 400 m (cover.macro) et des
// régions de 3 km : plus chaud et sec d'un côté, plus frais et vert de l'autre, à clarté presque égale. Les mêmes à
// toute distance et sur les brins d'herbe (Grass.slang) : vu de haut, le sol reste varié sans dépendre des images, et
// rien ne change en descendant. Effacées au-delà de 40 à 80 km comme macro (le bruit scintillerait).
float3 GroundMacroTint(PlanetData planet, float3 local, float macro, float distance)
{
    if (planet.ground.w <= 0.0) {
        return float3(1.0);
    }
    const float region = (PlanetNoise(local * (1.0 / 2953.0) + 29.0) - 0.5) * saturate(2.0 - distance / 40000.0);
    const float warm = region * 0.8 + macro * 0.5; // de -0,5 à 0,5 environ
    return max(1.0 + float3(0.14, 0.03, -0.16) * (warm * planet.ground.w), 0.0);
}

// Teinte de la texture d'une matière (PlanetComponent::rockTint et suivantes, à la place des couleurs unies),
// ramenée à une luminance de 1 : elle change la couleur sans assombrir (un jaune clair dore un sable gris).
float3 GroundTint(PlanetData planet, uint layer)
{
    float3 tint;
    switch (layer) {
        case GroundRock:
        case GroundMoon:
        case GroundCliff:
        case GroundScree: tint = planet.rock.rgb; break;
        case GroundGrass: tint = planet.grass.rgb; break;
        case GroundSoil:
        case GroundLitter:
        case GroundDry: tint = planet.soil.rgb; break;
        case GroundSand: tint = planet.sand.rgb; break;
        default: tint = planet.snow.rgb; break;
    }
    return tint / max(dot(tint, float3(0.2126, 0.7152, 0.0722)), 0.01);
}

// Couleur que la roche-mère (Lithology, le reste basalte) donne à une matière, à multiplier par sa teinte : granit
// gris-rosé, calcaire clair, grès ocre, basalte sombre ; le sable en garde la couleur (blanc sur calcaire, roux sur
// grès, noir sur basalte), la terre (et la terre sèche) un peu ; l'herbe, la litière et la neige rien.
float3 LithologyTint(float3 lithology, uint layer)
{
    if (layer != GroundRock && layer != GroundMoon && layer != GroundScree && layer != GroundSand && layer != GroundSoil
        && layer != GroundDry) {
        return float3(1.0);
    }
    const float basalt = saturate(1.0 - lithology.x - lithology.y - lithology.z);
    const float3 tint = lithology.x * float3(1.06, 0.97, 0.93) + lithology.y * float3(1.3, 1.25, 1.12)
                      + lithology.z * float3(1.35, 0.92, 0.62) + basalt * float3(0.42, 0.42, 0.45);
    return layer == GroundSoil || layer == GroundDry ? lerp(float3(1.0), tint, 0.3) : tint;
}

// Sans zones (beach.z, une lune) : la roche-mère ne garde que sa clarté (mers sombres de basalte, hautes terres
// claires), sans l'ocre du grès ni le rose du granit. beach.w (PlanetComponent::lithologyTint) en règle la force.
float3 PlanetLithologyTint(PlanetData planet, float3 lithology, uint layer)
{
    const float3 full = LithologyTint(lithology, layer);
    const float3 tint = planet.beach.z > 0.0 ? float3(dot(full, float3(0.2126, 0.7152, 0.0722))) : full;
    return lerp(float3(1.0), tint, planet.beach.w);
}

// Recouvre les matières déjà posées par `layer` à hauteur de `amount` (comme une couche de peinture).
void CoverGround(inout float weights[GroundLayers], uint layer, float amount)
{
    [unroll]
    for (uint i = 0; i < GroundLayers; ++i) {
        weights[i] *= 1.0 - amount;
    }
    weights[layer] += amount;
}

static const float CliffStrata = 0.5;

// Ce qui couvre le sol en un point (local : repère de la planète ; flatness : cosinus de la pente ; climate : celui
// des grandes échelles, PlanetClimate, et z : la profondeur de la terre, SoilDepth ; riverBed : lit d'une rivière,
// UnpackGround) : la part de chaque matière avant leur mélange (CoverGround). Partagé par le sol
// (PlanetColor) et l'herbe (shaders/Grass.slang), qui pousse là où le sol montre de l'herbe.
struct GroundCover
{
    float macro;       // taches de 20 à 400 m (-0,5 à 0,5 environ)
    float slope;       // cosinus de la pente, déplacé par les taches et le bruit fin
    float rock;
    float beach;
    float temperature; // °C, déplacée par les taches
    float grassy;
    float desert;
    float patches;     // taches de terre dans l'herbe
    float foot;        // terre nue des talus, entre l'herbe et la roche
    float horizon;     // où dans le talus (0 : sous l'herbe, humus ; 1 : contre la roche, cailloux) : SoilHorizonTint
    float snow;
    float alpine;      // étage rocheux (PlanetData::rocks.x), 0 à 1
    float scree;       // éboulis : cailloux au pied des parois (déjà retirés de rock)
    float litter;      // litière sous les forêts, à la place de l'herbe
    float dry;         // terre sèche craquelée, sur le plat des régions sèches
    float3 meadow;     // teinte de l'herbe selon l'endroit (MeadowTint), à multiplier par la sienne
};

static const float3 LitterTint = float3(0.8, 0.72, 0.6); // image de litière assombrie, vers la feuille morte
static const float3 StrawTint = float3(2.5, 1.15, 1.5); // d'une herbe verte à la paille, à multiplier par l'herbe

// Teinte des prairies : grasse et sombre dans les creux humides, paille sur les hauteurs et les régions sèches, rousse
// (bruyère, fougères) par landes, en grandes plages fondues de 400 m à 3 km. Du sec à l'humide, elle suit l'humidité du
// sol (donc le relief). PlanetData::ground.w règle sa force, comme GroundMacroTint ; sur le sol et sur les brins.
float3 MeadowTint(PlanetData planet, float3 local, float humidity, float macro, float distance)
{
    if (planet.ground.w <= 0.0) {
        return float3(1.0);
    }
    const float region = (PlanetNoise(local * (1.0 / 2203.0) + 61.0) - 0.5) * saturate(2.0 - distance / 40000.0);
    const float heath = PlanetNoise(local * (1.0 / 907.0) + 83.0) * saturate(2.0 - distance / 20000.0);
    const float dryness = region * 1.6 + macro * 0.7 + (0.55 - humidity) * 1.5; // sous 0 : humide
    const float3 lush = float3(0.75, 0.86, 1.05);
    const float3 rust = float3(2.1, 0.8, 1.3);
    float3 tint = lerp(float3(1.0), lush, smoothstep(0.0, -0.4, dryness));
    tint = lerp(tint, StrawTint, smoothstep(0.0, 0.7, dryness) * 0.8);
    tint = lerp(tint, rust, smoothstep(0.55, 0.85, heath + macro * 0.3) * 0.6);
    return max(lerp(float3(1.0), tint, planet.ground.w), 0.0);
}

// forest : part de la forêt au point (PlanetForest), pour la litière.
GroundCover GetGroundCover(PlanetData planet, float3 local, float flatness, float altitude, float3 climate, float riverBed,
                           float forest, float distance)
{
    GroundCover cover;
    // Taches de 20 à 400 m (déplacent les limites des zones), grain de 30 cm à 3 m.
    // Chaque octave s'efface au loin, avant de scintiller (plus petite qu'un pixel).
    cover.macro = (PlanetNoise(local * (1.0 / 397.0)) - 0.5) * 0.5 * saturate(2.0 - distance / 40000.0)
                + (PlanetNoise(local * (1.0 / 97.0)) - 0.5) * 0.3 * saturate(2.0 - distance / 10000.0)
                + (PlanetNoise(local * (1.0 / 23.0)) - 0.5) * 0.2 * saturate(2.0 - distance / 2500.0);
    const float macro = cover.macro;

    // Roche dans les pentes, à partir de PlanetComponent::rockSlope (RockStart : plus tôt sous une terre mince) ; par
    // affleurements de 10 à 40 m là où il n'y a presque plus de terre.
    const float relief = max(planet.shape.y, 1.0);
    const float soil = saturate(climate.z);
    // Étage rocheux, au-dessus de rockLine (limite déplacée par les taches, fondue sur 8 % du relief) : plus d'herbe,
    // la roche dès 10° de pente, des éboulis (la terre caillouteuse des talus) sur le reste.
    cover.alpine = smoothstep(planet.rocks.x, planet.rocks.x + 0.08 * relief, altitude + macro * 0.1 * relief);
    const float rockStart = lerp(RockStart(soil, planet.rocks.y), 0.985, cover.alpine);
    const float outcrops = max(smoothstep(0.15, 0.03, climate.z), cover.alpine)
                         * smoothstep(0.55, 0.7, PlanetNoise(local * (1.0 / 37.0) + 11.0) + macro * 0.3) * saturate(2.0 - distance / 3000.0);
    // Limite déchiquetée de 1 à 12 m : la pente vient des normales des sommets, interpolées sur chaque triangle ; seules,
    // les limites suivaient le maillage en lignes droites, nettes de près. Le bruit fin déplace le seuil de plus que la
    // largeur du fondu (langues de roche dans la terre et de terre dans la roche) ; il s'efface avant de scintiller.
    const float middle = PlanetNoise(local * (1.0 / 11.0) + 41.0) - 0.5;
    const float small = PlanetNoise(local * (1.0 / 2.7) + 53.0) - 0.5;
    const float ragged = (middle * 0.12 + small * 0.06) * saturate(2.0 - distance / 400.0);
    // Le même bruit fin effrange les taches de matières, gardé plus loin : elles couvrent plus de pixels.
    const float fringe = middle * 0.45 * saturate(2.0 - distance / 1500.0) + small * 0.3 * saturate(2.0 - distance / 400.0);
    const float slope = flatness + macro * 0.08 + ragged;
    cover.slope = slope;
    cover.rock = max(smoothstep(rockStart, rockStart - RockWidth, slope), outcrops);
    // Plage : jusqu'à beach.y mètres au-dessus de la mer (qu'il y ait un océan ou non), limite fondue sur un
    // cinquième de sa hauteur et déplacée par les taches de 30 % au plus : elle suit la côte sans faire de bande droite.
    const float beachHeight = max(planet.beach.y, 0.0);
    const float beachTop = planet.beach.x + beachHeight;
    const float beachBlur = min(max(0.2 * beachHeight, 0.3), 0.0015 * relief);
    cover.beach = smoothstep(beachTop + beachBlur, beachTop - beachBlur, altitude + macro * 0.6 * beachHeight) * (1.0 - cover.rock);

    // Climat des grandes échelles (par sommet), déplacé par les taches.
    cover.temperature = climate.x + macro * 4.0;
    // Le bruit fin effrange les limites, larges : de l'une à l'autre, les matières se mêlent.
    const float humidity = climate.y + macro * 0.2 + fringe * 0.2;
    cover.meadow = MeadowTint(planet, local, climate.y, macro, distance);

    // Biomes : terre nue entre désert et prairie ; sable là où il fait chaud et sec ; herbe là où c'est humide, avec
    // des taches de terre ; l'herbe jaunit dans le froid (toundra) ; neige quand il gèle, comme au-dessus de snowLevel.
    // Climat sec (PlanetData::dry.x) : ni herbe, et le sable sans condition de chaleur.
    cover.grassy = smoothstep(0.3, 0.55, humidity) * (1.0 - cover.alpine) * (1.0 - planet.dry.x);
    cover.desert = smoothstep(0.3, 0.15, humidity) * max(smoothstep(8.0, 18.0, cover.temperature), planet.dry.x);
    // Terre nue dans l'herbe : là où elle a une cause (terre mince, début de pente, sol sec), presque pas dans une plaine
    // humide. Déchiquetée par trois tailles de bruit et fondue, dans une herbe qui sèche en s'en approchant : une seule
    // taille et un seuil étroit donnaient des taches rondes toutes pareilles, comme un camouflage. Au loin, la part
    // moyenne (les taches s'effacent avant de scintiller).
    const float worn = saturate(0.3 * smoothstep(0.6, 0.15, soil) + 0.35 * smoothstep(0.99, 0.94, flatness)
                                + 0.5 * saturate(0.55 - climate.y) + macro * 0.3 - 0.02);
    const float bare = ((PlanetNoise(local * (1.0 / 31.0) + 3.0) - 0.5) * 0.8 + fringe + 0.1) * 1.8 + worn - 0.5;
    const float bareNear = saturate(2.0 - distance / 4000.0);
    cover.patches = 0.85 * lerp(smoothstep(0.0, 1.0, worn), smoothstep(-0.3, 0.3, bare), bareNear);
    const float parched = 0.55 * lerp(smoothstep(0.0, 0.8, worn), smoothstep(-0.7, 0.0, bare), bareNear);
    cover.meadow = lerp(cover.meadow, StrawTint * 0.9, parched * saturate(planet.ground.w));
    // Talus : la terre nue entre l'herbe et la roche, d'autant plus large que la terre est épaisse (de 0,05 à 0,14 de
    // cosinus de pente, 8 à 15°). L'herbe s'arrête à son bord haut ; on y lit les horizons du sol en descendant la pente.
    const float bankStart = rockStart + lerp(0.05, 0.14, soil);
    cover.foot = smoothstep(bankStart, bankStart - 0.04, slope) * (1.0 - cover.beach) * 0.9;
    cover.horizon = lerp(saturate((bankStart - slope) / max(bankStart - rockStart, 0.01)), 1.0, cover.alpine);
    // Lit des rivières : du sable, des bancs de gravier par taches de 5 à 15 m (la terre caillouteuse des talus, dessus)
    // et une bande de galets au bord de l'eau (riverBed de 0,1 à 0,5 : le haut du talus, ErosionMap RiverProfile). La
    // roche des pentes raides reste.
    const float shore = smoothstep(0.05, 0.2, riverBed) * (1.0 - smoothstep(0.45, 0.7, riverBed));
    const float gravel = max(riverBed * smoothstep(0.45, 0.6, PlanetNoise(local * (1.0 / 9.0) + 17.0) + macro * 0.3), shore)
                       * saturate(2.0 - distance / 3000.0);
    cover.beach = max(cover.beach, riverBed * (1.0 - cover.rock));
    cover.foot = max(cover.foot, gravel * (1.0 - cover.rock));
    cover.horizon = lerp(cover.horizon, 1.0, gravel);
    // Éboulis : les cailloux tombés des parois, en cônes et en tabliers de ~50 m (on ne sait pas d'ici où sont les
    // couloirs : des taches). Sur la roche des pentes moyennes (sous ~40°, les parois plus raides restent nues), sur le
    // haut des talus contre la roche, et sur presque tout l'étage rocheux hors roche. Pas sur les affleurements ni les
    // plages ; au loin, une part moyenne (les taches s'effacent avant de scintiller).
    const float conesNear = saturate(2.0 - distance / 6000.0);
    const float cones = lerp(0.5, smoothstep(0.3, 0.74, PlanetNoise(local * (1.0 / 53.0) + 71.0) + macro * 0.4 + fringe), conesNear);
    const float cliff = smoothstep(0.8, 0.74, slope); // pente de plus de 37 à 42° : paroi
    const float onRock = max(cover.rock - outcrops * (1.0 - cover.alpine), 0.0) * (1.0 - cliff) * cones;
    const float onBank = cover.foot * smoothstep(0.55, 0.9, cover.horizon) * cones;
    const float onAlpine = cover.alpine * (1.0 - cover.rock) * lerp(0.45, 1.0, cones);
    cover.scree = saturate(max(max(onRock, onBank), onAlpine)) * (1.0 - cover.beach);
    cover.rock *= 1.0 - cover.scree;
    cover.foot *= 1.0 - cover.scree;
    // Litière : feuilles, brindilles et aiguilles là où poussent les arbres (même part de forêt que leur semis), à la
    // place de l'herbe et de la terre du plat ; mêlée à l'herbe aux lisières et dans les clairières (les taches
    // déplacent le seuil). Ni sur la roche, les éboulis, les plages ni l'étage rocheux ; les talus la recouvrent.
    cover.litter = smoothstep(0.1, 0.7, forest * planet.rocks.z + macro * 0.2 + fringe * 0.5)
                 * (1.0 - cover.alpine) * (1.0 - cover.rock) * (1.0 - cover.scree) * (1.0 - cover.beach);
    // Terre sèche craquelée : sur le plat des régions sèches sans être désertiques (humidité de 0,15 à 0,45, entre le
    // sable et la prairie, là où la terre est nue), par plaques de ~100 m mêlées à la terre. Pas dans le froid (sol
    // gelé), ni dans le lit des rivières ; au loin, une part moyenne (les plaques s'effacent avant de scintiller).
    const float dryBand = smoothstep(0.1, 0.2, humidity) * smoothstep(0.48, 0.36, humidity);
    const float platesNear = saturate(2.0 - distance / 6000.0);
    const float plates = lerp(0.45, smoothstep(0.3, 0.7, PlanetNoise(local * (1.0 / 113.0) + 89.0) + macro * 0.4 + fringe * 0.6), platesNear);
    cover.dry = saturate(dryBand * plates * planet.rocks.w) * smoothstep(0.9, 0.96, flatness)
              * smoothstep(2.0, 8.0, cover.temperature) * (1.0 - riverBed) * (1.0 - cover.rock);
    const float frozen = smoothstep(planet.dry.y, planet.dry.y - 6.0, cover.temperature);
    cover.snow = max(smoothstep(planet.shape.z - 0.0375 * relief, planet.shape.z + 0.0375 * relief, altitude + macro * 0.19 * relief), frozen)
               * smoothstep(0.5, 0.65, flatness);
    if (planet.beach.z > 0.0) {
        // Sans zones (PlanetComponent::zones, une lune) : roche partout, aussi avec les textures du sol, qui ne passent
        // pas par les couleurs de chaque matière.
        cover.rock = 1.0;
        cover.beach = 0.0;
        cover.grassy = 0.0;
        cover.desert = 0.0;
        cover.patches = 0.0;
        cover.foot = 0.0;
        cover.horizon = 0.0;
        cover.snow = 0.0;
        cover.alpine = 0.0;
        cover.scree = 0.0;
        cover.litter = 0.0;
        cover.dry = 0.0;
        cover.meadow = float3(1.0);
    }
    return cover;
}

// Part de l'herbe dans le sol, comme les couches de CoverGround dans PlanetColor : posée sur la terre, puis recouverte
// par la terre sèche, le sable, la litière (quelques brins la traversent), la terre des pieds de pente, la roche, les
// éboulis et la neige.
float GrassShare(GroundCover cover)
{
    return cover.grassy * (1.0 - cover.patches) * (1.0 - cover.dry) * (1.0 - max(cover.desert, cover.beach))
         * (1.0 - 0.85 * cover.litter) * (1.0 - cover.foot) * (1.0 - cover.rock) * (1.0 - cover.scree) * (1.0 - cover.snow);
}

// Part de la roche qui est une falaise : parois de grès, dès 23° et pleine au-delà de 32° (le bas d'une paroi de plateau
// est à 30-40° : à partir de 45° seulement, il restait en gravier). Limite déchiquetée par la moitié du bruit de
// GroundCover::slope : entière, elle laissait des plaques d'éboulis au milieu de la paroi ; sans, elle suivrait le
// maillage. Son image a déjà la couleur du grès (LithologyTint ne la reteinte pas) et ses propres bancs (CliffStrata :
// strates calculées à moitié).
float CliffShare(float3 lithology, float flatness, GroundCover cover)
{
    const float slope = lerp(flatness, cover.slope, 0.5);
    return smoothstep(0.45, 0.7, lithology.z) * (1.0 - smoothstep(0.85, 0.92, slope));
}

// Paroi de grès mise à nu (cliff : CliffShare) : ni éboulis ni terre, qui tiennent sur les pentes moyennes des autres
// roches mais donnaient ici des falaises de gravier. Ils restent à son pied, en pente plus douce. À part de
// GetGroundCover, que l'herbe partage sans connaître la roche-mère : à ces pentes, elle ne pousse déjà presque plus.
void BareCliff(inout GroundCover cover, float cliff)
{
    const float bare = cliff * (1.0 - cover.beach);
    cover.rock = max(cover.rock, bare);
    cover.scree *= 1.0 - bare;
    cover.foot *= 1.0 - bare;
}

// Horizons du sol (teinte de la terre, sans image de plus) : humus sombre sous l'herbe, plus sombre encore là où c'est
// humide ; terre teintée par la roche-mère au milieu du talus ; contre la roche, l'altérite (terre caillouteuse, plus
// claire et grise). Sur le plat (horizon 0) : l'humus, que les taches de terre montrent dans l'herbe.
float3 SoilHorizonTint(GroundCover cover, float humidity)
{
    const float h = saturate(cover.horizon + cover.macro * 0.3);
    // L'image de terre telle quelle au milieu du talus ; humus plus sombre et plus brun.
    const float3 humus = float3(0.68, 0.58, 0.5) * lerp(1.0, 0.8, saturate(humidity));
    const float3 earth = float3(1.0);
    const float3 weathered = float3(1.3, 1.24, 1.16);
    return lerp(lerp(humus, earth, smoothstep(0.1, 0.45, h)), weathered, smoothstep(0.7, 0.95, h));
}

// Teinte de l'herbe (couche du sol et brins de Grass.slang) : celle de l'endroit (MeadowTint), jaunie dans le froid, par
// taches sèches, et de `dry` en plus.
float3 GrassDryTint(GroundCover cover, float dry)
{
    const float cold = smoothstep(6.0, -4.0, cover.temperature) * 0.7;
    return cover.meadow * lerp(float3(1.0), float3(1.5, 1.2, 0.6), max(max(cold, saturate(cover.macro * 1.6) * 0.4), dry));
}

// Couleur de l'herbe sans teinte : la moyenne de son image (textures du sol) ou la couleur de la planète.
float3 GrassBaseColor(PlanetData planet)
{
    return planet.climate.w > 0.0 ? GroundAverage(GroundGrass, float3(0.0, 1.0, 0.0)).color * GroundTint(planet, GroundGrass)
                                  : planet.grass.rgb;
}

// Clarté moyenne d'un pré en brins vu d'en haut (pied sombre, pointes claires : fragmentGrass), que le sol prend sous lui.
static const float GrassMeadowShade = 0.5;

// Clarté du pré peint au sol, que la pelouse instanciée prend aussi au loin (LawnPlanet.slang). Face au soleil (againstSun
// = 1), on voit les brins par leur côté à l'ombre : plus sombre que de dos. Au loin, seulement leurs pointes claires.
float MeadowLight(float distance, float againstSun)
{
    return GrassMeadowShade * lerp(1.0, 0.6, againstSun) * lerp(1.0, 1.3, smoothstep(20.0, 150.0, distance));
}

// Couleurs du sol vu de l'espace (OrbitShare), accordées au voile bleu de l'air qui reste devant lui :
// - prés et forêts (share : leur part du point ; PlanetComponent::spaceVegetation) : plus clairs et un peu plus
//   saturés, l'air les confondait avec la mer ;
// - terres nues (bare : leur part, sans la neige ; spaceColors) : un peu plus claires et plus chaudes, le même
//   bleu les rendait mauves. Peu : à 1,75 de rouge, elles viraient à l'orange et changeaient trop en descendant.
float3 OrbitGround(PlanetData planet, float3 color, float share, float bare)
{
    const float orbit = OrbitShare(planet);
    if (orbit <= 0.0) {
        return color;
    }
    const float green = orbit * planet.dry.z * share;
    const float warm = orbit * planet.dry.w * bare * (1.0 - share);
    const float luma = dot(color, float3(0.2126, 0.7152, 0.0722));
    const float3 vivid = max(luma + (color - luma) * (1.0 + 0.2 * green), 0.1 * color);
    return vivid * lerp(float3(1.0), float3(1.2, 1.2, 0.9), green) * lerp(float3(1.0), float3(1.35, 1.28, 1.02), warm);
}
