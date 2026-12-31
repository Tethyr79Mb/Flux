// Tuiles des planètes au sommet : glissement vers la forme parente, sommets compacts, climat et forêts par sommet.
// Morceau de Mesh.slang, inclus par lui seul ; l'eau, l'herbe et les mesh shaders du sol s'en servent aussi.

// Glissement du sommet vers la forme parente : 0 près de la caméra, 1 au-delà de la distance où la parente prend
// le relais (calculé sur le sommet de la tuile, pour que deux tuiles voisines glissent pareil au même endroit).
float PlanetMorph(uint drawIndex, float3 position)
{
    const DrawData draw = draws[drawIndex];
    const float distance = length(Transform(draw.world, position).xyz);
    return saturate((distance - draw.normal[0].w) * draw.normal[2].w);
}

// Doit correspondre à NoTileCase (MeshRenderer.cpp) : la boîte est dans la donnée de dessin elle-même.
static const uint NoTileCase = 0xFFFFFFFFu;

// Boîte des sommets compacts de la tuile `drawIndex` : celle de sa case (previousWorld[1].w, bits d'un entier), écrite
// par PlanetTile.slang ; ou, pour le ruban des rivières construit par le CPU, previousWorld[0] et [1] eux-mêmes
// (previousWorld n'est pas lue pour les tuiles).
TileBox ReadTileBox(uint drawIndex)
{
    const float4 second = draws[drawIndex].previousWorld[1];
    const uint tileCase = asuint(second.w);
    if (tileCase == NoTileCase) {
        return MakeTileBox(draws[drawIndex].previousWorld[0], second);
    }
    return MakeTileBox(tileBoxes[tileCase * 2], tileBoxes[tileCase * 2 + 1]);
}

TileVertexData ReadTileVertex(uint drawIndex, PlanetVertexInput input)
{
    return UnpackTileVertex(ReadTileBox(drawIndex), input.a, input.b);
}

// Ce que les tuiles de planète gardent de VertexOutput : ni matériau ni points de l'image précédente (le sol ne
// bouge pas, son mouvement est nul), ni coordonnées de texture, qui seraient des sorties inutilisées par
// fragmentPlanet (la validation de Vulkan les signale).
struct PlanetSurface
{
    float4 position : SV_Position;
    float3 worldPosition : POSITION; // relatif à la caméra
    float3 normal   : NORMAL;
    nointerpolation uint draw : DRAW; // dans draws
};

PlanetSurface ToPlanetSurface(VertexOutput full)
{
    PlanetSurface surface;
    surface.position = full.position;
    surface.worldPosition = full.worldPosition;
    surface.normal = full.normal;
    surface.draw = full.draw;
    return surface;
}

struct PlanetVertexOutput
{
    PlanetSurface base;
    float3 planetPosition : PLANET; // dans le repère de la planète (son centre à l'origine)
    // Le même modulo GroundPeriod : coordonnées des textures du sol, précises même loin du centre de la planète.
    float3 groundPosition : GROUND;
    // Sol : température (°C) et humidité (0 à 1) sans les taches de moins de 400 m (voir PlanetClimate).
    float2 climate : CLIMATE;
    // Roche-mère (Lithology : granit, calcaire, grès ; le reste basalte) et profondeur de la terre (SoilDepth), par
    // sommet : les régions font des dizaines de km.
    float4 geology : GEOLOGY;
    // Strates de la roche : altitude plissée, en épaisseurs de banc (StrataCoordinate).
    float strata : STRATA;
    // Forêt (0 à 1) selon ses taches et les biomes, sans la pente ni la neige (vues au pixel), et la couleur de ses
    // cimes. Par sommet : ses taches font des centaines de mètres.
    float forest : FOREST;
    float3 forestColor : FOREST_COLOR;
    // Lit d'une rivière (0 à 1, Terrain::GetRiver) : sable et gravier, sans herbe ni forêt.
    float riverBed : RIVER_BED;
    // L'air et l'ombre des nuages : dans la passe d'éclairage (Lighting.slang), une fois par pixel visible.
};

float3 AirTo(float3 worldPosition, out float3 transmittance);
float CloudShadow(float3 worldPosition);

// Climat d'un point de la planète (local : repère de la planète), aux grandes échelles seulement : calculé par sommet,
// pas par pixel, car il varie sur des kilomètres (les taches de 20 à 400 m s'ajoutent au pixel). Température : de
// l'équateur aux pôles (axe y de la planète ; froide surtout au-delà de 50°), 6,5 °C de moins par km d'altitude, plus
// des écarts de quelques degrés. Humidité : bruit de 300 km et de 30 km autour de celle de la planète, plus forte dans
// les 2 % du relief au-dessus de la mer. Ces échelles ne s'effacent pas au loin : vues de l'espace, les zones restent.
// Lumière de contour d'une planète sans air (RimLightComponent ; avec air, l'atmosphère fait le halo) : selon sa sphère, pas son relief, pour un liseré net au bord
// du disque sans faire briller chaque montagne de profil. Ajoutée après l'air : elle reste visible à travers lui.
float3 PlanetRim(PlanetData planet, float3 worldUp, float3 toEye)
{
    if (planet.rim.w <= 0.0) {
        return float3(0.0);
    }
    return planet.rim.rgb * pow(1.0 - saturate(dot(worldUp, toEye)), planet.rim.w);
}

float2 PlanetClimate(PlanetData planet, float3 local)
{
    return ClimateAt(planet.shape.x, planet.shape.y, planet.climate.xyz, planet.water.w, local, planet.dry.x);
}

#include "PlanetRock.slang"

// Part de la forêt en un point du sol (0 à 1) et sa couleur moyenne : comme computeTrees, sans le hasard de chaque arbre,
// chaque biome selon son poids, sa forêt et sa densité. zones et ground : uv.x et uv.y du sommet (UnpackZones,
// UnpackGround) ; climate et geology : ceux du sol (PlanetClimate, Lithology et SoilDepth). Lue par le sol (couleur des
// forêts au loin, litière) et par l'herbe (pas de pré sous les arbres).
float PlanetForest(uint planetIndex, float3 planetPosition, float2 zones, float3 ground, float2 climate, float4 geology,
                   float distance, out float3 color)
{
    color = float3(0.0);
    const PlanetData planet = frame[0].planets[planetIndex];
    if (planet.forest.y <= 0.0) {
        return 0.0;
    }
    // Les sommets s'espacent avec la distance (quelques pixels à l'écran) : les taches de 150 m puis de 600 m
    // s'effacent avant de tomber entre deux sommets.
    const float2 blur = saturate(float2(distance / 3000.0, distance / 12000.0) - 1.0);
    const float noise = ForestNoise(normalize(planetPosition) * planet.shape.x, blur);
    const float3 zoneShares = ZoneShares(zones);
    const float altitude = (length(planetPosition) - planet.shape.x) / max(planet.shape.y, 1.0);
    const uint count = min(uint(planet.forest.x), MaxBiomes);
    float remaining = 1.0;
    float forest = 0.0;
    for (uint b = 0; b < count; ++b) {
        const Biome biome = frame[0].planets[planetIndex].biomes[b];
        const float weight = BiomeFit(biome, zoneShares, altitude, climate, geology) * remaining;
        remaining -= weight;
        const float amount = weight * ForestMask(noise, biome.zones.w + ReliefForest * ground.x + RiverForest * ground.z, blur)
                           * saturate(biome.humidity.z * 1.5) * (1.0 - ground.y);
        forest += amount;
        color += biome.color.rgb * amount;
    }
    color /= max(forest, 1.0e-6);
    return forest;
}

// Sommet d'une tuile de planète, glissé vers la forme parente selon sa distance : vertexPlanet, ou meshPlanet
// (shaders/PlanetMesh.slang) qui lit ses sommets lui-même.
PlanetVertexOutput PlanetVertex(uint draw, TileVertexData input)
{
    const float morph = PlanetMorph(draw, input.position);
    const float3 position = input.position + input.morphOffset * morph;
    PlanetVertexOutput output;
    output.base = ToPlanetSurface(Output(draw, position, lerp(input.normal, input.morphNormal, morph), float2(0.0)));
    output.planetPosition = draws[draw].rim.xyz + position;
    output.groundPosition = draws[draw].ground.xyz + position;
    const uint planetIndex = asuint(draws[draw].rim.w);
    const PlanetData planet = frame[0].planets[planetIndex];
    // Sol dans uv.y (PlanetTile.slang, Write ; UnpackGround) : les vallons plus humides, les crêtes plus sèches, les
    // berges des rivières humides et boisées, leur lit sans végétation.
    const float3 ground = UnpackGround(input.uv.y);
    const float wet = ground.x;
    output.riverBed = ground.y;
    output.climate = PlanetClimate(planet, output.planetPosition) + float2(0.0, ReliefHumidity * wet);
    const float3 zones = UnpackZones(input.uv.x);
    const float3 lithology = Lithology(normalize(output.planetPosition) * planet.shape.x, zones.y, zones.z);
    output.geology = float4(lithology, SoilDepth(wet, lithology));
    output.strata = StrataCoordinate(planet, draws[draw], position);
    output.forest = PlanetForest(planetIndex, output.planetPosition, zones.xy, ground, output.climate, output.geology,
                                 length(output.base.worldPosition), output.forestColor);
    return output;
}

[shader("vertex")]
PlanetVertexOutput vertexPlanet(PlanetVertexInput input, uint draw : SV_VulkanInstanceID)
{
    return PlanetVertex(draw, ReadTileVertex(draw, input));
}
