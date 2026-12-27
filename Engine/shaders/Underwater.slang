// Sous la mer (caméra sous la surface, à la hauteur de la vague qui passe, FrameData::waterUp) : ce que l'eau voile et absorbe. Morceau de
// Mesh.slang, inclus par lui seul : se sert de ses données de l'image.

// Vrai aussi quand la surface passe tout près de la caméra (OceanSurface::IsCrossing) : une partie de l'image est alors
// dans l'eau. Ce qui est sous la mer y est voilé, qu'on le voie de l'eau ou à travers la surface (presque opaque) ; aucun
// bord net, donc, là où le plan proche de la caméra coupe la vague.
bool CameraUnderwater()
{
    return frame[0].waterOptics.w > 0.0;
}

// Part du voile de l'eau : 1 sous l'eau, moins quand la caméra sort au-dessus de la surface.
float WaterVeil()
{
    return frame[0].waveOffsets[1].w;
}

// Distance (m) où la hauteur de la vague sur la caméra ne compte plus pour les autres points : à 1 m sous le niveau moyen
// et plus bas, et au-dessus de ce niveau, où un point un peu loin est presque toujours la plage.
static const float LocalWaveRange = 20.0;
static const float LocalWaveRangeDry = 3.0;

// Profondeur sous la mer d'un point relatif à la caméra (négative au-dessus). |c + p| - |c| = (2 c·p + p²) / (|c + p|
// + |c|) reste précis au mm à des milliers de km du centre, où length(c + p) en float ne garde que 0,5 m.
float WaterDepthAt(float3 worldPosition)
{
    const FrameData f = frame[0];
    const float3 c = f.waterUp.xyz * (f.waterOptics.w - f.waterUp.w);
    const float rise = (2.0 * dot(c, worldPosition) + dot(worldPosition, worldPosition)) / (length(c + worldPosition) + length(c));
    // waterUp.w compte la vague qui passe sur la caméra ; plus loin, le niveau moyen (waveOrigin : l'ancrage des vagues, à ce
    // niveau, sous la caméra), exact au rivage où les vagues meurent. Sinon, d'un creux, le fond près du bord passait pour
    // hors de l'eau : des bandes claires, sans voile. Et d'une crête, le bas de la plage pour sous l'eau : un trait sombre.
    const float wave = f.waveOrigin.w >= 0.0 ? f.waterUp.w - dot(f.waveOrigin.xyz, f.waterUp.xyz) : 0.0;
    const float meanDepth = f.waterUp.w - wave - rise;
    const float range = lerp(LocalWaveRangeDry, LocalWaveRange, saturate(meanDepth));
    return meanDepth + wave * saturate(1.0 - length(worldPosition) / range);
}

// Lumière du jour qui entre dans la mer au-dessus de la caméra : soleil (rougi par l'air) et ciel, comme l'eau vue de
// dessus (fragmentOcean).
float3 WaterSurfaceLight()
{
    const FrameData f = frame[0];
    const float3 up = f.waterUp.xyz;
    float3 sun = f.sunColor.rgb * saturate(dot(up, f.toSun.xyz));
    float3 sky = float3(f.waterColor.w);
    if (HasAtmosphere(f.atmosphere)) {
        const float3 surface = up * f.waterUp.w - f.atmosphere.center.xyz;
        sun *= AtmosphereSunTransmittance(f.atmosphere, surface, f.toSun.xyz);
        sky += AtmosphereAmbient(f.atmosphere, surface, up, f.toSun.xyz);
    }
    return sun + sky;
}

// Part de la lumière du jour qui descend jusqu'à un point sous la mer (1 au-dessus, ou caméra hors de l'eau). Selon la
// verticale, quelle que soit la hauteur du soleil ; les lampes de la scène, éclairées avec le reste, baissent aussi.
float3 WaterDaylight(float3 worldPosition)
{
    if (!CameraUnderwater()) {
        return float3(1.0);
    }
    return lerp(float3(1.0), exp(-frame[0].waterOptics.rgb * max(WaterDepthAt(worldPosition), 0.0)), WaterVeil());
}

// Ce que l'eau ajoute et laisse passer entre la caméra et un point sous la mer : absorption par canal selon la distance,
// et la lumière renvoyée par l'eau tout le long du trajet (sa couleur, éclairée par le jour descendu jusque-là). La
// somme exacte, et non le jour à la profondeur moyenne : l'eau près de la caméra reste éclairée quand le regard descend
// vers un fond profond (tout y devenait noir). Au loin, à l'horizontale, l'eau vue de dessus à cette profondeur.
float3 WaterTo(float3 worldPosition, out float3 transmittance)
{
    const FrameData f = frame[0];
    const float3 absorption = f.waterOptics.rgb;
    const float distance = length(worldPosition);
    transmittance = exp(-absorption * distance);
    const float cameraDepth = max(f.waterUp.w, 0.0); // négative : surface juste sous la caméra, vue des deux côtés
    // À chaque mètre du trajet s : le jour, éteint par la profondeur (cameraDepth + s x descente), puis par le retour (s).
    const float descent = (max(WaterDepthAt(worldPosition), 0.0) - cameraDepth) / max(distance, 1.0e-3); // -1 à 1
    const float3 path = max(absorption * (distance * (1.0 + descent)), 1.0e-4);
    return f.waterColor.rgb * WaterSurfaceLight() * exp(-absorption * cameraDepth) * (absorption * distance) * ((1.0 - exp(-path)) / path);
}
