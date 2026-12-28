// Climat, forêts et biomes des planètes, partagés par le sol (shaders/PlanetGround.slang, fragmentPlanet) et les arbres
// (shaders/PlanetTrees.slang, computeTrees) : les arbres poussent selon les biomes, et au-delà des arbres le sol prend
// la couleur des forêts aux mêmes endroits.

// Bruit de valeur 3D (de 0 à 1), lisse : hachage des coins entiers, interpolés.
float PlanetHash(float3 p)
{
    p = frac(p * 0.3183099 + 0.1) * 17.0;
    return frac(p.x * p.y * p.z * (p.x + p.y + p.z));
}

float PlanetNoise(float3 x)
{
    const float3 i = floor(x);
    float3 t = frac(x);
    t = t * t * (3.0 - 2.0 * t);
    return lerp(lerp(lerp(PlanetHash(i), PlanetHash(i + float3(1, 0, 0)), t.x),
                     lerp(PlanetHash(i + float3(0, 1, 0)), PlanetHash(i + float3(1, 1, 0)), t.x), t.y),
                lerp(lerp(PlanetHash(i + float3(0, 0, 1)), PlanetHash(i + float3(1, 0, 1)), t.x),
                     lerp(PlanetHash(i + float3(0, 1, 1)), PlanetHash(i + float3(1, 1, 1)), t.x), t.y), t.z);
}

// Bruit de valeur 3D (de 0 à 1) du climat et des forêts : comme PlanetNoise, mais haché sur des entiers, exact sur tous
// les GPU comme sur le CPU (ClimateNoise dans Planetology/TreeSowing.cpp, qui refait le semis des arbres pour leur
// collision). Le hachage en float de PlanetHash change d'un pilote à l'autre (multiplications fusionnées).
float ClimateHash(int3 c)
{
    uint x = uint(c.x) * 0x8da6b343u ^ uint(c.y) * 0xd8163841u ^ uint(c.z) * 0xcb1ab31fu;
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return float(x >> 8) * (1.0 / 16777216.0);
}

float ClimateNoise(float3 x)
{
    const float3 f = floor(x);
    const int3 i = int3(f);
    float3 t = x - f;
    t = t * t * (3.0 - 2.0 * t);
    return lerp(lerp(lerp(ClimateHash(i), ClimateHash(i + int3(1, 0, 0)), t.x),
                     lerp(ClimateHash(i + int3(0, 1, 0)), ClimateHash(i + int3(1, 1, 0)), t.x), t.y),
                lerp(lerp(ClimateHash(i + int3(0, 0, 1)), ClimateHash(i + int3(1, 0, 1)), t.x),
                     lerp(ClimateHash(i + int3(0, 1, 1)), ClimateHash(i + int3(1, 1, 1)), t.x), t.y), t.z);
}

// Humidité ajoutée selon la latitude (degrés), comme sur Terre : l'air chaud monte et pleut à l'équateur, redescend sec
// vers 25-30° (les grands déserts), pleut de nouveau vers 50-60° (forêts tempérées et boréales), redescend sec aux pôles.
float LatitudeHumidity(float degrees)
{
    const float equator = (degrees / 12.0) * (degrees / 12.0);
    const float tropics = ((degrees - 27.0) / 10.0) * ((degrees - 27.0) / 10.0);
    const float temperate = ((degrees - 55.0) / 13.0) * ((degrees - 55.0) / 13.0);
    return 0.3 * exp(-equator) - 0.35 * exp(-tropics) + 0.12 * exp(-temperate) - 0.15 * smoothstep(65.0, 90.0, degrees);
}

// Température (°C) et humidité (0 à 1 environ) au point `local` (repère de la planète, centre à l'origine).
// climate : température à l'équateur, aux pôles, humidité de la planète ; waterRadius : rayon de la surface de
// l'océan (0 : aucun). Les ceintures de latitude (LatitudeHumidity) décident d'abord, des taches de quelques centaines
// de km et de 30 km les déforment, les côtes sont plus humides. dry : 1 pour un climat sec (PlanetComponent::dryClimate),
// sans ceintures de pluie ; le semis des arbres l'ignore (rien ne pousse sur un climat sec, GetSowSettings), sa copie
// C++ (TreeSowing.cpp) aussi.
float2 ClimateAt(float radius, float relief, float3 climate, float waterRadius, float3 local, float dry = 0.0)
{
    relief = max(relief, 1.0);
    const float distance = length(local);
    const float altitude = distance - radius;
    const float latitude = abs(local.y) / max(distance, 1.0);
    const float temperature = lerp(climate.x, climate.y, (latitude * latitude) * (latitude * latitude))
                            - 0.0065 * max(altitude, 0.0) + (ClimateNoise(local * (100.0 / radius)) - 0.5) * 8.0;
    const float coast = waterRadius > 0.0 ? smoothstep(0.02 * relief, 0.0, distance - waterRadius) : 0.0;
    // Ceintures ondulées de ±8° (les déserts ne font pas le tour de la planète en ligne droite).
    const float wave = (ClimateNoise(local * (1.5 / radius) + 31.0) - 0.5) * 16.0;
    const float humidity = climate.z + LatitudeHumidity(abs(asin(saturate(latitude)) * 57.29578 + wave)) * (1.0 - dry)
                         + (ClimateNoise(local * (2.0 / radius) + 17.0) - 0.5) * 0.5
                         + (ClimateNoise(local * (1.0 / 30000.0) + 5.0) - 0.5) * 0.3 + coast * 0.3;
    return float2(temperature, humidity);
}

// Forêts : taches de 150 m à 1 km sur la sphère du rayon de la planète (flatPoint, m, repère de la planète), que le
// relief ne déplace pas. ForestNoise ne dépend que du point ; ForestMask en tire la forêt (1) ou non (0) pour une part
// couverte cover, ce qui permet une couverture par biome sans refaire le bruit. blur (0 à 1) : vu de loin, les taches
// plus petites que l'écart des points calculés (les sommets) s'effacent vers leur moyenne, au lieu de scintiller.
float ForestNoise(float3 flatPoint, float2 blur = float2(0.0))
{
    return 0.5 + (ClimateNoise(flatPoint * (1.0 / 600.0)) - 0.5) * 0.65 * (1.0 - blur.y)
         + (ClimateNoise(flatPoint * (1.0 / 150.0) + 7.0) - 0.5) * 0.35 * (1.0 - blur.x);
}

float ForestMask(float noise, float cover, float2 blur = float2(0.0))
{
    const float threshold = 0.8 - 0.6 * cover;
    const float width = 0.03 + 0.3 * blur.y;
    return smoothstep(threshold - width, threshold + width, noise);
}

// Humidité du relief (Planetology/ReliefWetness.hpp) : de -1 (crête) à 1 (fond de vallon), calculée par tuile
// (shaders/PlanetRelief.slang) et rangée dans chaque sommet. Ce qu'elle ajoute à l'humidité du climat et à la part
// couverte de forêts d'un biome.
static const float ReliefHumidity = 0.25;
static const float ReliefForest = 0.3;
// Forêt ajoutée sur les berges des rivières (RiverForest dans Planetology/ReliefWetness.hpp), en plus de leur humidité.
static const float RiverForest = 0.3;

// Les sommets des tuiles portent dans uv.x les zones du relief (Terrain::Zones : collines, montagnes, 0 à 1) sur
// 10 bits chacune, en un entier exact dans un float, et dans uv.y le sol (PackGround).
// z : la zone des plateaux, sur 4 bits au-dessus (moins de 2^24 : toujours exact).
float PackZones(float3 zones)
{
    const float3 q = round(saturate(zones) * float3(1023.0, 1023.0, 15.0));
    return (q.z * 1024.0 + q.x) * 1024.0 + q.y;
}

float3 UnpackZones(float packed)
{
    const float high = floor(packed * (1.0 / 1024.0));
    const float mesas = floor(high * (1.0 / 1024.0));
    return float3(float2(high - mesas * 1024.0, packed - high * 1024.0) * (1.0 / 1023.0), mesas * (1.0 / 15.0));
}

// uv.y : humidité du relief (-1 à 1), part du lit et des berges des rivières (0 à 1), sur 8 bits chacune, en un entier
// exact dans un float (moins de 2^24).
float PackGround(float wet, float bed, float bank)
{
    const float3 q = round(saturate(float3(wet * 0.5 + 0.5, bed, bank)) * 255.0);
    return (q.x * 256.0 + q.y) * 256.0 + q.z;
}

// x : humidité du sol (celle du relief, montée à 1 sur les berges) ; y : lit ; z : berges.
float3 UnpackGround(float packed)
{
    const float high = floor(packed * (1.0 / 65536.0));
    const float rest = packed - high * 65536.0;
    const float middle = floor(rest * (1.0 / 256.0));
    const float bank = (rest - middle * 256.0) * (1.0 / 255.0);
    return float3(lerp(high * (2.0 / 255.0) - 1.0, 1.0, bank), middle * (1.0 / 255.0), bank);
}

// --- Roche-mère (géologie, étape 2) ---

// Roche sous le sol, par régions de 20 à 80 km aux bords fondus sur quelques km (flatPoint : point sur la sphère du
// rayon de la planète, m ; mountains, mesas : zones des montagnes et des plateaux, Terrain::Zones). x : granit, surtout
// dans les chaînes ; y : calcaire et z : grès, dans les plaines et les bassins ; basalte (1 - x - y - z) par taches. Une formule, rien de
// stocké, sans effet sur la collision : seulement la couleur du sol et la profondeur de sa terre.
float3 Lithology(float3 flatPoint, float mountains, float mesas)
{
    const float3 p = flatPoint * (1.0 / 45000.0);
    // Bords ondulés : le point lu est déplacé par un bruit plus fin (les régions ne sont pas des taches rondes).
    const float3 warp = float3(ClimateNoise(p * 3.0 + 13.0), ClimateNoise(p * 3.0 + 57.0), ClimateNoise(p * 3.0 + 91.0)) - 0.5;
    const float a = ClimateNoise(p + warp * 0.6 + 101.0);
    const float b = ClimateNoise(p * 1.7 + warp * 0.8 + 211.0);
    const float basalt = smoothstep(0.66, 0.72, b);
    const float granite = smoothstep(0.55, 0.62, a + 0.3 * mountains) * (1.0 - basalt) * (1.0 - mesas);
    const float sediment = 1.0 - basalt - granite;
    // Les plateaux à falaises sont de grès, comme leurs modèles sur Terre (ou de basalte, là où il y en a).
    const float sandstone = smoothstep(0.42, 0.5, b + (a - 0.5) * 0.3 + 0.5 * mesas);
    return float3(granite, sediment * (1.0 - sandstone), sediment * sandstone);
}

// Profondeur de la terre (0 : roche à nu, 1 : sol épais) : selon l'humidité du relief (wet, de -1 sur les crêtes à 1
// au fond des vallons) et la roche (le calcaire et le grès font des sols minces, le basalte des sols riches).
float SoilDepth(float wet, float3 lithology)
{
    const float basalt = saturate(1.0 - lithology.x - lithology.y - lithology.z);
    return saturate(0.55 + 0.45 * wet - 0.2 * lithology.y - 0.1 * lithology.z + 0.1 * basalt);
}

// Cosinus de la pente où la roche commence (PlanetComponent::rockSlope, en cosinus : rockCosine, pour une terre moyenne
// de 0,55) : plus tôt sous une terre mince (crêtes, calcaire), plus tard sous une terre épaisse (elle tient sur les
// pentes). Avec rockSlope = 28° : 20° sur les crêtes, 34° au fond des vallons. RockStart dans TreeSowing.cpp, pareil.
float RockStart(float soil, float rockCosine)
{
    return rockCosine + (0.55 - saturate(soil)) * 0.12;
}

// La roche couvre tout RockWidth de cosinus plus loin que RockStart ; les arbres s'arrêtent à mi-chemin (Plant).
static const float RockWidth = 0.08;

// --- Biomes (Planetology::VegetationLibrary) ---

static const uint MaxBiomes = 8; // VegetationLibrary::MaxBiomes

// Doit correspondre à Planetology::BiomeGpu : où pousse un biome, et ses forêts vues de loin.
struct Biome
{
    float4 zones;    // x, y, z : part prise dans les plaines, les collines, les montagnes ; w : part couverte de forêts
    float4 ranges;   // x, y : altitude (fraction du relief, au-dessus du niveau zéro) ; z, w : température (°C)
    float4 humidity; // x, y : humidité ; z : densité des forêts ; w : taille des arbres (x celle de l'espèce)
    float4 color;    // rgb : couleur linéaire des cimes (moyenne de ses espèces) ; w : taille des bosquets d'une espèce (m)
    float4 rocks;    // préférence pour le granit, le calcaire, le grès, le basalte (Lithology)
    float4 soil;     // x, y : profondeur de la terre (SoilDepth ; au-delà de 0 et 1 : sans borne) ; z, w : densité et taille du sous-bois
};

// 1 entre low et high, 0 au-delà de soft de part et d'autre.
float BiomeBand(float x, float low, float high, float soft)
{
    return smoothstep(low - soft, low + soft, x) * (1.0 - smoothstep(high - soft, high + soft, x));
}

// Part du point dans les plaines, les collines et les montagnes (zones : Terrain::Zones, collines et montagnes).
float3 ZoneShares(float2 zones)
{
    return float3((1.0 - zones.x) * (1.0 - zones.y), zones.x * (1.0 - zones.y), zones.y);
}

// Convenance du biome au point (0 à 1) : zoneShares (ZoneShares), altitude (fraction du relief), climat (température,
// humidité, voir ClimateAt). Les biomes passent dans l'ordre de la planète : chacun prend sa convenance de ce que les
// précédents ont laissé (le premier qui convient prend tout), les plus particuliers d'abord. Là où aucun ne convient,
// rien ne pousse.
// geology : roche-mère (Lithology : granit, calcaire, grès ; le reste basalte) et w, profondeur de la terre (SoilDepth).
float BiomeFit(Biome biome, float3 zoneShares, float altitude, float2 climate, float4 geology)
{
    const float4 rocks = float4(geology.xyz, saturate(1.0 - geology.x - geology.y - geology.z));
    return saturate(dot(biome.zones.xyz, zoneShares)) * BiomeBand(altitude, biome.ranges.x, biome.ranges.y, 0.02)
         * BiomeBand(climate.x, biome.ranges.z, biome.ranges.w, 2.0) * BiomeBand(climate.y, biome.humidity.x, biome.humidity.y, 0.05)
         * saturate(dot(biome.rocks, rocks)) * BiomeBand(geology.w, biome.soil.x, biome.soil.y, 0.05);
}
