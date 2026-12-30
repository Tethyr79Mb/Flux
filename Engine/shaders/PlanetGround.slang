// Pixel du sol des planètes : son G-buffer, avec ses images (GroundCover.slang) ou sans. Morceau de Mesh.slang, inclus par
// lui seul.

// Sol des planètes : roche dans les pentes, plage en bas, neige en haut ou quand il gèle, ailleurs herbe, terre ou
// désert selon le climat, avec des taches à grande échelle (les zones ne suivent pas des lignes droites). Chaque
// matière est une image (GroundTextures) ; sans images, une couleur unie avec un grain de bruit de près (couleur et
// petit relief, effacés au loin où ils scintilleraient).

// Sol des planètes dans le G-buffer (GBufferStandard), éclairé ensuite par la passe d'éclairage ; immobile.
[shader("fragment")]
GBufferOutput fragmentPlanet(PlanetVertexOutput input)
{
    return PlanetGBuffer(input);
}

// Mesure (panneau Moteur, « Sol sans pixels ») : le sol dessiné avec un pixel presque gratuit, sans éclairage (sorte
// de matière 0). Le temps qui reste est celui des sommets et des triangles ; l'écart avec le vrai sol, celui des pixels
// et de leur éclairage. Chaque entrée est lue (pour un coût nul) : une sortie du programme de sommets que personne ne
// lit est signalée par la validation de Vulkan.
[shader("fragment")]
GBufferOutput fragmentPlanetGeometry(PlanetVertexOutput input)
{
    const float unused = dot(input.base.worldPosition + input.planetPosition + input.groundPosition, float3(1.0))
                       + input.climate.x + input.climate.y + input.strata + input.forest + dot(input.forestColor, float3(1.0))
                       + input.riverBed + float(input.base.draw);
    return GBufferUnlit(float3(0.25 + 0.25 * saturate(normalize(input.base.normal).y)) + unused * 1.0e-30);
}

// Une matière du sol à sa distance, teintée (planète, roche-mère, horizon de la terre, strates et fissures de la
// roche, herbe sèche).
GroundSample ShadeGroundLayer(PlanetData planet, uint layer, float3 p, float3 dpdx, float3 dpdy, float3 localNormal,
                              float3 blend, GroundUp vertical, float distance, float3 lithology, GroundCover cover, float moisture,
                              Strata strata, RockFracture fractures)
{
    GroundSample sample = SampleGroundScales(planet, layer, p, dpdx, dpdy, localNormal, blend, vertical, distance);
    if (planet.beach.z > 0.0) {
        // Sans zones (une lune) : l'image de roche en gris, la teinte seule donne la couleur (une image brune ne se
        // corrige pas en la multipliant).
        sample.color = float3(dot(sample.color, float3(0.2126, 0.7152, 0.0722)));
    }
    sample.color *= GroundTint(planet, layer) * PlanetLithologyTint(planet, lithology, layer);
    if (layer == GroundSoil) {
        sample.color *= SoilHorizonTint(cover, moisture);
    }
    if (layer == GroundRock) {
        const float shade = lerp(1.0, RockFractureShade, fractures.crack);
        sample.color *= strata.tint * shade;
        sample.occlusionRoughness.x *= shade;
        sample.occlusionRoughness.y += strata.roughness;
        // Le fond des fissures est bas : la neige, l'herbe ou la terre voisines s'y logent (GroundHeightBlend).
        sample.height *= 1.0 - fractures.crack;
    }
    if (layer == GroundCliff) {
        sample.color *= lerp(float3(1.0), strata.tint, CliffStrata);
        sample.occlusionRoughness.y += strata.roughness * CliffStrata;
    }
    if (layer == GroundLitter) {
        // Sous-bois plus sombre que son image (claire et rosée) : vu d'en haut, il se découpait en plaques pâles.
        sample.color *= LitterTint;
    }
    if (layer == GroundGrass) {
        // L'herbe jaunit et roussit dans le froid (toundra) et par taches sèches.
        sample.color *= GrassDryTint(cover, 0.0);
    }
    return sample;
}

GBufferOutput PlanetGBuffer(PlanetVertexOutput input)
{
    const PlanetSurface v = input.base;
    const DrawData draw = draws[v.draw];
    const PlanetData planet = frame[0].planets[asuint(draw.rim.w)];
    const float3 local = input.planetPosition;
    const float3 up = normalize(local);
    const float altitude = length(local) - planet.shape.x;
    // Fond sous plus de 30 m d'eau : l'eau le cache (opaque à 0,1 % près), inutile de lire ses matières ni de
    // l'éclairer. Sauf caméra sous l'eau ou à fleur d'eau (waterOptics.w, OceanSurface) : de dessous, il se voit.
    if (length(local) < planet.water.w - 30.0 && frame[0].waterOptics.w <= 0.0) {
        return GBufferUnlit(float3(0.0));
    }
    float3 normal = normalize(v.normal);
    // Pente : la normale ramenée dans le repère de la planète (colonnes de sa rotation), contre la verticale.
    const float3 localNormal = float3(dot(normal, draw.normal[0].xyz), dot(normal, draw.normal[1].xyz), dot(normal, draw.normal[2].xyz));
    const float flatness = dot(localNormal, up);

    const float distance = length(v.worldPosition);
    GroundCover cover = GetGroundCover(planet, local, flatness, altitude, float3(input.climate, input.geology.w), input.riverBed,
                                       input.forest, distance);
    const float cliff = CliffShare(input.geology.xyz, flatness, cover);
    BareCliff(cover, cliff);
    const float macro = cover.macro;
    const float rock = cover.rock;
    const float beach = cover.beach;
    const float temperature = cover.temperature;
    const float grassy = cover.grassy;
    const float desert = cover.desert;
    const float patches = cover.patches;
    const float foot = cover.foot;
    const float snow = cover.snow;
    const float relief = max(planet.shape.y, 1.0);
    const Strata strata = RockStrata(planet, input.strata, input.geology.xyz, local, distance);
    // Altitude précise : celle du centre de la tuile plus le décalage du point (planetPosition ne l'est qu'à 6 cm près).
    const float preciseAltitude = draw.ground.w + dot(input.groundPosition - draw.ground.xyz, up);
    // La falaise a ses fissures dans son image : les calculées s'effacent.
    const RockFracture fractures = RockFractures(planet, up, input.groundPosition, preciseAltitude, distance,
                                                 length(fwidth(v.worldPosition)), rock * (1.0 - snow) * (1.0 - cliff));

    Surface surface;
    surface.toEye = normalize(-v.worldPosition);
    surface.f0 = float3(0.04);
    float occlusion = 1.0;
    float3 grassPattern = float3(-1.0); // couleur de l'image d'herbe en ce point (négative : pas lue)
    if (planet.climate.w > 0.0) {
        float weights[GroundLayers] = { 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
        CoverGround(weights, GroundGrass, grassy * (1.0 - patches));
        CoverGround(weights, GroundDry, cover.dry);
        CoverGround(weights, GroundSand, max(desert, beach));
        CoverGround(weights, GroundLitter, cover.litter);
        CoverGround(weights, GroundSoil, foot);
        // Sans zones (une lune), la roche partout est l'image de la lune.
        CoverGround(weights, planet.beach.z > 0.0 ? GroundMoon : GroundRock, rock);
        weights[GroundCliff] = weights[GroundRock] * cliff;
        weights[GroundRock] *= 1.0 - cliff;
        CoverGround(weights, GroundScree, cover.scree);
        CoverGround(weights, GroundSnow, snow);
        // Projections : pesées par l'orientation (puissance 4 : transitions courtes), deux au plus (la plus faible
        // est retirée des autres, comme les sommets du pavage), sans celles de profil.
        float3 blend = pow(abs(localNormal), float3(4.0));
        blend = max(blend - min(blend.x, min(blend.y, blend.z)), 0.0) + 1.0e-6;
        blend /= blend.x + blend.y + blend.z;
        blend = saturate((blend - 0.05) / 0.95);
        blend /= blend.x + blend.y + blend.z;
        const float3 p = input.groundPosition;
        const float3 dpdx = ddx(p);
        const float3 dpdy = ddy(p);
        GroundUp vertical;
        vertical.up = up;
        vertical.altitude = preciseAltitude;
        vertical.bed = planet.strata.x > 0.0 ? input.strata * planet.strata.y : preciseAltitude;
        // Les deux matières les plus présentes seulement, moins la troisième : elle passe devant la deuxième sans
        // saut, et un pixel lit deux matières au plus au lieu de cinq.
        // Poids gardés à part du tableau : pas d'accès au tableau par un indice variable (mémoire lente du GPU).
        uint first = 0;
        uint second = 1;
        float firstWeight = weights[0];
        float secondWeight = weights[1];
        if (secondWeight > firstWeight) {
            first = 1;
            second = 0;
            firstWeight = weights[1];
            secondWeight = weights[0];
        }
        float third = 0.0;
        [unroll]
        for (uint layer = 2; layer < GroundLayers; ++layer) {
            const float weight = weights[layer];
            if (weight > firstWeight) {
                third = secondWeight;
                second = first;
                secondWeight = firstWeight;
                first = layer;
                firstWeight = weight;
            } else if (weight > secondWeight) {
                third = secondWeight;
                second = layer;
                secondWeight = weight;
            } else {
                third = max(third, weight);
            }
        }
        // Les deux matières lues, puis la part de la deuxième corrigée par leurs hauteurs (GroundHeightBlend).
        const float firstShare = max(firstWeight - third, 1.0e-3); // la première toujours (trois à égalité)
        const float secondShare = secondWeight - third;
        const bool readSecond = secondShare > GroundMinimumWeight;
        GroundSample firstSample = ShadeGroundLayer(planet, first, p, dpdx, dpdy, localNormal, blend, vertical, distance, input.geology.xyz,
                                                    cover, input.climate.y, strata, fractures);
        if (first == GroundGrass) {
            grassPattern = firstSample.color;
        }
        if (readSecond) {
            const GroundSample secondSample = ShadeGroundLayer(planet, second, p, dpdx, dpdy, localNormal, blend, vertical, distance,
                                                               input.geology.xyz, cover, input.climate.y, strata, fractures);
            if (second == GroundGrass) {
                grassPattern = secondSample.color;
            }
            const float t = GroundHeightBlend(secondShare / (firstShare + secondShare), secondSample.height - firstSample.height);
            firstSample = LerpGround(firstSample, secondSample, t);
        }
        float3 color = firstSample.color;
        float3 groundNormal = firstSample.normal;
        const float2 occlusionRoughness = firstSample.occlusionRoughness;
        // Taches de 20 à 400 m plus ou moins claires : la répétition des images se voit moins.
        color *= 0.9 + macro * 0.4;
        groundNormal = normalize(groundNormal);
        // Retour du repère de la planète au monde (colonnes de sa rotation).
        normal = normalize(draw.normal[0].xyz * groundNormal.x + draw.normal[1].xyz * groundNormal.y + draw.normal[2].xyz * groundNormal.z);
        // Les bancs durs en saillie et les fissures en creux, là où la roche se voit (sa part, sous la neige). Toujours
        // appelée : ses dérivées à l'écran veulent tous les pixels voisins dans la même branche. La normale penchée est
        // ensuite mêlée selon la part de roche, au lieu de multiplier la hauteur par elle : sinon le bord de la roche
        // (déchiqueté au mètre près) devenait une falaise de la hauteur des bancs, en facettes et marches sombres.
        const float3 rockNormal = BumpNormal(normal, v.worldPosition, strata.bump - fractures.depth);
        normal = normalize(lerp(normal, rockNormal, rock * (1.0 - snow)));
        surface.diffuse = color * params.color.rgb;
        surface.roughness = saturate(occlusionRoughness.y);
        occlusion = occlusionRoughness.x;
    } else {
        surface.diffuse = UntexturedGround(v, planet, local, normal, distance, macro, rock, beach, grassy, desert, patches,
                                           temperature, foot, cover.scree, cover.litter, cover.dry, snow, input.geology.xyz, strata,
                                           SoilHorizonTint(cover, input.climate.y), surface.roughness);
    }
    // Sous l'herbe en brins (Grass.slang, avec la végétation) : la couleur moyenne du pré, la même de près et au loin (pas
    // de limite là où les brins s'arrêtent), avec le motif de l'image d'herbe s'il y en a.
    if (planet.forest.y > 0.0) {
        // Face au soleil, on voit les brins par leur côté à l'ombre : le pré est plus sombre que de dos. Au loin, on ne voit
        // plus que leurs pointes claires : il s'éclaircit.
        const float againstSun = saturate(dot(surface.toEye, -frame[0].toSun.xyz));
        const float3 meadow = GrassBaseColor(planet) * GrassDryTint(cover, 0.0) * (0.9 + macro * 0.4)
                            * GrassMeadowShade * lerp(1.0, 0.6, againstSun) * lerp(1.0, 1.3, smoothstep(20.0, 150.0, distance))
                            * (planet.climate.w > 0.0 ? params.color.rgb : float3(1.0));
        const float meadowShare = saturate(GrassShare(cover) * 1.5);
        float3 underGrass = meadow;
        if (grassPattern.x >= 0.0) {
            // La couleur du pré à toute distance, avec le motif de l'image d'herbe (sa clarté rapportée à sa moyenne).
            // De près, une terre brune (image de terre) sous les brins faisait un anneau marron autour de la caméra,
            // vert au-delà de 20 à 50 m : il suivait la caméra et disparaissait en prenant de l'altitude.
            // Le motif de l'herbe seule, pas du sol déjà mêlé : la terre, plus sombre, cernait chaque tache d'un trait noir.
            const float3 grassAverage = GrassBaseColor(planet) * GrassDryTint(cover, 0.0);
            const float3 luma = float3(0.2126, 0.7152, 0.0722);
            underGrass *= clamp(dot(grassPattern, luma) / max(dot(grassAverage, luma), 1.0e-4), 0.25, 2.5);
        }
        // Sous une pelouse instanciée (LawnPlanet.slang) : l'ombre entre les touffes, puis leur dessin où elles se raréfient.
        if (planet.shape.w > 0.0) {
            underGrass *= LawnGroundTint(planet.shape.w, input.groundPosition, up, distance);
        }
        surface.diffuse = lerp(surface.diffuse, underGrass, meadowShare);
        // Ni reflet ni lustre : à contre-jour, le reflet rasant du sol faisait une bande claire entre les brins
        // et au-delà de leur portée.
        surface.f0 = lerp(surface.f0, float3(0.01), meadowShare);
        surface.roughness = lerp(surface.roughness, 1.0, meadowShare);
    }
    surface.diffuse *= GroundMacroTint(planet, local, macro, distance);
    // Bord de l'eau mouillé : plus sombre et plus lisse sur quelques mètres de part et d'autre de la ligne d'eau des
    // rivières (riverBed de 0,1 à 0,8, ErosionMap RiverProfile) et sur 1,5 m au-dessus de la mer (water.w : son rayon).
    const float aboveSea = planet.water.w > 0.0 ? length(local) - planet.water.w : 1.0e6;
    const float soaked = max(smoothstep(0.1, 0.3, input.riverBed) * (1.0 - smoothstep(0.6, 0.8, input.riverBed)),
                             1.0 - smoothstep(0.3, 1.5, aboveSea));
    surface.diffuse *= 1.0 - 0.35 * soaked;
    surface.roughness = lerp(surface.roughness, 0.45, soaked);
    // Forêts au loin : la cime des arbres de la moitié de leur portée, où elle comble les trous entre les imposteurs, à
    // la portée, où ils s'arrêtent, et au-delà. Mêmes limites que computeTrees : pente, plage, neige, roche.
    if (planet.forest.y > 0.0 && input.forest > 0.0) {
        // Comme le semis (TreeJob::shape.z) : sous la neige et sous l'étage rocheux.
        const float treeLine = min(planet.shape.z - 0.1 * relief, planet.rocks.x);
        const float canopy = input.forest * smoothstep(planet.forest.w, planet.forest.w * 2.0, distance)
                           * smoothstep(planet.forest.z - 0.03, planet.forest.z + 0.03, flatness)
                           * smoothstep(treeLine, treeLine - 0.02 * relief, altitude) * (1.0 - beach) * (1.0 - snow) * (1.0 - rock)
                           * (1.0 - cover.scree);
        surface.diffuse = lerp(surface.diffuse, input.forestColor, canopy);
        surface.roughness = lerp(surface.roughness, 0.8, canopy);
    }
    // Contour d'une planète sans air (PlanetRim) en lumière propre : la passe d'éclairage la voile de l'air, qui n'y est pas.
    const float3 worldUp = normalize(draw.normal[0].xyz * up.x + draw.normal[1].xyz * up.y + draw.normal[2].xyz * up.z);
    const float3 rim = PlanetRim(planet, worldUp, surface.toEye);
    // Que des non-métaux : la couleur de base est la diffuse, le reflet de face (1 % sous le pré) rangé à part.
    return GBufferResult(rim, float2(0.0), surface.diffuse, GBufferStandard, normal, normalize(v.normal),
                         float4(0.0, surface.roughness, occlusion, surface.f0.x / GBufferSpecular));
}

// Sol sans images : couleurs unies de la planète, avec un grain de bruit de près (`fine`, aussi pour le petit relief).
// Sans dérivées à l'écran : sert aussi aux rayons des reflets (RayGroundSurface).
float3 UntexturedGroundColor(PlanetData planet, float3 local, float distance, float macro, float rock, float beach, float grassy,
                             float desert, float patches, float temperature, float foot, float scree, float litter, float dryGround,
                             float snow, float3 lithology, Strata strata, float3 horizonTint, out float roughness, out float fine)
{
    const float near = saturate(1.0 - distance / 120.0);
    fine = PlanetNoise(local * (1.0 / 3.1)) * 0.55 + PlanetNoise(local * (1.0 / 0.93)) * 0.3 * near
         + PlanetNoise(local * (1.0 / 0.29)) * 0.15 * saturate(1.0 - distance / 30.0) - 0.5;
    const float dry = saturate(macro * 1.6 + 0.5);
    float3 grassColor = planet.grass.rgb * lerp(float3(0.8, 0.85, 0.9), float3(1.35, 1.2, 0.85), dry);
    grassColor = lerp(grassColor, planet.soil.rgb * float3(1.6, 1.45, 1.1), smoothstep(6.0, -4.0, temperature) * 0.7);
    const float4 soil = planet.soil * float4(LithologyTint(lithology, GroundSoil) * horizonTint, 1.0);
    float4 ground = soil * float4(float3(0.9 + macro * 0.4), 1.0);
    ground = lerp(ground, float4(grassColor, planet.grass.w), grassy * (1.0 - patches));
    // Terre sèche : la terre plus claire et plus grise (poussière) ; litière : la terre plus sombre et plus rousse.
    ground = lerp(ground, planet.soil * float4(LithologyTint(lithology, GroundDry) * float3(1.5, 1.42, 1.32), 1.0), dryGround);
    ground = lerp(ground, planet.sand * float4(LithologyTint(lithology, GroundSand), 1.0), max(desert, beach));
    ground = lerp(ground, planet.soil * float4(0.85, 0.7, 0.55, 1.0), litter);
    ground = lerp(ground, soil, foot);
    ground = lerp(ground, planet.rock * float4(PlanetLithologyTint(planet, lithology, GroundRock) * strata.tint * (0.85 + macro * 0.5), 1.0), rock);
    // Éboulis : la couleur de la roche sans ses strates, un peu plus claire (cailloux cassés, poussière).
    ground = lerp(ground, planet.rock * float4(PlanetLithologyTint(planet, lithology, GroundScree) * (0.95 + macro * 0.5), 1.0), scree);
    ground = lerp(ground, planet.snow, snow);
    roughness = saturate(ground.w + strata.roughness * rock);
    return ground.rgb * (1.0 + fine * lerp(0.3, 0.5, rock) * saturate(1.0 - distance / 400.0));
}

// Sol sans images, avec son petit relief. Renvoie la couleur diffuse ; `normal` reçoit le petit relief.
float3 UntexturedGround(PlanetSurface v, PlanetData planet, float3 local, inout float3 normal, float distance, float macro,
                        float rock, float beach, float grassy, float desert, float patches, float temperature, float foot,
                        float scree, float litter, float dryGround, float snow, float3 lithology, Strata strata, float3 horizonTint,
                        out float roughness)
{
    float fine;
    const float3 color = UntexturedGroundColor(planet, local, distance, macro, rock, beach, grassy, desert, patches, temperature,
                                               foot, scree, litter, dryGround, snow, lithology, strata, horizonTint, roughness, fine);
    // Petit relief (bosses, cailloux) par les dérivées à l'écran du grain, plus marqué dans la roche.
    const float bump = fine * lerp(0.04, 0.12, rock) * (1.0 - snow * 0.7) * saturate(1.0 - distance / 200.0);
    // Les bancs mêlés selon la part de roche, sans multiplier leur hauteur par elle (voir PlanetGBuffer).
    const float3 rockNormal = BumpNormal(normal, v.worldPosition, bump + strata.bump);
    normal = normalize(lerp(BumpNormal(normal, v.worldPosition, bump), rockNormal, rock * (1.0 - snow)));
    return color * params.color.rgb;
}
