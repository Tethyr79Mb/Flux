// Strates et fissures de la roche des planètes, et de quoi poser une matière sur une autre (hauteurs, petit relief). Morceau
// de Mesh.slang, inclus par PlanetVertex.slang.

// Bancs horizontaux peints sur la roche (pentes, falaises, canyons) : le relief n'a pas de dessous, les couches se voient
// là où il fait une coupe. Une formule, rien de stocké, sans effet sur la collision.

// Coordonnée des strates d'un sommet (position : relative au centre de la tuile) : son altitude, déplacée par des plis
// de planet.strata.z mètres sur 4 à 25 km (les bancs ne sont pas des courbes de niveau), en épaisseurs de banc.
// L'altitude part de celle du centre (ground.w, en double sur le CPU) : |c + p| - |c| = (2 c·p + p²) / (|c + p| + |c|)
// reste précise au mm, quand length(c + p) en float ne garde que 0,5 m à 6 000 km du centre.
float StrataCoordinate(PlanetData planet, DrawData draw, float3 position)
{
    if (planet.strata.x <= 0.0) {
        return 0.0;
    }
    const float3 center = draw.rim.xyz;
    const float3 local = center + position;
    const float altitude = draw.ground.w + (2.0 * dot(center, position) + dot(position, position)) / (length(local) + length(center));
    const float3 q = normalize(local) * planet.shape.x;
    const float folds = (ClimateNoise(q * (1.0 / 23000.0) + 301.0) - 0.5) * 2.0 + (ClimateNoise(q * (1.0 / 4100.0) + 401.0) - 0.5) * 0.7;
    return (altitude + folds * planet.strata.z) / planet.strata.y;
}

struct Strata
{
    float3 tint;     // multiplie la couleur de la roche
    float roughness; // ajoutée à sa rugosité (bancs tendres plus rugueux)
    float bump;      // saillie des bancs durs, creux des tendres (m)
};

// Un rang de bancs de la coordonnée c (en bancs de ce rang ; footprint : ce qu'un pixel en couvre) : clarté au hasard
// de chaque banc, joint sombre à sa base, dureté. Effacé avant d'être plus fin que deux pixels (il scintillerait).
// D'un banc au suivant, le passage est fondu sur un pixel de part et d'autre : net, il faisait des marches d'escalier.
// Renvoie la clarté (autour de 0) ; hue : 0 à 1 par banc, pour la couleur.
float StrataBeds(float c, float footprint, uint seed, float joint, inout float bump, inout float hue, inout float soft)
{
    const float visible = 1.0 - smoothstep(0.2, 0.5, footprint);
    if (visible <= 0.0) {
        return 0.0;
    }
    // Limite la plus proche : le banc du dessous (upper - 1) et celui du dessus se partagent le pixel qui la coupe.
    const int upper = int(round(c));
    const float d = c - float(upper);
    const float width = max(footprint, 1.0e-4);
    const float above = smoothstep(-width, width, d);
    const float h = lerp(ClimateHash(int3(upper - 1, int(seed), 17)), ClimateHash(int3(upper, int(seed), 17)), above);
    const float hard = lerp(ClimateHash(int3(upper - 1, int(seed), 29)), ClimateHash(int3(upper, int(seed), 29)), above) - 0.5;
    // Joint : un trait sombre au bas de chaque banc, plus large de loin pour rester visible jusqu'à son effacement.
    const float seam = smoothstep(-width, 0.0, d) * (1.0 - smoothstep(0.0, joint + width, d)) * joint * 4.0;
    bump += hard * smoothstep(0.0, 0.2, abs(d)) * visible; // nulle à la limite : la saillie n'y saute pas
    hue = lerp(hue, h, visible * 0.5);
    soft = max(soft, -hard * visible);
    return ((h - 0.5) - seam) * visible;
}

// Couleur, rugosité et saillie des strates en un point de la roche (strata : StrataCoordinate ; lithology : Lithology).
// Trois rangs : bancs, groupes de ~5 bancs, formations de ~25 (de loin, seules les formations restent). Nettes dans le
// calcaire (clair, joints marneux) et le grès (bandes ocre, rousses, crème), en coulées épaisses dans le basalte (joints
// rouillés), presque rien dans le granit. footprint : largeur du pixel en bancs (fwidth de StrataPosition).
Strata RockStrataAt(PlanetData planet, float c, float footprint, float3 lithology, float distance)
{
    Strata result;
    result.tint = float3(1.0);
    result.roughness = 0.0;
    result.bump = 0.0;
    if (planet.strata.x <= 0.0) {
        return result;
    }
    const float basalt = saturate(1.0 - lithology.x - lithology.y - lithology.z);
    const float sediment = lithology.y + lithology.z;
    float bump = 0.0;
    float hue = 0.5;
    float soft = 0.0;
    const float beds = StrataBeds(c, footprint, 1u, 0.06, bump, hue, soft) * (0.35 * sediment + 0.08 * basalt + 0.04 * lithology.x);
    float bedBump = bump;
    bump = 0.0;
    const float sets = StrataBeds(c * (1.0 / 4.7) + 0.31, footprint * (1.0 / 4.7), 2u, 0.03, bump, hue, soft)
                     * (0.3 * sediment + 0.4 * basalt + 0.04 * lithology.x);
    const float setBump = bump;
    bump = 0.0;
    const float formations = StrataBeds(c * (1.0 / 23.0) + 0.57, footprint * (1.0 / 23.0), 3u, 0.0, bump, hue, soft)
                           * (0.35 * sediment + 0.25 * basalt);
    const float strength = planet.strata.x;
    const float3 luma = float3(0.2126, 0.7152, 0.0722);
    // Grès : de l'ocre rouge au crème selon les bancs ; calcaire : du gris au crème ; basalte : rouille dans les joints.
    float3 color = lerp(float3(1.25, 0.82, 0.6), float3(1.05, 1.0, 0.88), hue) * lithology.z
                 + lerp(float3(0.92, 0.95, 1.0), float3(1.06, 1.02, 0.92), hue) * lithology.y
                 + lerp(float3(1.0), float3(1.12, 0.92, 0.82), saturate(-beds * 4.0)) * basalt + lithology.x;
    color /= max(dot(color, luma), 0.01);
    result.tint = lerp(float3(1.0), color * max(1.0 + beds + sets + formations, 0.3), strength);
    result.roughness = soft * 0.08 * sediment * strength;
    // Saillie : une fraction de l'épaisseur des bancs, effacée de loin (le petit relief n'y est plus qu'un grain).
    result.bump = (bedBump * 0.12 + setBump * 0.5 + bump * 1.5) * planet.strata.y * (sediment + 0.6 * basalt) * strength
                * saturate(2.0 - distance / 600.0);
    return result;
}

// Position dans les strates : bancs pas tout à fait réguliers, ondulés d'un tiers de banc sur une vingtaine de mètres.
float StrataPosition(float strata, float3 local, float distance)
{
    return strata + (PlanetNoise(local * (1.0 / 19.0) + 7.0) - 0.5) * 0.6 * saturate(2.0 - distance / 1500.0);
}

// Strates au pixel, leur finesse par les dérivées à l'écran : à appeler hors de toute branche par pixel.
Strata RockStrata(PlanetData planet, float strata, float3 lithology, float3 local, float distance)
{
    const float c = StrataPosition(strata, local, distance);
    return RockStrataAt(planet, c, fwidth(c), lithology, distance);
}

// Fissures de la roche (diaclases) : des lignes presque verticales, plus sombres et en creux, de quelques mètres à
// 2 km. De plus près, l'image de roche (ses quatre échelles) donne le détail ; de plus loin, la falaise ne se lit
// plus que par sa forme. Sans elles, une paroi de 300 m n'était que l'image répétée, sans grande cassure.
struct RockFracture
{
    float crack; // 0 à 1 : au fond d'une fissure
    float depth; // creux (m) pour BumpNormal : à peu près la largeur de la fissure (pas de paroi verticale)
};

static const float RockFractureShade = 0.45; // clarté au fond d'une fissure
static const float RockFracturePeriod = 1024.0; // GroundPeriod (déclaré plus bas avec les images du sol)

// Bruit de valeur 3D (0 à 1) qui se répète tous les `period` entiers : lu sur les coordonnées du sol modulo
// GroundPeriod, il ne fait pas de couture entre deux tuiles si GroundPeriod / espacement vaut `period`.
float PeriodicNoise(float3 x, int period, int seed)
{
    const float3 f = floor(x);
    const int3 i = int3(f);
    float3 t = x - f;
    t = t * t * (3.0 - 2.0 * t);
    const int3 a = ((i % period) + period) % period;
    const int3 b = (a + 1) % period;
    const float c000 = ClimateHash(int3(a.x, a.y, a.z) + seed * 7919);
    const float c100 = ClimateHash(int3(b.x, a.y, a.z) + seed * 7919);
    const float c010 = ClimateHash(int3(a.x, b.y, a.z) + seed * 7919);
    const float c110 = ClimateHash(int3(b.x, b.y, a.z) + seed * 7919);
    const float c001 = ClimateHash(int3(a.x, a.y, b.z) + seed * 7919);
    const float c101 = ClimateHash(int3(b.x, a.y, b.z) + seed * 7919);
    const float c011 = ClimateHash(int3(a.x, b.y, b.z) + seed * 7919);
    const float c111 = ClimateHash(int3(b.x, b.y, b.z) + seed * 7919);
    return lerp(lerp(lerp(c000, c100, t.x), lerp(c010, c110, t.x), t.y), lerp(lerp(c001, c101, t.x), lerp(c011, c111, t.x), t.y), t.z);
}

// Un réseau de fissures d'espacement `spacing` (m, divise GroundPeriod) : les lignes où un bruit vaut 0,5, étirées à
// la verticale (le bruit varie quatre fois moins vite en montant). ground : coordonnées du sol (modulo GroundPeriod,
// précises au millimètre) ; sink : la verticale fois les trois quarts de l'altitude, retirée. Pas la direction du point fois
// le rayon : à 600 km du centre, un float n'y est précis qu'à 6 cm près et le bord des fissures avançait par paliers
// (marches et hachures sombres de près). Effacé avant d'être plus fin qu'un pixel (il scintillerait).
float RockFractureLines(float3 ground, float3 sink, float spacing, float width, float pixel, int seed)
{
    const float visible = 1.0 - smoothstep(0.5, 1.0, pixel / (width * spacing));
    if (visible <= 0.0) {
        return 0.0;
    }
    const float3 q = (ground - sink) * (1.0 / spacing);
    const float gap = abs(PeriodicNoise(q, int(RockFracturePeriod / spacing + 0.5), seed) - 0.5);
    // Largeur de la ligne en valeur de bruit : le bruit change d'environ 1 par espacement.
    const float edge = width + pixel / spacing;
    return (1.0 - smoothstep(width * 0.3, edge, gap)) * visible;
}

// ground : coordonnées du sol (groundPosition) ; altitude : précise (DrawData::ground.w et le décalage du point dans
// sa tuile) ; pixel : taille d'un pixel au sol (m) ; amount : part de roche visible (rien à calculer sans roche).
RockFracture RockFractures(PlanetData planet, float3 up, float3 ground, float altitude, float distance, float pixel, float amount)
{
    RockFracture result;
    result.crack = 0.0;
    result.depth = 0.0;
    const float fade = 1.0 - smoothstep(1000.0, 2000.0, distance);
    if (amount <= 0.01 || fade <= 0.0 || planet.beach.z > 0.0) {
        return result;
    }
    // Pas partout : des zones de roche fracturée et d'autres massives (taches de ~120 m, l'imprécision n'y compte pas) ;
    // elles cachent aussi la répétition des fissures tous les GroundPeriod.
    const float zones = smoothstep(0.35, 0.65, PlanetNoise(up * (planet.shape.x / 120.0) + 13.0));
    if (zones <= 0.0) {
        return result;
    }
    const float3 sink = up * (altitude * 0.75);
    const float fine = RockFractureLines(ground, sink, 8.0, 0.025, pixel, 3) * 0.7;
    const float wide = RockFractureLines(ground, sink, 32.0, 0.02, pixel, 29);
    result.crack = max(fine, wide) * zones * fade;
    // Creux de l'ordre de la largeur des fissures (20 et 60 cm) : plus profond, ses bords se dessinaient en hachures.
    result.depth = max(fine * 0.2, wide * 0.6) * zones * fade;
    return result;
}

// Part de la deuxième matière (t, 0 à 1) corrigée par les hauteurs des images (rise : la sienne moins celle de la
// première) : au bord d'une matière en relief, ses bosses passent devant l'autre et ses creux s'en remplissent (neige,
// herbe ou terre dans les fissures de la roche), au lieu d'un fondu flou. 0 et 1 inchangés ; à hauteurs égales (sans
// image de hauteur : 0,5), rien ne change.
static const float GroundHeightContrast = 3.0;

float GroundHeightBlend(float t, float rise)
{
    return saturate(t + rise * GroundHeightContrast * 2.0 * min(t, 1.0 - t));
}

// Normale penchée par une petite hauteur (m) au-dessus de la surface, par ses dérivées à l'écran (sans tangentes).
float3 BumpNormal(float3 normal, float3 worldPosition, float height)
{
    const float3 dp1 = ddx(worldPosition);
    const float3 dp2 = ddy(worldPosition);
    const float3 r1 = cross(dp2, normal);
    const float3 r2 = cross(normal, dp1);
    const float determinant = dot(dp1, r1);
    if (abs(determinant) <= 1.0e-12) {
        return normal;
    }
    const float3 gradient = sign(determinant) * (ddx(height) * r1 + ddy(height) * r2);
    return normalize(abs(determinant) * normal - gradient);
}
