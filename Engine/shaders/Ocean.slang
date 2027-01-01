// Surface de l'eau, mers, lacs et rivières (vertexOcean, fragmentOcean), posée sur les tuiles de planète. Morceau de
// Mesh.slang, inclus par lui seul : se sert de ses données de l'image et de son éclairage.

// Pour l'eau : sa profondeur (uv.x) au lieu de la normale, que fragmentOcean recalcule, et 1 sur un lac (uv.y).
struct OceanSurface
{
    float4 position : SV_Position;
    float3 worldPosition : POSITION; // relatif à la caméra
    float2 uv       : TEXCOORD;
    nointerpolation uint draw : DRAW; // dans draws
};

OceanSurface ToOceanSurface(VertexOutput full)
{
    OceanSurface surface;
    surface.position = full.position;
    surface.worldPosition = full.worldPosition;
    surface.uv = full.uv;
    surface.draw = full.draw;
    return surface;
}

// Ce que l'océan garde des tuiles de planète : ni normale, ni position du sol, ni climat, ni forêt, que fragmentOcean
// ne lit pas (des sorties inutilisées, signalées par la validation de Vulkan).
struct OceanVertexOutput
{
    OceanSurface base;
    float3 planetPosition : PLANET;
    float3 airTransmittance : AIR_TRANSMITTANCE;
    float3 airScattered : AIR_SCATTERED;
    // Le ciel de l'atmosphère que reflète une mer plate (sans les vaguelettes), et la part du ciel de l'espace qui le
    // traverse. Par sommet, comme l'air.
    float3 seaSky : SEA_SKY;
    float3 seaSkyThrough : SEA_SKY_THROUGH;
};

// Vagues de l'océan (FrameData::waveOrigin et suivants) : longueur de chaque cascade (Planetology::OceanCascadeLengths)
// et côté de ses textures (Planetology::OceanWaveSize).
static const float WaveLengths[3] = {250.0, 37.0, 7.3};
static const float WaveTexels = 256.0;
// Les vagues meurent sur les hauts-fonds : entières à partir de cette profondeur (m).
static const float WaveShoreDepth = 8.0;
// Hauteur des jupes de la mer (m), vers le bas vue de dessus, vers le haut vue d'en dessous.
static const float OceanSkirt = 3.0;
// Vue de l'espace : teinte du large, et fond (m) où finit le liseré clair des côtes.
static const float3 OrbitOpenWater = float3(0.6, 0.8, 1.5);
static const float OrbitShoreDepth = 60.0;

// La mer de cette tuile porte les vagues.
bool HasWaves(DrawData draw)
{
    return frame[0].waveOrigin.w == float(asuint(draw.rim.w));
}

// Coordonnées (m) dans le plan des vagues d'un point relatif à la caméra.
float2 WavePlane(float3 worldPosition)
{
    const FrameData f = frame[0];
    const float3 d = worldPosition - f.waveOrigin.xyz;
    return float2(dot(d, f.waveEast.xyz), dot(d, f.waveNorth.xyz));
}

float2 WaveUv(float2 plane, uint cascade)
{
    const FrameData f = frame[0];
    const float2 offset = cascade == 0 ? f.waveOffsets[0].xy : (cascade == 1 ? f.waveOffsets[0].zw : f.waveOffsets[1].xy);
    return plane / WaveLengths[cascade] + offset;
}

uint WaveCascadeCount()
{
    return uint(frame[0].waveOffsets[1].z);
}

// Déplacement de l'eau (x, hauteur, z du plan des vagues, en m) pour des sommets écartés de `spacing` m : chaque cascade
// lue au niveau de mip où ses ondes font au moins deux écarts (sans crénelage), effacée quand il ne lui reste presque rien.
float3 WaveDisplacementAt(float2 plane, float spacing)
{
    float3 sum = float3(0.0);
    for (uint c = 0; c < WaveCascadeCount(); ++c) {
        const float lod = log2(max(2.0 * spacing * WaveTexels / WaveLengths[c], 1.0));
        const float weight = saturate(7.0 - lod);
        if (weight <= 0.0) {
            continue;
        }
        const float2 uv = WaveUv(plane, c);
        const float3 d = c == 0 ? waveDisplacement0.SampleLevel(uv, lod).xyz
                                : (c == 1 ? waveDisplacement1.SampleLevel(uv, lod).xyz : waveDisplacement2.SampleLevel(uv, lod).xyz);
        sum += d * weight;
    }
    return sum;
}

// Pentes de la mer (d hauteur / dx, d hauteur / dz, d x / dx, d z / dz, sommées sur les cascades) et écume, au pixel :
// les dérivées de `plane` à l'écran choisissent le niveau de mip (filtrage anisotrope), hors de tout branchement.
float4 WaveSlopesAt(float2 plane, float2 planeDx, float2 planeDy, out float foam)
{
    float4 sum = float4(0.0);
    foam = 0.0;
    for (uint c = 0; c < WaveCascadeCount(); ++c) {
        const float2 uv = WaveUv(plane, c);
        const float2 dx = planeDx / WaveLengths[c];
        const float2 dy = planeDy / WaveLengths[c];
        if (c == 0) {
            sum += waveSlopes0.SampleGrad(uv, dx, dy);
            foam += waveDisplacement0.SampleGrad(uv, dx, dy).w;
        } else if (c == 1) {
            sum += waveSlopes1.SampleGrad(uv, dx, dy);
            foam += waveDisplacement1.SampleGrad(uv, dx, dy).w;
        } else {
            sum += waveSlopes2.SampleGrad(uv, dx, dy);
            foam += waveDisplacement2.SampleGrad(uv, dx, dy).w;
        }
    }
    foam = saturate(foam);
    return sum;
}

// Indice de réfraction de l'eau (de l'air vers l'eau).
static const float WaterIndex = 1.333;

// Part de la lumière renvoyée par la surface vue d'en dessous (Fresnel exact, non polarisé ; cosI : incidence côté eau).
// 1 au-delà de l'angle critique (48,6°) : réflexion totale, hors du cône de Snell.
float WaterToAirFresnel(float cosI)
{
    const float sinT2 = WaterIndex * WaterIndex * (1.0 - cosI * cosI);
    if (sinT2 >= 1.0) {
        return 1.0;
    }
    const float cosT = sqrt(1.0 - sinT2);
    const float rs = (WaterIndex * cosI - cosT) / (WaterIndex * cosI + cosT);
    const float rp = (cosI - WaterIndex * cosT) / (cosI + WaterIndex * cosT);
    return 0.5 * (rs * rs + rp * rp);
}

// Ce que l'eau lit des tuiles de planète : la position, le glissement et la surface d'un lac au-dessus du sommet
// (MorphVertex::lake, NoLakeDepth loin des lacs).
static const float NoLakeDepth = -1.0e4; // Planetology::NoLakeDepth
static const float ShoreDepth = -1.0;    // Planetology::ShoreDepth
// Sommets d'une tuile (Planetology::TileVertexCount) : la grille de TileSide x TileSide, puis les jupes.
static const uint TileGridVertices = 33 * 33;
static const uint TileAllVertices = TileGridVertices + 4 * 33;

// Eau : les tuiles de la planète posées sur la sphère du niveau de la mer ou sur la surface d'un lac (la plus haute
// des deux), le long de la verticale de chaque sommet, puis soulevées par les vagues de la mer près de la caméra.
// uv.x : profondeur de l'eau au sommet (négative sur la terre ferme, que le sol cache de toute façon) ; uv.y : 1 sur
// un lac.
[shader("vertex")]
OceanVertexOutput vertexOcean(PlanetVertexInput packed, uint vertexIndex : SV_VulkanVertexID,
                              uint drawIndex : SV_VulkanInstanceID)
{
    TileVertexData input = ReadTileVertex(drawIndex, packed);
    const DrawData draw = draws[drawIndex];
    const PlanetData planet = frame[0].planets[asuint(draw.rim.w)];
    // Jupe (les sommets d'une tuile commencent à un multiple de TileAllVertices dans sa page) : remontée au sol de son
    // bord, avec sa surface de lac (SkirtLake), pour que l'eau la pose exactement sur lui. Descendue, elle prenait la
    // profondeur de la jupe : opaque et soulevée par les vagues entières là où le bord ne l'est presque pas (eau peu
    // profonde), elle traçait un trait bleu foncé le long du bord de chaque tuile. Le ruban des rivières n'a pas de
    // jupe (tint.x nul).
    const bool skirt = vertexIndex % TileAllVertices >= TileGridVertices && draw.tint.x > 0.0;
    if (skirt) {
        input.position += normalize(draw.rim.xyz + input.position) * draw.tint.x;
        if (input.lake > NoLakeDepth * 0.5) {
            input.lake -= draw.tint.x;
            input.lake = abs(input.lake - ShoreDepth) < 0.01 ? ShoreDepth : input.lake; // l'arrondi du float
        }
    }
    const float morph = PlanetMorph(drawIndex, input.position);
    const float3 ground = input.position + input.morphOffset * morph;
    const float3 local = draw.rim.xyz + ground;
    const float3 up = normalize(local);
    // La mer (water.w : 0 sans mer) et un lac : sa surface est au-dessus du sommet sans glissement, qu'on retire. Loin
    // des lacs, la mer, ou sans mer juste sous le sol : entre un sommet d'un lac et un sommet sec, l'eau passe sous
    // le sol avant lui (la rive est sur des sommets du lac, à son niveau).
    // Depuis l'altitude du centre de la tuile (ground.w, en double sur le CPU) : |c + p| - |c| = (2 c·p + p²) / (|c + p|
    // + |c|). length(local) avance par pas de 6 cm à 600 km du centre : deux tuiles voisines n'arrondissaient pas pareil, et
    // leur eau n'était pas à la même hauteur au bord (un trait, le fond vu par la fente).
    const float3 c = draw.rim.xyz;
    const float rise = (2.0 * dot(c, ground) + dot(ground, ground)) / (length(local) + length(c));
    const float seaDepth = (planet.water.w - planet.shape.x) - (draw.ground.w + rise);
    const bool nearLake = input.lake > NoLakeDepth * 0.5;
    // Un sommet sec au bord de l'eau (ShoreDepth) garde l'eau juste sous son sol pendant qu'il glisse vers sa parente :
    // avec le niveau fixe des sommets mouillés, elle restait à la hauteur du sol fin au-dessus du sol plus bas de la
    // parente (nappes sur les tuiles lointaines, qui reculaient à l'approche).
    const float lakeDepth = !nearLake ? -2.0 : input.lake == ShoreDepth ? ShoreDepth : input.lake - dot(input.morphOffset * morph, up);
    // Une rivière garde son eau jusqu'à la mer : à l'embouchure, sa surface passe un peu sous celle de la mer, dont
    // l'eau, épaisse de moins de 2 m sur le lit, est presque transparente (le lit paraissait sec).
    const bool lake = nearLake && (lakeDepth > seaDepth || (lakeDepth > 0.0 && seaDepth < lakeDepth + 2.0));
    const float depth = lake || planet.water.w <= 0.0 ? lakeDepth : seaDepth;
    float3 position = ground + up * depth;
    if (HasWaves(draw) && !lake) {
        const FrameData f = frame[0];
        const float3 world = Transform(draw.world, position).xyz;
        const float fade = saturate(1.0 - length(world) / f.waveEast.w) * saturate(depth / WaveShoreDepth);
        if (fade > 0.0) {
            // normal[1].w : écart entre les sommets de la tuile, doublé en glissant vers sa parente.
            const float3 d = WaveDisplacementAt(WavePlane(world), draw.normal[1].w * (1.0 + morph)) * fade;
            // Le côté dans le repère de la planète (la matrice des normales d'une tuile est une rotation), la hauteur
            // le long de la verticale du sommet.
            const float3 side = f.waveEast.xyz * d.x + f.waveNorth.xyz * d.z;
            position += float3(dot(side, draw.normal[0].xyz), dot(side, draw.normal[1].xyz), dot(side, draw.normal[2].xyz)) + up * d.y;
        }
    }
    // Vue d'en dessous, la jupe monte au-dessus de la surface : elle bouche, comme celle du sol vue de dessus, les
    // fentes entre deux tuiles de finesse différente (vagues lues à un autre niveau de détail, coins en T), par
    // lesquelles le ciel passait en traits clairs. En miroir de la jupe du sol, elle se voit de dehors avec les faces
    // avant éliminées (transparentBack). Couchée sur la surface, elle ne gêne pas la vue de dessus.
    // Surface tout près de la caméra (params.material à 2) : couchée, ses deux faces sont dessinées et on la verrait.
    if (skirt && !lake && CameraUnderwater() && params.material != 2u) {
        position += up * min(draw.tint.x, OceanSkirt); // la hauteur d'une fente, pas un mur au-dessus des creux
    }
    // Vue de dessus, les jupes seules sont dessinées d'abord (MeshRenderer::DrawOcean, params.material à 1), descendues
    // sous la surface : les tuiles, dessinées ensuite, les recouvrent, sauf dans ces mêmes fentes, qui laissaient voir le
    // fond noir en traits et en points. Seulement là où l'eau est assez profonde pour les cacher tout à fait, et de la
    // hauteur d'une fente (les vagues) : des jupes entières couvriraient l'écran plusieurs fois.
    if (skirt && !lake && params.material == 1u) {
        position -= up * (min(draw.tint.x, OceanSkirt) * saturate((depth - 12.0) / 12.0));
    }
    OceanVertexOutput output;
    output.base = ToOceanSurface(Output(drawIndex, position, up, float2(depth, lake ? 1.0 : 0.0)));
    output.planetPosition = up * (lake ? length(local) + lakeDepth : planet.water.w);
    // Pour la face du dessus ; vue d'en dessous, OceanFromBelow voile elle-même.
    output.airScattered = AirOnlyTo(output.base.worldPosition, output.airTransmittance);
    output.seaSky = float3(0.0);
    output.seaSkyThrough = float3(1.0);
    const FrameData f = frame[0];
    if (HasAtmosphere(f.atmosphere)) {
        // Vu depuis l'eau : l'air devant le ciel de l'espace.
        const float3 worldUp = normalize(draw.normal[0].xyz * up.x + draw.normal[1].xyz * up.y + draw.normal[2].xyz * up.z);
        float3 reflected = reflect(normalize(output.base.worldPosition), worldUp);
        reflected = normalize(reflected + worldUp * max(0.02 - dot(reflected, worldUp), 0.0)); // pas sous l'horizon
        if (CameraUnderwater() && params.material != 2u) {
            // Vu d'en dessous : le ciel au-dessus, par la direction réfractée (la verticale hors du cône de Snell, où
            // la surface renvoie l'eau).
            const float3 refracted = refract(normalize(output.base.worldPosition), -worldUp, WaterIndex);
            reflected = dot(refracted, refracted) > 0.0 ? normalize(refracted + worldUp * max(0.02 - dot(refracted, worldUp), 0.0)) : worldUp;
        }
        output.seaSky = AtmosphereScatterFrom(f.atmosphere, atmosphereMultiple, output.base.worldPosition - f.atmosphere.center.xyz, reflected,
                                              1.0e9, f.toSun.xyz, f.sunColor.rgb, 6, 0.5, output.seaSkyThrough);
    }
    return output;
}

// Pente du bruit (gradient), pour les vaguelettes.
float3 WaveSlope(float3 x)
{
    const float e = 0.15;
    return float3(PlanetNoise(x + float3(e, 0, 0)) - PlanetNoise(x - float3(e, 0, 0)),
                  PlanetNoise(x + float3(0, e, 0)) - PlanetNoise(x - float3(0, e, 0)),
                  PlanetNoise(x + float3(0, 0, e)) - PlanetNoise(x - float3(0, 0, e))) / (2.0 * e);
}

// Surface de l'océan et des lacs : reflet du ciel et du soleil (de plus en plus fort en regardant de biais), couleur
// de l'eau au large ; là où elle est peu profonde, transparente (on voit le fond). Vaguelettes de près (pente d'un
// bruit qui glisse avec le temps), effacées au loin où elles scintilleraient ; plus douces sur un lac, sans houle.
// Eau : sa couleur (prémultipliée) et, avec le ray tracing, la part de la lumière du soleil à part du fond qu'elle
// laisse voir (mélangée elle aussi : 1 - alpha).
// Cibles numérotées à la main : slangc les range à la suite quand il en manque une (SV_Target2 devenait la 1, celle
// du mouvement), et le soleil du fond ou de la côte s'ajoutait par-dessus l'eau.
struct OceanOutput
{
    [[vk::location(0)]] float4 color : SV_Target0;
#ifdef FLUX_RAY_QUERY
    [[vk::location(2)]] float4 sun : SV_Target2;
#endif
};

// Surface de la mer vue d'en dessous (caméra sous l'eau), opaque : dans le cône de Snell (48,6° autour de la
// verticale), le ciel au-dessus par la direction réfractée, qui y resserre tout le ciel ; au-delà, réflexion totale :
// l'eau elle-même, de sa couleur. Ce qui est dans l'air au-dessus (vaisseaux) n'est pas vu à travers. L'eau entre la
// caméra et la surface voile le tout (WaterTo).
OceanOutput OceanFromBelow(OceanVertexOutput input, float3 normal, float3 worldUp, float foam)
{
    const OceanSurface v = input.base;
    const FrameData f = frame[0];
    const float3 view = normalize(v.worldPosition);
    const float reflectance = WaterToAirFresnel(saturate(dot(view, normal)));
    const float3 daylight = WaterSurfaceLight();
    float3 sky = float3(0.0);
    if (reflectance < 1.0) {
        float3 refracted = refract(view, -normal, WaterIndex);
        refracted = normalize(refracted + worldUp * max(0.02 - dot(refracted, worldUp), 0.0));
        sky = environmentMap.SampleLevel(refracted, 0.05 * f.environment.z).rgb * f.environment.x;
        if (HasAtmosphere(f.atmosphere)) {
            float3 seaSky = input.seaSky;
            float3 through = input.seaSkyThrough;
            if (params.material == 2u) {
                // Surface tout près de la caméra : les sommets portent le ciel de l'autre face.
                seaSky = AtmosphereScatterFrom(f.atmosphere, atmosphereMultiple, v.worldPosition - f.atmosphere.center.xyz, refracted,
                                               1.0e9, f.toSun.xyz, f.sunColor.rgb, 6, 0.5, through);
            }
            sky = seaSky + sky * through;
        }
        // Le soleil dans la fenêtre : une tache (le disque, élargi par les vaguelettes), rougie par l'air.
        float3 sun = f.sunColor.rgb * (pow(saturate(dot(refracted, f.toSun.xyz)), 2000.0) * 40.0);
        if (HasAtmosphere(f.atmosphere)) {
            sun *= AtmosphereSunTransmittance(f.atmosphere, v.worldPosition - f.atmosphere.center.xyz, f.toSun.xyz);
        }
        sky += sun;
    }
    const float3 mirrored = f.waterColor.rgb * daylight;
    const float3 lit = (sky * (1.0 - reflectance) + mirrored * reflectance) * (1.0 - foam) + 0.85 * foam * daylight;
    float3 transmittance;
    const float3 scattered = WaterTo(v.worldPosition, transmittance);
    OceanOutput output;
    output.color = float4(Radiance(lit * transmittance + scattered), 1.0);
#ifdef FLUX_RAY_QUERY
    output.sun = float4(0.0, 0.0, 0.0, 1.0);
#endif
    return output;
}

[shader("fragment")]
OceanOutput fragmentOcean(OceanVertexOutput input, bool frontFacing : SV_IsFrontFace)
{
    const OceanSurface v = input.base;
    shadowPixel = v.position.xy;
    traceSunHere = true; // mélangée à ce qui est dessous : pas de lumière du soleil à part
    const DrawData draw = draws[v.draw];
    const PlanetData planet = frame[0].planets[asuint(draw.rim.w)];
    const float depth = v.uv.x;
    if (depth <= 0.0) {
        discard;
    }
    const bool lake = v.uv.y > 0.5;
    const float3 local = input.planetPosition;
    const float3 up = normalize(local);
    const float distance = length(v.worldPosition);
    const float time = frame[0].cameraForward.w;
    const float3 worldUp = normalize(draw.normal[0].xyz * up.x + draw.normal[1].xyz * up.y + draw.normal[2].xyz * up.z);
    const FrameData f = frame[0];
    // Coordonnées des vagues et leurs dérivées à l'écran, avant tout branchement (elles en ont besoin).
    const float2 plane = WavePlane(v.worldPosition);
    const float2 planeDx = ddx(plane);
    const float2 planeDy = ddy(plane);
    float3 normal = worldUp;
    float foam = 0.0;
    // De loin, les vagues qu'on ne dessine plus élargissent le reflet du soleil.
    float roughness = lerp(0.06, 0.22, saturate(distance / 20000.0));
    if (HasWaves(draw) && !lake) {
        // Vagues de la simulation (OceanWavesGpu) : normale du déplacement (les crêtes pointues, dx / dx et dz / dz,
        // resserrent la surface et raidissent la pente), écume là où elles se replient.
        const float fade = saturate(1.0 - distance / f.waveNorth.w) * saturate(depth / WaveShoreDepth);
        if (fade > 0.0) {
            const float4 slopes = WaveSlopesAt(plane, planeDx, planeDy, foam) * fade;
            const float2 tilt = slopes.xy / max(1.0 + slopes.zw, 0.2);
            normal = normalize(worldUp - f.waveEast.xyz * tilt.x - f.waveNorth.xyz * tilt.y);
            foam *= fade;
        }
        roughness = lerp(0.04, 0.22, saturate(distance / f.waveNorth.w));
    } else {
        // Les autres mers et les lacs : vaguelettes de près, pente d'un bruit qui glisse avec le temps.
        const float waves = saturate(1.0 - distance / 2000.0) * (lake ? 0.5 : 1.0);
        if (waves > 0.0) {
            float3 slope = WaveSlope(local * (1.0 / 9.0) + float3(time * 0.21, 0.0, time * 0.13)) * 0.6
                         + WaveSlope(local * (1.0 / 2.3) + float3(-time * 0.37, time * 0.29, 0.0)) * 0.4;
            slope -= up * dot(slope, up);
            const float3 n = normalize(up - slope * (0.25 * waves));
            normal = normalize(draw.normal[0].xyz * n.x + draw.normal[1].xyz * n.y + draw.normal[2].xyz * n.z);
        }
    }
    // Bord de l'eau (mer, lacs, rivières) : une frange d'écume là où il reste moins de 30 cm d'eau, coupée par un bruit
    // qui glisse avec le temps ; sans elle, l'eau s'effaçait vers le bord (transparente à fond nul) sans limite visible.
    const float fringe = (1.0 - smoothstep(0.05, 0.3, depth))
                       * smoothstep(0.35, 0.6, PlanetNoise(local * (1.0 / 1.7) + float3(time * 0.15, 0.0, -time * 0.11)) + 0.25)
                       * saturate(1.5 - distance / 400.0);
    // Vue d'en dessous, pas de frange : blanche et serrée là où la surface rejoint le fond, elle traçait un trait clair entre
    // les deux tout le long du rivage.
    foam = frontFacing ? max(foam, 0.8 * fringe) : foam;
    // La face, et non la caméra : quand la surface passe tout près d'elle, les deux se dessinent (MeshRenderer::DrawOcean).
    if (!frontFacing) {
        return OceanFromBelow(input, normal, worldUp, foam);
    }
    Surface surface;
    surface.normal = normal;
    surface.toEye = normalize(-v.worldPosition);
    // La couleur de l'eau vient de dessous (plus bas), pas de sa surface ; l'écume, blanche et mate, est dessus.
    surface.diffuse = float3(0.85 * foam);
    surface.f0 = float3(0.02);
    surface.roughness = lerp(roughness, 0.7, foam);
    const float nv = saturate(dot(normal, surface.toEye));
    const float fresnel = 0.02 + 0.98 * pow(1.0 - nv, 5.0);

    // Soleil : reflet (ombres des objets, rougi par l'air) et lumière qui entre dans l'eau.
    const float sunFacing = dot(worldUp, f.toSun.xyz);
    float3 sunLight = f.sunColor.rgb
                    * (sunFacing > 0.0 ? SunVisibility(v.worldPosition, worldUp, sunFacing) * CloudShadow(v.worldPosition) : 0.0);
    // Ce qu'on voit en reflet : le ciel de l'atmosphère (depuis l'eau) devant le ciel de l'espace, sinon l'espace seul.
    float3 reflected = reflect(-surface.toEye, normal);
    reflected = normalize(reflected + worldUp * max(0.02 - dot(reflected, worldUp), 0.0)); // pas sous l'horizon
    float3 sky = environmentMap.SampleLevel(reflected, surface.roughness * f.environment.z).rgb * f.environment.x;
    float3 skyLight = float3(0.0);
    if (HasAtmosphere(f.atmosphere)) {
        const float3 center = v.worldPosition - f.atmosphere.center.xyz;
        sunLight *= AtmosphereSunTransmittance(f.atmosphere, center, f.toSun.xyz);
        sky = input.seaSky + sky * input.seaSkyThrough;
        skyLight = AtmosphereAmbient(f.atmosphere, center, worldUp, f.toSun.xyz);
    }
    // Sous la surface : la couleur de l'eau, claire près du bord et foncée au large (dégradé selon le fond), éclairée
    // par le soleil et le ciel.
    const float3 ambient = skyLight + f.environment.x * 0.05;
    // Vue de l'espace : le large plus bleu, et les hauts-fonds étirés en un liseré clair le long des côtes, que leurs
    // quelques mètres de fond rendaient invisible (bien moins d'un pixel).
    const float orbit = OrbitShare(planet) * planet.dry.w;
    const float3 open = planet.water.rgb * lerp(float3(1.0), OrbitOpenWater, orbit);
    const float3 shore = planet.shallowWater.rgb * lerp(1.0, 1.6, orbit);
    const float3 water = lerp(shore, open, 1.0 - exp(-depth / lerp(planet.shallowWater.w, max(planet.shallowWater.w, OrbitShoreDepth), saturate(orbit))));
    const float3 body = water * (sunLight * saturate(sunFacing) + ambient);
    const float3 lit = Shade(surface, f.toSun.xyz, sunLight) + (sky * fresnel + body * (1.0 - fresnel)) * (1.0 - foam)
                     + surface.diffuse * ambient + SceneLights(v.worldPosition, surface);

    // Opaque à partir de quelques mètres de fond, et sous l'écume ; le reflet compte d'autant plus qu'on regarde de
    // biais (Fresnel). L'eau douce (lacs, rivières) est plus trouble : un lit d'un mètre d'eau se voit (avec 4 m, le
    // sable du fond restait presque nu).
    const float alpha = saturate(max(max(1.0 - exp(-depth / (lake ? 1.0 : 4.0)), fresnel), foam));
    const float3 rim = PlanetRim(planet, worldUp, surface.toEye);
    OceanOutput output;
    output.color = float4(Radiance((lit * input.airTransmittance + input.airScattered + rim) * alpha), alpha); // prémultiplié
#ifdef FLUX_RAY_QUERY
    output.sun = float4(0.0, 0.0, 0.0, alpha); // son propre soleil est dans sa couleur (rayon lancé ici)
#endif
    return output;
}
