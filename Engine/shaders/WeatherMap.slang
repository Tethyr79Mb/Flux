// Carte météo des nuages d'une planète (Planetology::WeatherMap) : où le ciel est plutôt couvert ou plutôt dégagé, à
// l'échelle de la planète. Un bruit entraîné par des vents (méandres, bandes d'est en ouest, dépressions qui tournent)
// donne des régions étirées et des bandes enroulées, qu'un bruit seul, pareil partout, ne fait pas. Calculée une fois :
// bien trop chère pour chaque pas de la marche des nuages, qui n'en lit qu'un texel (CloudRegion dans Mesh.slang).

#include "Octahedron.slang"
#include "PlanetClimate.slang"

// Doit correspondre à Constants dans WeatherMap.cpp.
struct Constants
{
    float3 offset;  // décalage des bruits, tiré de la graine
    float scale;    // taille des régions (1 : réglage de base)
    float wind;     // étirement par les vents (0 : aucun)
    uint cyclones;  // dépressions
    uint layer;     // étage de la texture, un carré de `size` pixels par carte
    uint size;
};

[[vk::binding(0, 0)]] [[vk::image_format("rgba8")]] RWTexture2D<float4> target;
[[vk::push_constant]] ConstantBuffer<Constants> constants;

static const uint MaxCyclones = 16; // WeatherMap::MaxCyclones
static const uint WindSteps = 10; // plus loin, les amas deviennent des filaments
static const float WindStep = 0.022; // radians parcourus par pas dans un vent de 1

struct Cyclone
{
    float3 center;
    float size; // radians
    float turn; // sens de rotation : opposé d'un hémisphère à l'autre
};

static Cyclone cyclones[MaxCyclones];

float WeatherNoise(float3 p, int octaves)
{
    p += constants.offset;
    float value = 0.0;
    float amplitude = 0.5;
    float sum = 0.0;
    for (int i = 0; i < octaves; ++i) {
        value += amplitude * PlanetNoise(p);
        sum += amplitude;
        p = p * 2.07 + 5.3;
        amplitude *= 0.55;
    }
    return value / sum;
}

// Vent sans source ni puits (rotationnel d'un bruit) : il étire sans vider une région ni en entasser une autre.
float3 WindMeanders(float3 direction, float frequency, float shift)
{
    const float e = 0.12 / frequency;
    const float here = WeatherNoise(direction * frequency + shift, 2);
    const float3 gradient = float3(WeatherNoise((direction + float3(e, 0.0, 0.0)) * frequency + shift, 2),
                                   WeatherNoise((direction + float3(0.0, e, 0.0)) * frequency + shift, 2),
                                   WeatherNoise((direction + float3(0.0, 0.0, e)) * frequency + shift, 2)) - here;
    return cross(direction, gradient / e) / frequency;
}

void PlaceCyclones()
{
    for (uint i = 0; i < min(constants.cyclones, MaxCyclones); ++i) {
        // Décalage entier : PlanetHash ne change pas assez entre deux points trop proches.
        const float3 seed = floor(constants.offset) + float3(float(i), 0.0, 0.0);
        const float longitude = 6.2831853 * PlanetHash(seed + float3(0.0, 3.0, 7.0));
        // Un hémisphère puis l'autre, jamais sur l'équateur : elles n'y tournent pas.
        const float turn = i % 2 == 0 ? 1.0 : -1.0;
        const float latitude = turn * lerp(0.2, 1.0, PlanetHash(seed + float3(0.0, 11.0, 2.0)));
        cyclones[i].center = float3(cos(latitude) * cos(longitude), sin(latitude), cos(latitude) * sin(longitude));
        cyclones[i].size = lerp(0.10, 0.30, pow(PlanetHash(seed + float3(0.0, 5.0, 19.0)), 1.5));
        cyclones[i].turn = turn;
    }
}

float3 Wind(float3 direction)
{
    float3 wind = WindMeanders(direction, 2.6 / constants.scale, 11.0) * 0.55 + WindMeanders(direction, 7.0 / constants.scale, 31.0) * 0.12;
    wind += cross(float3(0.0, 1.0, 0.0), direction) * 0.30 * sin(direction.y * 7.0); // bandes d'est en ouest
    for (uint i = 0; i < min(constants.cyclones, MaxCyclones); ++i) {
        const float r = acos(clamp(dot(direction, cyclones[i].center), -1.0, 1.0)) / cyclones[i].size;
        if (r < 3.0) {
            wind += cyclones[i].turn * cross(cyclones[i].center, direction) * (1.43 / (0.35 + r * r)) * exp(-r * r * 0.5);
        }
    }
    return wind * constants.wind;
}

// Ce que les dépressions ajoutent à la couverture : bras en spirale plus couverts, centre un peu dégagé.
float CycloneCover(float3 direction)
{
    float arms = 0.0;
    float eye = 0.0;
    for (uint i = 0; i < min(constants.cyclones, MaxCyclones); ++i) {
        const float3 center = cyclones[i].center;
        const float r = acos(clamp(dot(direction, center), -1.0, 1.0)) / cyclones[i].size;
        if (r >= 3.0) {
            continue;
        }
        const float3 east = normalize(cross(float3(0.0, 1.0, 0.0), center));
        const float angle = atan2(dot(direction, cross(center, east)), dot(direction, east)) * cyclones[i].turn;
        const float wobble = (WeatherNoise(direction * 9.0 + float(i), 3) - 0.5) * 2.7;
        const float spiral = cos(2.0 * angle + 5.5 * log(r + 0.12) + wobble);
        arms = max(arms, smoothstep(0.05, 0.95, spiral) * smoothstep(0.10, 0.28, r) * exp(-r * r * 0.55) * 1.15);
        eye += exp(-r * r * 0.9);
    }
    return arms - eye * 0.25;
}

// r : de 0 (dégagé) à 1 (couvert), 0,5 en moyenne.
[shader("compute")]
[numthreads(8, 8, 1)]
void computeWeather(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= constants.size)) {
        return;
    }
    // Les pixels du bord sont pile sur les plis de l'octaèdre : deux bords repliés l'un sur l'autre portent les mêmes
    // valeurs, et la lecture filtrée n'y montre pas de couture.
    const float3 direction = DecodeOctahedron(float2(id.xy) / float(constants.size - 1));
    PlaceCyclones();
    // Remonte le vent : ce qui est ici maintenant vient de là-bas.
    float3 origin = direction;
    for (uint i = 0; i < WindSteps; ++i) {
        origin = normalize(origin - Wind(origin) * WindStep);
    }
    const float region = WeatherNoise(origin * (3.4 / constants.scale) + 17.0, 3);
    const float bank = WeatherNoise(origin * (11.0 / constants.scale) + 29.0, 4);
    const float cover = (region - 0.5) * 2.2 + (bank - 0.5) * 2.4 + CycloneCover(direction);
    target[uint2(id.x, id.y + constants.layer * constants.size)] = float4(saturate(cover * 0.5 + 0.5), 0.0, 0.0, 1.0);
}
