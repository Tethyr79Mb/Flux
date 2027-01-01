// Éclairage différé (LightingRenderer), en compute, entre la passe « G-buffer » et celle de la scène : modèles opaques,
// arbres (de près et imposteurs), herbe et sol des planètes. Chaque pixel écrit (GBufferBase.a, la sorte de matière,
// non nulle) est éclairé par le même code que le rendu direct (LightSurface de Mesh.slang) : sa position retrouvée
// depuis la profondeur (reverse-Z infini, caméra à l'origine), sa surface lue dans le G-buffer. L'air, l'ombre des
// nuages et les volumes intérieurs y sont calculés une fois par pixel visible. La lumière propre (émissif, contour),
// écrite par la passe « G-buffer » dans l'image de la scène, y est reprise : elle traverse l'air comme le reste. Avec
// le ray tracing (LightingRays.slang), la lumière directe du soleil est écrite à part, comme le font les programmes de
// pixel (SceneResult), pour RayShadows.slang.
// Fichier à part de Mesh.slang : le groupe 3 y est déjà pris par les pages de géométrie des modules qui l'incluent
// (ModelMesh, PlanetMesh, Grass, Clouds).

#include "Mesh.slang"

// Groupe 3 : textures du graphe de rendu, à la taille de rendu (LightingRenderer::Bind).
[[vk::binding(0, 3)]] Sampler2D lightingDepth;
[[vk::binding(1, 3)]] Sampler2D gbufferBase;    // rgb : couleur de base ; a : sorte de matière (GBufferStandard, 0 : rien)
[[vk::binding(2, 3)]] Sampler2D gbufferNormals; // xy : normale de la carte ; zw : de la face (octaédriques, EncodeOctahedron)
[[vk::binding(3, 3)]] Sampler2D gbufferSurface; // selon la sorte de matière (GBufferStandard…, Mesh.slang)
[[vk::binding(4, 3)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> lightingColor; // émissif et contour lus, puis tout
// Occlusion ambiante (AmbientOcclusion.slang) : x, part de la lumière ambiante qui arrive ; y, distance devant la caméra.
// Lue si params.color.y (pas entre deux pixels calculés : 1 ou 2) n'est pas nul.
[[vk::binding(6, 3)]] Sampler2D ambientOcclusion;
// Ombres de contact du soleil (ContactShadows.slang) : la part du soleil qui arrive. Lue si params.color.z n'est pas nul.
[[vk::binding(7, 3)]] Sampler2D contactShadows;
#ifdef FLUX_RAY_QUERY
[[vk::binding(5, 3)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> lightingSun;
// Reflets en rayons (RayReflectionRenderer) : rgb, la lumière du rayon de ce pixel (pré-exposée, Radiance) ; a, la
// distance du point touché (MaxTracedReflection s'il est manqué).
[[vk::binding(8, 3)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> reflectionRays;
// rgb : ce qui multiplie le reflet lissé avant de l'ajouter à l'image (Fresnel, occlusion, part des rayons face à la
// sonde, air) ; a : rugosité, -1 sans reflet en rayon.
[[vk::binding(9, 3)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> reflectionWeight;
// Mouvement propre des objets (Motion dans Mesh.slang), écrit par la passe « G-buffer », texel par texel.
[[vk::binding(16, 3)]] Sampler2D reflectionMotion;
#endif

static const uint LightingGroupSize = 8; // LightingRenderer.cpp

// Occlusion ambiante de l'écran au pixel (1 sans elle). Demi-résolution : les quatre pixels calculés voisins, pondérés
// comme un filtrage bilinéaire et par l'écart de distance (le fond derrière un poteau ne l'assombrit pas).
float ScreenOcclusion(int2 pixel, float viewDepth)
{
    const uint stride = uint(params.color.y);
    if (stride == 0u) {
        return 1.0;
    }
    if (stride == 1u) {
        return ambientOcclusion.Load(int3(pixel, 0)).x;
    }
    uint2 size;
    ambientOcclusion.GetDimensions(size.x, size.y);
    const int2 last = int2((size + stride - 1u) / stride) - 1;
    // Le pixel calculé i est le pixel 2i de la taille de rendu.
    const float2 position = float2(pixel) / float(stride);
    const int2 corner = int2(floor(position));
    const float2 f = position - float2(corner);
    float sum = 0.0;
    float total = 0.0;
    for (int i = 0; i < 4; ++i) {
        const int2 offset = int2(i & 1, i >> 1);
        const float2 tap = ambientOcclusion.Load(int3(clamp(corner + offset, int2(0), last), 0)).xy;
        const float2 axis = lerp(1.0 - f, f, float2(offset));
        const float bilinear = axis.x * axis.y;
        const float weight = bilinear * (saturate(1.0 - abs(tap.y - viewDepth) / (0.05 * viewDepth)) + 1.0e-3);
        sum += tap.x * weight;
        total += weight;
    }
    return total > 0.0 ? sum / total : 1.0;
}

// Les surfaces claires renvoient entre elles une partie de la lumière que l'occlusion retire : un coin blanc s'assombrit
// moins qu'un coin noir (Jimenez et al. 2016, ajusté sur des rendus de référence ; albédo en luminance).
float MultiBounce(float visibility, float albedo)
{
    const float a = 2.0404 * albedo - 0.3324;
    const float b = -4.7951 * albedo + 0.6417;
    const float c = 2.7552 * albedo + 0.6903;
    return saturate(max(visibility, ((visibility * a + b) * visibility + c) * visibility));
}

// Part des reflets de l'environnement gardée sous une occlusion `visibility` (Lagarde et de Rousiers 2014) : un reflet
// lisse vu de face passe encore, un reflet rugueux s'éteint comme le diffus.
float SpecularOcclusion(float nv, float visibility, float roughness)
{
    return saturate(pow(nv + visibility, exp2(-16.0 * roughness - 1.0)) - 1.0 + visibility);
}

// Vue de débogage (params.cascade, GBufferView) : une donnée du G-buffer telle quelle, à la place de la lumière.
float3 GBufferDebug(uint view, float3 base, float3 normal, float4 surface)
{
    if (view == 1) {
        return base;
    }
    if (view == 2) {
        return normal * 0.5 + 0.5;
    }
    return surface.xyz;
}

// Part du soleil gardée côté à contre-jour d'un imposteur, malgré son ombre sur lui-même (computeLighting).
static const float ImpostorBacklitLeak = 0.5;

#ifdef FLUX_RAY_QUERY
// Reflets en rayons (FrameData::shadowOptions.w) des surfaces jusqu'à TracedReflectionRoughness : un rayon par pixel
// dans une direction tirée dans le lobe GGX (ReflectionSample), dans la structure des ombres (modèles fixes opaques).
// Le point touché est éclairé comme un pixel (soleil et son ombre, ciel ou sonde, volumes intérieurs, lampes) ;
// manqué, le ciel (ou le volume intérieur) filtré à la rugosité, sans la sonde, dont l'image figée ne vaut que vue de
// son centre. Le rayon de chaque pixel est bruité dès que la surface n'est plus un miroir : RayReflectionRenderer le
// lisse (voisins puis images précédentes) avant de l'ajouter à l'image. Fondu vers la sonde de TracedReflectionFade à
// TracedReflectionRoughness : plus rugueux, le reflet est trop flou pour qu'un rayon y apporte quelque chose.
// Pas encore dans les rayons : le sol des planètes, les arbres, l'herbe, l'eau, les transparents, les personnages.
static const float TracedReflectionFade = 0.45;
static const float TracedReflectionRoughness = 0.6;
static const float MaxTracedReflection = 5000.0;
// Au-delà de cette rugosité, un pixel sur quatre tire son rayon (chacun son tour) là où l'historique existe : le reflet est
// flou, le lissage prend les rayons des voisins. Un rayon par pixel partout, et quatre sur une surface neuve, coûtaient
// jusqu'à 47 ms sur la RX 7700 XT près de la Bulwark, toute en métal (journal de Bruno, 2026-12-30).
static const float SparseReflectionRoughness = 0.15;
// Pixel sans rayon à cette image (reflectionRays.a) : le lissage le saute.
static const float NoReflectionRay = -1.0;

// Pixel qui tire son rayon à cette image, dans le carré de quatre où est `pixel` : chacun son tour, en croix.
uint2 SparseReflectionPixel(uint2 pixel, uint frameNumber)
{
    static const uint2 order[4] = {uint2(0u, 0u), uint2(1u, 1u), uint2(1u, 0u), uint2(0u, 1u)};
    return (pixel & ~1u) + order[frameNumber & 3u];
}

uint64_t RayAddress(uint2 address)
{
    return (uint64_t(address.y) << 32) | uint64_t(address.x);
}

float3 RayVertexPosition(float* vertices, uint i)
{
    return float3(vertices[i * 8u], vertices[i * 8u + 1u], vertices[i * 8u + 2u]);
}

float3 RayVertexNormal(float* vertices, uint i)
{
    return float3(vertices[i * 8u + 3u], vertices[i * 8u + 4u], vertices[i * 8u + 5u]);
}

float2 RayVertexUv(float* vertices, uint i)
{
    return float2(vertices[i * 8u + 6u], vertices[i * 8u + 7u]);
}

// Matériau du triangle dont le premier indice est `index` : la primitive qui le contient. Les primitives d'un modèle
// se suivent dans ses indices (PrepareModel) : recherche par moitiés.
uint RayMaterial(RayModelData model, uint index)
{
    uint low = 0u;
    uint high = model.primitiveCount;
    while (high - low > 1u) {
        const uint middle = (low + high) / 2u;
        if (rayParts[model.firstPrimitive + middle].x <= index) {
            low = middle;
        } else {
            high = middle;
        }
    }
    const uint4 part = rayParts[model.firstPrimitive + low];
    return index - part.x < part.y ? part.z : 0u;
}

// Image d'un matériau lue au point touché : niveau de mip selon la largeur du cône du rayon à cette distance
// (Akenine-Möller et al. 2019, « cône de rayon ») rapportée à la taille d'un texel sur le triangle.
float4 SampleRayImage(uint image, float2 uv, float footprint)
{
    uint width;
    uint height;
    materialImages[NonUniformResourceIndex(image)].GetDimensions(width, height);
    const float lod = log2(max(footprint * float(max(width, height)), 1.0e-6));
    return materialImages[NonUniformResourceIndex(image)].SampleLevel(uv, max(lod, 0.0));
}

// Lumière renvoyée par le point touché vers l'origine du rayon, comme LightSurface pour un pixel (sans l'air entre
// les deux : quelques mètres, le plus souvent).
float3 ShadeRayHit(Surface s, float3 position, float3 geometryNormal, float3 emissive)
{
    const FrameData f = frame[0];
    const float3 toSun = f.toSun.xyz;
    const float sunFacing = dot(geometryNormal, toSun);
    float sun = 0.0;
    if (sunFacing > 0.0) {
        traceSunHere = true; // ombre en rayon si les ombres le sont (shadowOptions.z), sinon les cartes
        sun = SunVisibility(position, geometryNormal, sunFacing) * CloudShadow(position);
        traceSunHere = false;
    }
    float3 interiorLight;
    const float inside = InteriorAt(position, interiorLight);
    float3 sunColor = f.sunColor.rgb;
    float skyScale = 1.0;
    float3 skyLit = float3(0.0);
    if (HasAtmosphere(f.atmosphere)) {
        const float3 local = position - f.atmosphere.center.xyz;
        skyScale = AtmosphereNightSky(f.atmosphere, local, toSun);
        sunColor *= AtmosphereSunTransmittance(f.atmosphere, local, toSun);
        skyLit = (s.diffuse + s.f0 * (1.0 - s.roughness)) * AtmosphereAmbient(f.atmosphere, local, s.normal, toSun)
               * (Pi * (1.0 - inside));
    }
    return Shade(s, toSun, sunColor * sun) + Ambient(s, position, 1.0, inside, interiorLight, skyScale) + skyLit
         + SceneLights(position, s) + emissive;
}

// Deux nombres dans [0, 1[ propres au pixel et à l'image, pour tirer la direction du rayon : bruit à gradient
// entrelacé (Jimenez 2014) décalé à chaque image, bien réparti entre voisins (proche d'un bruit bleu). Le hasard pur
// d'avant laissait des paquets de pixels voisins viser la même direction : grain plus gros, plus dur à lisser. Les deux
// nombres doivent rester indépendants (x et y échangés, pas différents par image) : liés, tout le sol visait la même part
// du reflet à chaque image, et clignotait.
float ReflectionGradientNoise(float2 pixel)
{
    return frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
}

float2 ReflectionNoise(uint2 pixel, uint frameNumber)
{
    const float n = float(frameNumber % 64u);
    return frac(float2(ReflectionGradientNoise(float2(pixel)) + n * 0.7548776662,
                       ReflectionGradientNoise(float2(pixel.yx) + float2(47.0, 17.0)) + n * 0.5698402910));
}

// Poids d'un reflet très lumineux réduit (Karis 2014) : un seul rayon qui touche le soleil ou une lampe ne fait pas
// une tache claire de la largeur du lissage.
float ReflectionLumaWeight(float3 color)
{
    return 1.0 / (1.0 + dot(color, float3(0.2126, 0.7152, 0.0722)));
}

// Un rayon qui touche une lampe par chance vaut des centaines de fois ses voisins : borné dès le tir (en luminance, après
// exposition), sinon il faisait une paillette là où le lissage est faible (vitre).
float3 BoundRay(float3 radiance)
{
    return radiance * min(1.0, 16.0 / max(dot(radiance, float3(0.2126, 0.7152, 0.0722)), 1.0e-4));
}

// Le pixel vient-il d'apparaître ? Son chemin des dernières images (4 fois le dernier pas) sort de l'écran, ou passe sous un
// objet nettement plus proche (le personnage que suit la caméra). Approché : le Resolve seul connaît l'historique.
// Avec le mouvement propre de l'objet : sans lui, le cockpit d'un vaisseau en vol, tenu pour immobile dans le monde,
// passait en grande partie pour une surface neuve à chaque image (Bruno, 2026-12-30).
bool JustRevealed(uint2 pixel, uint2 size, float3 worldPosition)
{
    const FrameData f = frame[0];
    const float4 before = Transform(f.previousViewProjection, worldPosition + f.cameraDelta.xyz);
    if (before.w <= 0.0) {
        return true;
    }
    const float2 now = (float2(pixel) + 0.5) / float2(size);
    const float2 step = before.xy / before.w * 0.5 + 0.5 + reflectionMotion.Load(int3(pixel, 0)).xy - now;
    if (length(step * float2(size)) < 0.25) {
        return false; // fixe à l'écran : caméra immobile, ou cockpit qui avance avec elle
    }
    const float depth = lightingDepth.Load(int3(pixel, 0)).r;
    for (int k = 1; k <= 4; ++k) {
        const float2 at = now + step * float(k);
        if (any(at < 0.0) || any(at >= 1.0) || lightingDepth.Load(int3(int2(at * float2(size)), 0)).r > depth * 1.25) {
            return true; // profondeur inversée : plus grande, plus proche
        }
    }
    return false;
}

// Direction du reflet tirée selon les normales visibles de GGX (Heitz 2018, calottes sphériques de Dupuy et Benyoub
// 2023) : chaque tirage pèse autant, la moyenne des rayons tend vers le reflet que le terme de Ambient pondère.
float3 ReflectionSample(float3 normal, float3 toEye, float roughness, float2 u)
{
    const float alpha = max(roughness * roughness, 0.002);
    const float3 tangent = normalize(abs(normal.z) < 0.999 ? cross(float3(0.0, 0.0, 1.0), normal) : cross(float3(1.0, 0.0, 0.0), normal));
    const float3 bitangent = cross(normal, tangent);
    const float3 v = float3(dot(toEye, tangent), dot(toEye, bitangent), max(dot(toEye, normal), 1.0e-4));
    const float3 vh = normalize(float3(alpha * v.x, alpha * v.y, v.z));
    const float phi = 2.0 * Pi * u.x;
    const float z = (1.0 - u.y) * (1.0 + vh.z) - vh.z;
    const float sinTheta = sqrt(saturate(1.0 - z * z));
    const float3 h = float3(sinTheta * cos(phi), sinTheta * sin(phi), z) + vh;
    const float3 m = normalize(float3(alpha * h.x, alpha * h.y, max(h.z, 0.0)));
    const float3 microNormal = tangent * m.x + bitangent * m.y + normal * m.z;
    return reflect(-toEye, microNormal);
}

// Faces cachées traversées au plus par un rayon (TracedReflection) ; ensuite, il est compté comme manqué.
static const int MaxHiddenFaces = 4;

// Le rayon arrive-t-il par derrière sur une géométrie à une seule face ? L'écran ne la dessine pas de ce côté : un reflet
// ne la montre pas non plus. Le champ bleu de la porte de la station, opaque du dehors et invisible du hangar, éclairait
// pourtant son sol (la structure du ray tracing garde les deux faces, pour les ombres).
bool HiddenFace(DrawData draw, uint geometry, uint primitive, float3 direction)
{
    const uint slot = asuint(draw.normal[2].w);
    if (slot == NoRayModel) {
        return false;
    }
    const RayModelData model = rayModels[slot];
    const uint4 part = rayParts[model.firstGeometry + geometry];
    if (part.y == 0u) {
        return false; // deux faces
    }
    uint* indices = (uint*)RayAddress(model.indices);
    float* vertices = (float*)RayAddress(model.vertices);
    const uint first = part.x + 3u * primitive;
    // Sens des sommets dans le monde, comme à l'écran (une échelle négative le retourne aussi).
    const float3 p0 = Transform(draw.world, RayVertexPosition(vertices, indices[first])).xyz;
    const float3 p1 = Transform(draw.world, RayVertexPosition(vertices, indices[first + 1u])).xyz;
    const float3 p2 = Transform(draw.world, RayVertexPosition(vertices, indices[first + 2u])).xyz;
    return dot(cross(p1 - p0, p2 - p0), direction) > 0.0;
}

// Sol proche dans les rayons (RayGround) : ses sommets copiés par shaders/RayGround.slang, VertexWords mots chacun,
// Planetology::TileVertexCount par case (doivent correspondre).
static const uint RayGroundTileVertices = 1221;
static const uint RayGroundVertexWords = 6;

float3 RayGroundPosition(uint* vertices, uint i)
{
    const uint w = i * RayGroundVertexWords;
    return float3(asfloat(vertices[w]), asfloat(vertices[w + 1u]), asfloat(vertices[w + 2u]));
}

// Sol au point touché, comme PlanetGBuffer mais sans images : chaque matière par sa couleur moyenne (GroundAverage,
// le plus petit niveau de ses images), teintée comme dans ShadeGroundLayer. Vu dans un reflet, souvent flou et
// petit, le détail des images ne se verrait guère ; leur lecture demande aussi les dérivées à l'écran, que le point
// touché n'a pas.
Surface RayGroundSurface(PlanetVertexOutput input, float3 toEye)
{
    const PlanetSurface v = input.base;
    const DrawData draw = draws[v.draw];
    const PlanetData planet = frame[0].planets[asuint(draw.rim.w)];
    const float3 local = input.planetPosition;
    const float3 up = normalize(local);
    const float altitude = length(local) - planet.shape.x;
    float3 normal = normalize(v.normal);
    const float3 localNormal = float3(dot(normal, draw.normal[0].xyz), dot(normal, draw.normal[1].xyz), dot(normal, draw.normal[2].xyz));
    const float flatness = dot(localNormal, up);
    const float distance = length(v.worldPosition);
    GroundCover cover = GetGroundCover(planet, local, flatness, altitude, float3(input.climate, input.geology.w), input.riverBed,
                                       input.forest, distance);
    const float cliff = CliffShare(input.geology.xyz, flatness, cover);
    BareCliff(cover, cliff);
    // Sans dérivées : les bancs fondus en leur teinte moyenne (un demi-banc par pixel), les groupes et formations gardés.
    const Strata strata = RockStrataAt(planet, StrataPosition(input.strata, local, distance), 0.5, input.geology.xyz, distance);
    Surface surface;
    surface.toEye = toEye;
    surface.f0 = float3(0.04);
    if (planet.climate.w > 0.0) {
        float weights[GroundLayers] = { 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
        CoverGround(weights, GroundGrass, cover.grassy * (1.0 - cover.patches));
        CoverGround(weights, GroundDry, cover.dry);
        CoverGround(weights, GroundSand, max(cover.desert, cover.beach));
        CoverGround(weights, GroundLitter, cover.litter);
        CoverGround(weights, GroundSoil, cover.foot);
        CoverGround(weights, planet.beach.z > 0.0 ? GroundMoon : GroundRock, cover.rock);
        weights[GroundCliff] = weights[GroundRock] * cliff;
        weights[GroundRock] *= 1.0 - cliff;
        CoverGround(weights, GroundScree, cover.scree);
        CoverGround(weights, GroundSnow, cover.snow);
        float3 color = float3(0.0);
        float roughness = 0.0;
        [unroll]
        for (uint layer = 0; layer < GroundLayers; ++layer) {
            if (weights[layer] > GroundMinimumWeight) {
                const GroundSample average = GroundAverage(layer, localNormal);
                float3 layerColor = planet.beach.z > 0.0 ? float3(dot(average.color, float3(0.2126, 0.7152, 0.0722))) : average.color;
                layerColor *= GroundTint(planet, layer) * PlanetLithologyTint(planet, input.geology.xyz, layer);
                if (layer == GroundSoil) {
                    layerColor *= SoilHorizonTint(cover, input.climate.y);
                }
                if (layer == GroundRock) {
                    layerColor *= strata.tint;
                }
                if (layer == GroundCliff) {
                    layerColor *= lerp(float3(1.0), strata.tint, CliffStrata);
                }
                if (layer == GroundLitter) {
                    layerColor *= LitterTint;
                }
                if (layer == GroundGrass) {
                    layerColor *= GrassDryTint(cover, 0.0);
                }
                color += layerColor * weights[layer];
                roughness += average.occlusionRoughness.y * weights[layer];
            }
        }
        surface.diffuse = color * (0.9 + cover.macro * 0.4);
        surface.roughness = saturate(roughness);
    } else {
        float fine;
        surface.diffuse = UntexturedGroundColor(planet, local, distance, cover.macro, cover.rock, cover.beach, cover.grassy,
                                                cover.desert, cover.patches, cover.temperature, cover.foot, cover.scree, cover.litter,
                                                cover.dry, cover.snow, input.geology.xyz, strata, SoilHorizonTint(cover, input.climate.y),
                                                surface.roughness, fine);
    }
    surface.normal = normal;
    // Pré sous les brins, bord de l'eau mouillé, forêts au loin : comme PlanetGBuffer.
    if (planet.forest.y > 0.0) {
        const float3 meadow = GrassBaseColor(planet) * GrassDryTint(cover, 0.0) * (0.9 + cover.macro * 0.4)
                            * GrassMeadowShade;
        const float meadowShare = saturate(GrassShare(cover) * 1.5);
        surface.diffuse = lerp(surface.diffuse, meadow, meadowShare);
        surface.f0 = lerp(surface.f0, float3(0.01), meadowShare);
        surface.roughness = lerp(surface.roughness, 1.0, meadowShare);
    }
    surface.diffuse *= GroundMacroTint(planet, local, cover.macro, distance);
    const float aboveSea = planet.water.w > 0.0 ? length(local) - planet.water.w : 1.0e6;
    const float soaked = max(smoothstep(0.1, 0.3, input.riverBed) * (1.0 - smoothstep(0.6, 0.8, input.riverBed)),
                             1.0 - smoothstep(0.3, 1.5, aboveSea));
    surface.diffuse *= 1.0 - 0.35 * soaked;
    surface.roughness = lerp(surface.roughness, 0.45, soaked);
    float vegetation = saturate(GrassShare(cover) * 1.5);
    if (planet.forest.y > 0.0 && input.forest > 0.0) {
        const float relief = max(planet.shape.y, 1.0);
        const float treeLine = min(planet.shape.z - 0.1 * relief, planet.rocks.x);
        const float canopy = input.forest * smoothstep(planet.forest.w, planet.forest.w * 2.0, distance)
                           * smoothstep(planet.forest.z - 0.03, planet.forest.z + 0.03, flatness)
                           * smoothstep(treeLine, treeLine - 0.02 * relief, altitude) * (1.0 - cover.beach) * (1.0 - cover.snow)
                           * (1.0 - cover.rock) * (1.0 - cover.scree);
        surface.diffuse = lerp(surface.diffuse, input.forestColor, canopy);
        surface.roughness = lerp(surface.roughness, 0.8, canopy);
        vegetation = max(vegetation, canopy);
    }
    surface.diffuse = OrbitGround(planet, surface.diffuse, vegetation, 1.0 - cover.snow);
    return surface;
}

// Lumière renvoyée par le sol au point touché : triangle `primitive` de la tuile de données `drawIndex` (son quart ou
// toute, depuis son premier indice, DrawData::tint.z ; sa case dans RayGround, tint.y).
float3 RayGroundHit(uint drawIndex, uint primitive, float2 barycentrics, float3 direction, float3 position)
{
    const FrameData f = frame[0];
    const DrawData draw = draws[drawIndex];
    uint* indices = (uint*)RayAddress(f.rayGround.zw);
    uint* vertices = (uint*)RayAddress(f.rayGround.xy) + asuint(draw.tint.y) * RayGroundTileVertices * RayGroundVertexWords;
    const uint first = asuint(draw.tint.z) + 3u * primitive;
    const uint i0 = indices[first];
    const uint i1 = indices[first + 1u];
    const uint i2 = indices[first + 2u];
    const float3 weights = float3(1.0 - barycentrics.x - barycentrics.y, barycentrics.x, barycentrics.y);
    const float3 p0 = RayGroundPosition(vertices, i0);
    const float3 p1 = RayGroundPosition(vertices, i1);
    const float3 p2 = RayGroundPosition(vertices, i2);
    TileVertexData v;
    v.position = p0 * weights.x + p1 * weights.y + p2 * weights.z;
    v.normal = normalize(UnpackTileNormal(vertices[i0 * RayGroundVertexWords + 3u]) * weights.x
                       + UnpackTileNormal(vertices[i1 * RayGroundVertexWords + 3u]) * weights.y
                       + UnpackTileNormal(vertices[i2 * RayGroundVertexWords + 3u]) * weights.z);
    // Zones et sol rangés en bits (PackZones, PackGround) : pas de moyenne, ceux du sommet le plus proche.
    const uint nearest = weights.x >= weights.y && weights.x >= weights.z ? i0 : (weights.y >= weights.z ? i1 : i2);
    v.uv = float2(asfloat(vertices[nearest * RayGroundVertexWords + 4u]), asfloat(vertices[nearest * RayGroundVertexWords + 5u]));
    v.morphOffset = float3(0.0);
    v.morphNormal = v.normal;
    v.lake = NoLakeDepth;
    const PlanetVertexOutput input = PlanetVertex(drawIndex, v);
    const Surface s = RayGroundSurface(input, -direction);
    // Face du triangle vue par le rayon, dans le monde (colonnes de la rotation de la planète, comme les normales).
    const float3 edgeCross = cross(p1 - p0, p2 - p0);
    float3 geometryNormal = normalize(draw.normal[0].xyz * edgeCross.x + draw.normal[1].xyz * edgeCross.y
                                      + draw.normal[2].xyz * edgeCross.z);
    if (dot(geometryNormal, direction) > 0.0) {
        geometryNormal = -geometryNormal;
    }
    return ShadeRayHit(s, position, geometryNormal, float3(0.0));
}

// Reflet en rayon depuis `origin` (surface de normale `normal`) dans `direction`. pixelAngle : angle du cône du rayon
// (un pixel de la vue, élargi par la rugosité). false si le rayon ne touche aucun modèle ; `distance` : celle du point
// touché.
bool TracedReflection(float3 origin, float3 normal, float3 direction, float pixelAngle, out float3 radiance, out float distance)
{
    radiance = float3(0.0);
    distance = MaxTracedReflection;
    const float originDistance = length(origin);
    RayDesc ray;
    // Départ décalé comme pour l'ombre (TracedSunVisibility) : la surface ne se touche pas elle-même.
    ray.Origin = origin + normal * (0.01 + 2.0e-5 * originDistance);
    ray.Direction = direction;
    ray.TMin = 0.0;
    ray.TMax = MaxTracedReflection;
    RayQuery<RAY_FLAG_CULL_NON_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    for (int hidden = 0;; ++hidden) {
        query.TraceRayInline(sceneStructure, 0, RayMaskAll, ray);
        while (query.Proceed()) {
        }
        if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
            return false;
        }
        const uint instance = query.CommittedInstanceID();
        if ((instance & RayGroundFlag) != 0u
            || !HiddenFace(draws[instance], query.CommittedGeometryIndex(), query.CommittedPrimitiveIndex(), direction)) {
            break;
        }
        if (hidden == MaxHiddenFaces) {
            return false;
        }
        ray.TMin = query.CommittedRayT() * 1.00001 + 1.0e-4; // le même rayon, repris juste derrière cette face
    }
    const float t = query.CommittedRayT();
    distance = t;
    const float3 position = ray.Origin + direction * t;
    const uint instance = query.CommittedInstanceID();
    if ((instance & RayGroundFlag) != 0u) {
        radiance = RayGroundHit(instance & ~RayGroundFlag, query.CommittedPrimitiveIndex(), query.CommittedTriangleBarycentrics(),
                                direction, position);
        return true;
    }
    const DrawData draw = draws[instance];
    const uint slot = asuint(draw.normal[2].w);
    Surface s;
    s.toEye = -direction;
    if (slot == NoRayModel) {
        // Modèle sans table (tables pleines) : gris moyen mat, face au rayon.
        s.normal = -direction;
        s.diffuse = float3(0.5);
        s.f0 = float3(0.04);
        s.roughness = 1.0;
        radiance = ShadeRayHit(s, position, -direction, float3(0.0));
        return true;
    }
    const RayModelData model = rayModels[slot];
    const uint first = rayParts[model.firstGeometry + query.CommittedGeometryIndex()].x + 3u * query.CommittedPrimitiveIndex();
    uint* indices = (uint*)RayAddress(model.indices);
    float* vertices = (float*)RayAddress(model.vertices);
    const uint i0 = indices[first];
    const uint i1 = indices[first + 1u];
    const uint i2 = indices[first + 2u];
    const float2 barycentrics = query.CommittedTriangleBarycentrics();
    const float3 weights = float3(1.0 - barycentrics.x - barycentrics.y, barycentrics.x, barycentrics.y);
    const float3 p0 = Transform(draw.world, RayVertexPosition(vertices, i0)).xyz;
    const float3 p1 = Transform(draw.world, RayVertexPosition(vertices, i1)).xyz;
    const float3 p2 = Transform(draw.world, RayVertexPosition(vertices, i2)).xyz;
    const float2 uv0 = RayVertexUv(vertices, i0);
    const float2 uv1 = RayVertexUv(vertices, i1);
    const float2 uv2 = RayVertexUv(vertices, i2);
    const float2 uv = uv0 * weights.x + uv1 * weights.y + uv2 * weights.z;
    const float3 n = RayVertexNormal(vertices, i0) * weights.x + RayVertexNormal(vertices, i1) * weights.y
                   + RayVertexNormal(vertices, i2) * weights.z;
    float3 shading = draw.normal[0].xyz * n.x + draw.normal[1].xyz * n.y + draw.normal[2].xyz * n.z;
    if (draw.normal[0].w > 0.0) { // primitive « Sphère » : la vraie sphère (ReadMeshMaterial)
        const float3 d = position - draw.world[3].xyz;
        const float3 u = float3(dot(draw.normal[0].xyz, d), dot(draw.normal[1].xyz, d), dot(draw.normal[2].xyz, d));
        shading = draw.normal[0].xyz * u.x + draw.normal[1].xyz * u.y + draw.normal[2].xyz * u.z;
    }
    const float3 edgeCross = cross(p1 - p0, p2 - p0);
    float3 geometryNormal = normalize(edgeCross);
    // Face vue par le rayon : celle de derrière pour un matériau double face (ou l'intérieur d'une coque).
    if (dot(geometryNormal, direction) > 0.0) {
        geometryNormal = -geometryNormal;
    }
    shading = normalize(shading);
    if (dot(shading, geometryNormal) < 0.0) {
        shading = -shading;
    }
    const MaterialData material = materials[RayMaterial(model, first)];
    // Largeur du cône à ce point, en unités d'UV : celle du pixel à l'origine, élargie sur tout le trajet.
    const float uvArea = abs((uv1.x - uv0.x) * (uv2.y - uv0.y) - (uv2.x - uv0.x) * (uv1.y - uv0.y));
    const float worldArea = max(length(edgeCross), 1.0e-12);
    const float footprint = (originDistance + t) * pixelAngle * sqrt(uvArea / worldArea);
    const float4 color = SampleRayImage(material.baseColorImage, uv, footprint) * material.color * draw.tint;
    const float4 metallicRoughness = SampleRayImage(material.metallicRoughnessImage, uv, footprint);
    const bool fixed = draw.emissive.w != 0.0;
    const float metallic = saturate(fixed ? draw.surface.x : material.metallic * metallicRoughness.b * draw.surface.x);
    s.normal = shading;
    s.roughness = saturate(fixed ? draw.surface.y : material.roughness * metallicRoughness.g * draw.surface.y);
    s.diffuse = color.rgb * (1.0 - metallic);
    s.f0 = lerp(float3(0.04), color.rgb, metallic);
    float3 emissive = material.emissive.rgb + draw.emissive.rgb;
    if (any(emissive > 0.0)) {
        emissive *= SampleRayImage(material.emissiveImage, uv, footprint).rgb;
    }
    radiance = ShadeRayHit(s, position, geometryNormal, emissive);
    return true;
}
#endif

[shader("compute")]
[numthreads(LightingGroupSize, LightingGroupSize, 1)]
void computeLighting(uint3 id : SV_DispatchThreadID)
{
    uint2 size;
    lightingColor.GetDimensions(size.x, size.y);
    if (any(id.xy >= size)) {
        return;
    }
    const int3 texel = int3(int2(id.xy), 0);
    const float4 base = gbufferBase.Load(texel);
#ifdef FLUX_RAY_QUERY
    reflectionWeight[id.xy] = float4(0.0, 0.0, 0.0, -1.0); // sans reflet en rayon, sauf plus bas
#endif
    if (base.a == 0.0) {
        return; // rien à éclairer : fond (ciel et océan dessinés ensuite), fond de mer caché, mesure « sans pixels »
    }
    const FrameData f = frame[0];
    // Rayon du pixel sans le décalage d'un sous-pixel (FrameData::cameraRight), à la distance donnée par la profondeur.
    const float depth = lightingDepth.Load(texel).r;
    if (depth <= 0.0) {
        // Feuille sans profondeur : gardée par fragmentTree mais pas par la pré-passe, un peu plus stricte
        // (fragmentTreeDepth), avec le ciel derrière. Sa position serait à l'infini. Le ciel recouvre ensuite la couleur,
        // mais pas la lumière du soleil à part (lightingSun), que RayShadows.slang ajoutait sur lui : des points blancs
        // clignotaient au bord des cimes.
        return;
    }
    const float2 clip = (float2(id.xy) + 0.5) / float2(size) * 2.0 - 1.0 - float2(f.cameraRight.w, f.cameraUp.w);
    const float3 worldPosition = (f.cameraForward.xyz + f.cameraRight.xyz * clip.x - f.cameraUp.xyz * clip.y) * (params.color.x / depth);
    const float4 normals = gbufferNormals.Load(texel);
    const float3 normal = DecodeOctahedron(normals.xy);
    const float3 geometryNormal = DecodeOctahedron(normals.zw);
    const float4 material = gbufferSurface.Load(texel);
    const float screenOcclusion = ScreenOcclusion(int2(id.xy), params.color.x / depth);
    const float contact = params.color.z != 0.0 ? contactShadows.Load(texel).r : 1.0;
    if (params.cascade != 0) {
        // Vues « occlusion ambiante » et « ombres de contact » (GBufferView::AmbientOcclusion et ContactShadows) : l'une
        // ou l'autre seule, en gris.
        const float3 shown = params.cascade == 4   ? float3(screenOcclusion)
                             : params.cascade == 5 ? float3(contact)
                                                   : GBufferDebug(params.cascade, base.rgb, normal, material);
        lightingColor[id.xy] = float4(shown, 1.0);
#ifdef FLUX_RAY_QUERY
        lightingSun[id.xy] = float4(0.0);
#endif
        return;
    }
    shadowPixel = float2(id.xy) + 0.5;
    // Sorte de matière (GBufferStandard et suivantes, Mesh.slang) : ce que contient `material`.
    const uint kind = uint(base.a * 255.0 + 0.5);
    Surface surface;
    surface.normal = normal;
    surface.toEye = normalize(-worldPosition);
    // Les ombres de contact retirent le soleil comme l'ombre des nuages (LightSurface la multiplie au soleil seul).
    float clouds = CloudShadow(worldPosition) * contact;
    bool foliage = false;
    float shadowLift = 0.0;
    float occlusion = material.z;
    if (kind == 1) { // GBufferStandard : métal, rugosité, occlusion, reflet des non-métaux
        const float metallic = material.x;
        surface.diffuse = base.rgb * (1.0 - metallic);
        surface.f0 = lerp(float3(material.w * GBufferSpecular), base.rgb, metallic);
        surface.roughness = material.y;
    } else { // feuillage, brins, imposteurs : leaves en x et w (ShadeFoliage)
        foliage = true;
        surface.diffuse = base.rgb;
        surface.f0 = float3(0.04);
        surface.roughness = material.y;
        simpleShadow = kind == 3; // GBufferGrass
        if (kind == 4) { // GBufferImpostor
            // Le carré fait face à la caméra, son ombre (vertexImpostorShadow) face au soleil : lue sur le carré, la
            // moitié de l'arbre derrière ce second carré était dans sa propre ombre, et les forêts au loin bien plus
            // sombres que de près. Lue à 1,2 rayon vers le soleil, devant son ombre ; celle des voisins reste.
            // L'ombre de l'arbre sur lui-même, lue dans ses vues capturées (ImpostorSunVisibility), retire le soleil
            // comme les cascades le font pour le modèle détaillé. Le ciel n'est pas éteint : le détaillé ne l'est pas non
            // plus (pas d'occlusion de son propre feuillage).
            surface.roughness = 0.8;
            shadowLift = 1.2 * material.y * ImpostorRadiusScale;
            // Côté à contre-jour, la lumière traverse pourtant les aiguilles : le détaillé la garde (ses cascades, à
            // cette distance, ne l'éteignent pas tout à fait). Mesuré le 2026-11-17 sur les mêmes conifères à 150-300 m :
            // sans cette part, l'imposteur était 15 % plus sombre à contre-jour, 11 % avec 0,25, 6 % avec 0,5 ; de côté,
            // aucun changement.
            const float backlit = saturate(-4.0 * dot(geometryNormal, f.toSun.xyz));
            clouds *= lerp(material.z, 1.0, ImpostorBacklitLeak * backlit);
            occlusion = 1.0;
        }
    }
    // Occlusion de l'écran mêlée à celle de la matière (la plus forte des deux), pour la seule lumière ambiante : le
    // soleil et les lampes ont leurs ombres. Reflets à part, selon l'angle de vue et la rugosité. Sans occlusion de
    // l'écran (1), l'image est celle d'avant.
    const float screen = MultiBounce(screenOcclusion, dot(surface.diffuse, float3(0.2126, 0.7152, 0.0722)));
    const float visibility = min(occlusion, screen);
    const float specularOcclusion = min(occlusion, SpecularOcclusion(saturate(dot(surface.normal, surface.toEye)), screen,
                                                                     surface.roughness));
    float inside;
    float3 lit = LightSurface(surface, geometryNormal, worldPosition, visibility, clouds, inside, foliage, material.xw,
                              shadowLift, specularOcclusion);
#ifdef FLUX_RAY_QUERY
    // Reflet de l'environnement (sonde ou ciel) retiré, en fondu vers la sonde quand la rugosité monte : celui du
    // rayon, lissé, l'y remplace (RayReflectionRenderer).
    float3 reflected = float3(0.0);
    float4 reflectedRay = float4(0.0);
    if (f.shadowOptions.w != 0 && kind == 1 && surface.roughness < TracedReflectionRoughness) {
        const float3 weight = ambientSpecularWeight;
        const float3 traceWeight = ambientSpecularColor * occlusion; // celle de la matière seule
        const float3 previous = ambientSpecular;
        const float3 sky = ambientSkySpecular;
        // Une image sur quatre seulement sur une surface assez rugueuse, sauf là où elle vient d'apparaître.
        const uint frameNumber = f.lightCount.w;
        const bool sparse = surface.roughness > SparseReflectionRoughness;
        const bool traces = !sparse || all(SparseReflectionPixel(id.xy, frameNumber) == id.xy) || JustRevealed(id.xy, size, worldPosition);
        // Sans rayon : la sonde ou le ciel, si aucun voisin de même surface n'en a non plus (computeReflectionFilter).
        float3 traced = previous;
        float distance = NoReflectionRay;
        if (traces) {
            const float3 mainDirection = ambientReflectDirection; // les rayons touchés réécrivent la variable globale
            // Un pas de bruit par rayon tiré : pris une image sur quatre, le premier nombre n'avançait presque plus.
            const uint sample = sparse ? frameNumber / 4u : frameNumber;
            float3 direction = ReflectionSample(surface.normal, surface.toEye, surface.roughness, ReflectionNoise(id.xy, sample));
            if (dot(direction, geometryNormal) <= 0.0) {
                direction = mainDirection; // tirée sous la face : la direction principale du lobe
            }
            const float pixelAngle = 2.0 * length(f.cameraUp.xyz) / float(size.y);
            if (!TracedReflection(worldPosition, geometryNormal, direction, pixelAngle + surface.roughness * surface.roughness,
                                  traced, distance)) {
                traced = sky;
            }
        }
        const float keep = 1.0 - smoothstep(TracedReflectionFade, TracedReflectionRoughness, surface.roughness);
        lit -= weight * previous * keep;
        // Sans l'occlusion de l'écran : le rayon sait déjà ce qui cache la lumière, elle assombrissait deux fois. Et
        // son bruit, multiplié après le lissage, redonnait du grain à un reflet propre (vu par Bruno le 2026-12-22).
        reflected = traceWeight * keep;
        reflectedRay = float4(BoundRay(Radiance(traced)), distance);
    }
#endif
    // Sous la mer, la lumière du jour s'éteint en descendant (couleur par couleur).
    lit *= WaterDaylight(worldPosition);
    float3 transmittance;
    const float3 scattered = AirTo(worldPosition, transmittance);
    // Lumière propre déjà multipliée par l'exposition (Radiance) : seulement voilée par l'air ici.
    const float3 unlit = lightingColor[id.xy].rgb;
    lightingColor[id.xy] = float4(min(unlit * transmittance + Radiance(max(lit, float3(0.0)) * transmittance + scattered), float3(60000.0)), 1.0);
#ifdef FLUX_RAY_QUERY
    if (any(reflected > 0.0)) {
        reflectionRays[id.xy] = reflectedRay;
        reflectionWeight[id.xy] = float4(reflected * transmittance, surface.roughness);
    }
    lightingSun[id.xy] = float4(Radiance(sunDirect * transmittance), 0.0);
#endif
}

#ifdef FLUX_RAY_QUERY
// Lissage des reflets en rayons (RayReflectionRenderer), après la passe d'éclairage, avec son propre groupe 3 :
// 1. computeReflectionFilter : moyenne des voisins de même surface (profondeur, normale, rugosité), sur une largeur
//    qui suit le flou du reflet (rugosité, distance du point touché) : nette sur un miroir, large sur un métal brossé.
// 2. computeReflectionResolve : mêlé à l'historique (le même point à l'image précédente, ramené dans les valeurs de
//    ses voisins de cette image, comme l'anticrénelage), puis ajouté à l'image de la scène avec son poids.
[[vk::binding(10, 3)]] Sampler2D reflectionRaysRead;
[[vk::binding(11, 3)]] Sampler2D reflectionWeightRead;
[[vk::binding(12, 3)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> reflectionFiltered;
[[vk::binding(13, 3)]] Sampler2D reflectionFilteredRead;
// Historique en 32 bits. L'alpha porte la profondeur du pixel et le nombre d'images mêlées (5 bits bas) ; les 8 bits bas
// du rouge, du vert et du bleu portent sa rugosité et sa normale (la couleur n'y perd que 1/32768).
[[vk::binding(14, 3)]] Sampler2D reflectionHistory; // lu texel par texel
[[vk::binding(15, 3)]] [[vk::image_format("rgba32f")]] RWTexture2D<float4> reflectionHistoryWrite;

// Voisins lus par le lissage, et sa demi-largeur la plus grande (pixels) : au-delà, l'historique finit le travail.
static const int ReflectionTaps = 16;
static const float MaxReflectionRadius = 20.0;

float ReflectionViewDepth(int2 pixel)
{
    const float depth = lightingDepth.Load(int3(pixel, 0)).r;
    return depth > 0.0 ? params.color.x / depth : 0.0;
}

float3 ReflectionPosition(uint2 pixel, uint2 size, float viewDepth)
{
    const FrameData f = frame[0];
    const float2 clip = (float2(pixel) + 0.5) / float2(size) * 2.0 - 1.0 - float2(f.cameraRight.w, f.cameraUp.w);
    return (f.cameraForward.xyz + f.cameraRight.xyz * clip.x - f.cameraUp.xyz * clip.y) * viewDepth;
}

float3 ReflectionCompress(float3 color)
{
    return color * ReflectionLumaWeight(color);
}

// Inverse de ReflectionCompress (luminance comprimée < 1 ; bornée pour ne pas diviser par zéro).
float3 ReflectionExpand(float3 color)
{
    return color / max(1.0 - dot(color, float3(0.2126, 0.7152, 0.0722)), 1.0e-3);
}

static const uint HistoryDepthMask = ~0x1Fu;

float4 PackReflectionHistory(float3 color, float roughness, float2 encodedNormal, float viewDepth, uint count)
{
    const uint3 low = uint3(saturate(float3(roughness, encodedNormal)) * 255.0 + 0.5);
    const uint3 high = asuint(max(color, float3(1.0e-6))) & ~uint3(0xFFu);
    return float4(asfloat(high | low), asfloat((asuint(viewDepth) & HistoryDepthMask) | count));
}

// Historique lu en `uv`, filtré entre ses 4 texels ; ne comptent que ceux qui montraient la même surface :
// - même profondeur (l'inverse attendu est donné) : sinon le sol découvert derrière le personnage reprenait le sien, et
//   sa silhouette granuleuse traînait. Tolérance : 3 % plus deux fois la pente (sol vu en rasant) ;
// - même normale et même rugosité, à peu de chose près : l'image réfléchie glisse sur le sol, et sans ce test un joint,
//   une grille ou la plaque voisine (un peu plus rugueuse) laissait une traînée sombre derrière elle.
// `valid` : part du filtre gardée (0 : rien) ; `frames` : images déjà mêlées.
float3 ReadReflectionHistory(float2 uv, float2 size, float roughness, float3 normal, float expectedInverse, float slope,
                             out float valid, out float frames)
{
    valid = 0.0;
    frames = 0.0;
    if (any(uv < 0.0) || any(uv > 1.0) || expectedInverse <= 0.0) {
        return float3(0.0);
    }
    const float expected = 1.0 / expectedInverse;
    const float tolerance = 0.03 * expected + 2.0 * slope;
    const float2 at = uv * size - 0.5;
    const float2 t = frac(at);
    const int2 base = int2(floor(at));
    float3 sum = float3(0.0);
    [unroll]
    for (int k = 0; k < 4; ++k) {
        const int2 offset = int2(k & 1, k >> 1);
        const int2 texel = base + offset;
        if (any(texel < 0) || any(texel >= int2(size))) {
            continue;
        }
        const float4 value = reflectionHistory.Load(int3(texel, 0));
        const uint packed = asuint(value.a);
        const float depth = asfloat(packed & HistoryDepthMask);
        const float3 surface = float3(asuint(value.rgb) & 0xFFu) / 255.0;
        if (depth > 0.0 && abs(depth - expected) < tolerance && abs(surface.x - roughness) < 0.03
            && dot(DecodeOctahedron(surface.yz), normal) > 0.99) {
            const float w = (offset.x == 1 ? t.x : 1.0 - t.x) * (offset.y == 1 ? t.y : 1.0 - t.y);
            sum += value.rgb * w;
            frames += float(packed & 0x1Fu) * w;
            valid += w;
        }
    }
    if (valid <= 0.01) {
        valid = 0.0;
        frames = 0.0;
        return float3(0.0);
    }
    frames /= valid;
    return sum / valid;
}

[shader("compute")]
[numthreads(LightingGroupSize, LightingGroupSize, 1)]
void computeReflectionFilter(uint3 id : SV_DispatchThreadID)
{
    uint2 size;
    reflectionFiltered.GetDimensions(size.x, size.y);
    if (any(id.xy >= size)) {
        return;
    }
    const int2 pixel = int2(id.xy);
    const float4 weight = reflectionWeightRead.Load(int3(pixel, 0));
    if (weight.a < 0.0) {
        return; // pas de reflet en rayon : rien ne lira ce pixel
    }
    // Pixel sans rayon à cette image (SparseReflectionRoughness) : la distance touchée est celle du pixel de son carré qui
    // en a tiré un ; sa couleur, celle des voisins.
    const uint frameNumber = frame[0].lightCount.w;
    float4 center = reflectionRaysRead.Load(int3(pixel, 0));
    const bool traced = center.a >= 0.0;
    const float roughness = weight.a;
    const float alpha = roughness * roughness;
    const float viewDepth = ReflectionViewDepth(pixel);
    if (!traced) {
        const int2 near = min(int2(SparseReflectionPixel(id.xy, frameNumber)), int2(size) - 1);
        const float nearDistance = reflectionWeightRead.Load(int3(near, 0)).a >= 0.0 ? reflectionRaysRead.Load(int3(near, 0)).a : -1.0;
        center.a = nearDistance >= 0.0 ? nearDistance : viewDepth;
    }
    const float3 normal = DecodeOctahedron(gbufferNormals.Load(int3(pixel, 0)).xy);
    const float3 position = ReflectionPosition(id.xy, size, viewDepth);
    // Flou du reflet vu de la caméra : le lobe (alpha, en radians à peu près) ouvert sur la distance du point touché,
    // vu à la distance de l'image réfléchie (pixel + point touché), en pixels. Un ciel manqué compte pour loin.
    const float pixelAngle = 2.0 * length(frame[0].cameraUp.xyz) / float(size.y);
    const float spread = alpha * center.a / (viewDepth + center.a) / pixelAngle;
    // Au moins 1,5 pixel dès que la surface n'est pas un miroir parfait : sur la vitre du hangar (rugosité ~0,05),
    // le flou calculé restait sous un demi-pixel, le lissage était sauté et le grain des rayons restait.
    // Rayons espacés : au moins 2,5, pour en lire plusieurs.
    const float smallest = roughness > SparseReflectionRoughness ? 2.5 : (roughness > 0.02 ? 1.5 : 0.0);
    const float radius = min(max(0.5 * spread, smallest), MaxReflectionRadius);
    if (radius < 0.75) {
        reflectionFiltered[id.xy] = center;
        return;
    }
    // Spirale de voisins (angle d'or), tournée par pixel et par image : le motif change, l'historique le moyenne.
    const float rotation = ReflectionNoise(id.xy + uint2(13u, 71u), frame[0].lightCount.w + 7u).x * 2.0 * Pi;
    const float normalPower = 8.0 / max(alpha, 0.02);
    // Sans rayon, presque rien : sa couleur (la sonde) ne sert que si aucun voisin ne convient.
    const float centerWeight = ReflectionLumaWeight(center.rgb) * (traced ? 1.0 : 1.0e-3);
    // Distance du point touché en moyenne des inverses : un rayon sorti par la porte (5 km) noyait ceux qui touchent
    // un mur à quelques mètres ; elle sert à retrouver l'image réfléchie à l'image précédente.
    float4 sum = float4(center.rgb, 1.0 / max(center.a, 1.0e-3)) * centerWeight;
    float total = centerWeight;
    for (int i = 0; i < ReflectionTaps; ++i) {
        const float r = radius * sqrt((float(i) + 0.5) / float(ReflectionTaps));
        const float angle = rotation + float(i) * 2.39996;
        int2 tap = clamp(pixel + int2(round(float2(cos(angle), sin(angle)) * r)), int2(0), int2(size) - 1);
        float4 tapWeight = reflectionWeightRead.Load(int3(tap, 0));
        if (tapWeight.a < 0.0) {
            continue;
        }
        float4 value = reflectionRaysRead.Load(int3(tap, 0));
        if (value.a < 0.0) { // sans rayon : le pixel de son carré qui en a tiré un
            tap = min(int2(SparseReflectionPixel(uint2(tap), frameNumber)), int2(size) - 1);
            tapWeight = reflectionWeightRead.Load(int3(tap, 0));
            value = reflectionRaysRead.Load(int3(tap, 0));
            if (tapWeight.a < 0.0 || value.a < 0.0) {
                continue;
            }
        }
        const float3 tapPosition = ReflectionPosition(uint2(tap), size, ReflectionViewDepth(tap));
        const float3 tapNormal = DecodeOctahedron(gbufferNormals.Load(int3(tap, 0)).xy);
        // Même surface : le voisin est dans le plan du pixel (écart le long de la normale). L'écart de profondeur
        // rejetait presque tous les voisins d'un sol vu en rasant (la profondeur y change vite d'un pixel à l'autre) :
        // le rayon seul du pixel restait, d'où le grain qui scintille.
        const float w = saturate(1.0 - abs(dot(tapPosition - position, normal)) / (0.03 * viewDepth))
                      * pow(saturate(dot(tapNormal, normal)), normalPower)
                      * saturate(1.0 - abs(tapWeight.a - roughness) * 8.0)
                      * ReflectionLumaWeight(value.rgb);
        sum += float4(value.rgb, 1.0 / max(value.a, 1.0e-3)) * w;
        total += w;
    }
    reflectionFiltered[id.xy] = float4(sum.rgb / total, total / sum.a);
}

[shader("compute")]
[numthreads(LightingGroupSize, LightingGroupSize, 1)]
void computeReflectionResolve(uint3 id : SV_DispatchThreadID)
{
    uint2 size;
    reflectionHistoryWrite.GetDimensions(size.x, size.y);
    if (any(id.xy >= size)) {
        return;
    }
    const int2 pixel = int2(id.xy);
    const float4 weight = reflectionWeightRead.Load(int3(pixel, 0));
    if (weight.a < 0.0) {
        reflectionHistoryWrite[id.xy] = float4(0.0);
        return;
    }
    const FrameData f = frame[0];
    const float roughness = weight.a;
    // Mélange fait en valeurs comprimées (Karis 2014, c / (1 + luminance)) : un rayon qui touche une lampe ou une
    // bande lumineuse vaut des centaines de fois le reste ; même pour un dixième en valeurs linéaires, il faisait une
    // paillette qui clignote d'image en image. Comprimé, il ne peut plus dépasser de beaucoup ses voisins.
    const float3 center = ReflectionCompress(reflectionFilteredRead.Load(int3(pixel, 0)).rgb);
    // Boîte des voisins 3 x 3 de cette image (mêmes surfaces seulement) où ramener l'historique.
    float3 low = center;
    float3 high = center;
    [unroll]
    for (int y = -1; y <= 1; ++y) {
        [unroll]
        for (int x = -1; x <= 1; ++x) {
            const int2 tap = clamp(pixel + int2(x, y), int2(0), int2(size) - 1);
            if ((x != 0 || y != 0) && reflectionWeightRead.Load(int3(tap, 0)).a >= 0.0) {
                const float3 value = ReflectionCompress(reflectionFilteredRead.Load(int3(tap, 0)).rgb);
                low = min(low, value);
                high = max(high, value);
            }
        }
    }
    // Historique au même point de la surface à l'image précédente (caméra et mouvement propre de l'objet ;
    // y vers le bas, comme le clip de Vulkan). Son alpha garde la profondeur du pixel et le nombre
    // d'images mêlées (0 : pas de reflet là).
    const float viewDepth = ReflectionViewDepth(pixel);
    const float3 position = ReflectionPosition(id.xy, size, viewDepth);
    const float2 encodedNormal = gbufferNormals.Load(int3(pixel, 0)).xy;
    const float3 normal = DecodeOctahedron(encodedNormal);
    float3 history = float3(0.0);
    float valid = 0.0;
    float frames = 0.0;
    float motion = 0.0; // pixels parcourus par le reflet depuis l'image précédente
    if (params.color.w > 0.0) {
        const float4 clip = Transform(f.previousViewProjection, position + f.cameraDelta.xyz);
        const float2 own = reflectionMotion.Load(int3(pixel, 0)).xy;
        // Un objet qui bouge (plus d'un quart de pixel) : le plus souvent le vaisseau où l'on est, qui emporte la caméra.
        const bool moving = length(own * float2(size)) > 0.25;
        const float2 surfaceUv = clip.w > 0.0 ? clip.xy / clip.w * 0.5 + 0.5 + own : float2(-1.0);
        // Un reflet net bouge avec l'image réfléchie, pas avec la surface : sur une vitre ou un sol lisse, il est
        // repris là où était l'image réfléchie (le rayon de la caméra prolongé de la distance du point touché, derrière
        // le miroir). Sans cela, la part de l'historique devait rester faible sur ces surfaces (il traînait) et le
        // grain des rayons autour des reflets des lampes ne se calmait jamais. Surface rugueuse : la surface elle-même.
        const float hitDistance = min(reflectionFilteredRead.Load(int3(pixel, 0)).a, 1.0e5);
        const float4 virtualClip = Transform(f.previousViewProjection, position + normalize(position) * hitDistance + f.cameraDelta.xyz);
        const float2 virtualUv = virtualClip.w > 0.0 ? virtualClip.xy / virtualClip.w * 0.5 + 0.5 : surfaceUv;
        // Jusqu'à la fin des reflets en rayons (0,6) : à 0,35 (sol du hangar), suivre la surface faisait glisser un
        // ancien reflet mal placé sur le sol quand la caméra bougeait (bord du reflet de la porte en retard, taches).
        // À bord d'un vaisseau en vol, la caméra ne bouge presque pas par rapport au miroir : l'image réfléchie, sur le
        // même rayon que la surface, était au même endroit qu'elle.
        const float2 previousUv = moving ? surfaceUv : lerp(virtualUv, surfaceUv, smoothstep(0.45, 0.7, roughness));
        // Glissement du reflet sur la surface seulement : caméra qui tourne sur place, l'historique est exact.
        motion = length((previousUv - surfaceUv) * float2(size));
        if (clip.w > 0.0) {
            const int2 last = int2(size) - 1;
            const float right = ReflectionViewDepth(min(pixel + int2(1, 0), last));
            const float left = ReflectionViewDepth(max(pixel - int2(1, 0), int2(0)));
            const float down = ReflectionViewDepth(min(pixel + int2(0, 1), last));
            const float up = ReflectionViewDepth(max(pixel - int2(0, 1), int2(0)));
            const float slope = max(min(abs(right - viewDepth), abs(left - viewDepth)), min(abs(down - viewDepth), abs(up - viewDepth)));
            // Profondeur attendue au texel lu : 1 / profondeur varie en ligne droite sur l'écran le long d'un plan ; sa
            // pente (côté le plus doux, pour ignorer un bord) prolonge le plan jusqu'à l'image réfléchie.
            const float inverse = 1.0 / viewDepth;
            const float ix0 = right > 0.0 ? 1.0 / right - inverse : 0.0;
            const float ix1 = left > 0.0 ? inverse - 1.0 / left : 0.0;
            const float iy0 = down > 0.0 ? 1.0 / down - inverse : 0.0;
            const float iy1 = up > 0.0 ? inverse - 1.0 / up : 0.0;
            const float2 gradient = float2(abs(ix0) < abs(ix1) ? ix0 : ix1, abs(iy0) < abs(iy1) ? iy0 : iy1);
            // Profondeur du point à l'image précédente : le mouvement propre ne la dit pas, celle d'à présent en est proche.
            const float previousDepth = moving ? viewDepth : clip.w;
            const float expectedInverse = 1.0 / previousDepth + dot(gradient, (previousUv - surfaceUv) * float2(size));
            history = ReadReflectionHistory(previousUv, float2(size), roughness, normal, expectedInverse, slope, valid, frames);
            // Image refléchie perdue (hors de l'écran, sur une grille, un joint) : la surface elle-même.
            if (valid < 0.5) {
                float surfaceValid;
                float surfaceFrames;
                const float3 surfaceHistory = ReadReflectionHistory(surfaceUv, float2(size), roughness, normal, 1.0 / previousDepth, slope,
                                                                    surfaceValid, surfaceFrames);
                if (surfaceValid > valid) {
                    history = surfaceHistory;
                    valid = surfaceValid;
                    frames = min(surfaceFrames, 8.0); // reflet un peu déplacé : il cède plus vite
                }
            }
        }
    }
    // Sol découvert (derrière un personnage qui passe, au bord de l'écran) : sans historique, le reflet n'est que le
    // rayon de cette image : il est moyenné plus large (16 voisins de même surface,
    // jusqu'à 12 pixels) pour ne pas repartir granuleux.
    // Les 16 premières images aussi, de moins en moins (à 4, le grain restait visible derrière le personnage). Dès un peu de rugosité (le grain vient de là) : le reflet bleu
    // de la porte sur le sol du hangar, lisse, gardait son grain sur le bord de l'écran qui se découvre en tournant.
    const float fresh = saturate(1.0 - valid * saturate(frames / 16.0)) * smoothstep(0.02, 0.08, roughness);
    float3 current = center;
    if (fresh > 0.0) {
        const float radius = 12.0 * fresh;
        const float rotation = ReflectionNoise(id.xy + uint2(29u, 5u), f.lightCount.w + 3u).y * 2.0 * Pi;
        float3 sum = center;
        float total = 1.0;
        for (int i = 0; i < 16; ++i) {
            const float r = radius * sqrt((float(i) + 0.5) / 16.0);
            const float angle = rotation + float(i) * 2.39996;
            const int2 tap = clamp(pixel + int2(round(float2(cos(angle), sin(angle)) * r)), int2(0), int2(size) - 1);
            const float4 tapWeight = reflectionWeightRead.Load(int3(tap, 0));
            if (tapWeight.a < 0.0) {
                continue;
            }
            const float3 tapPosition = ReflectionPosition(uint2(tap), size, ReflectionViewDepth(tap));
            const float3 tapNormal = DecodeOctahedron(gbufferNormals.Load(int3(tap, 0)).xy);
            const float w = saturate(1.0 - abs(dot(tapPosition - position, normal)) / (0.03 * viewDepth))
                          * pow(saturate(dot(tapNormal, normal)), 16.0)
                          * saturate(1.0 - abs(tapWeight.a - roughness) * 8.0);
            sum += ReflectionCompress(reflectionFilteredRead.Load(int3(tap, 0)).rgb) * w;
            total += w;
        }
        current = sum / total;
    }
    // Part de cette image : toute sur un miroir parfait (rayon sans bruit), un cinquième sur une surface lisse, un
    // vingtième sur une surface rugueuse (le bruit d'un seul rayon s'y moyenne sur une vingtaine d'images). Un
    // historique court compte moins : moyenne exacte des images déjà vues (1 / nombre). Sans cela, le sol découvert
    // (corps du personnage qui disparaît en passant à la première personne) gardait sa première valeur, plus floue,
    // et sa silhouette s'effaçait lentement.
    // En mouvement, l'image réfléchie retrouvée n'est qu'approchée (plan supposé, distance moyenne) : cette image
    // compte davantage (jusqu'à un quart), et l'historique revient à 95 % à l'arrêt.
    const float part = roughness < 0.02 ? 1.0
                     : max(lerp(0.2, 0.05, smoothstep(0.05, 0.3, roughness)), 0.25 * saturate(motion / 8.0));
    const float count = min(round(frames) + 1.0, 31.0);
    float3 result = current;
    if (valid > 0.01 && part < 1.0) {
        // Boîte élargie sur une surface rugueuse à l'arrêt : la boîte des seuls voisins bruités ramenait
        // l'historique vers le grain de cette image. En mouvement, elle se resserre pour chasser un reflet périmé.
        const float3 middle = 0.5 * (low + high);
        const float3 spread = 0.5 * (high - low) * (1.0 + 3.0 * smoothstep(0.15, 0.4, roughness) * (1.0 - saturate(motion / 2.0)));
        const float3 clamped = clamp(ReflectionCompress(history * f.environment.y), middle - spread, middle + spread);
        result = lerp(clamped, current, lerp(1.0, max(part, 1.0 / count), saturate(valid)));
    }
    result = ReflectionExpand(result);
    reflectionHistoryWrite[id.xy] = PackReflectionHistory(result, roughness, encodedNormal, viewDepth, uint(count));
    lightingColor[id.xy] = float4(min(lightingColor[id.xy].rgb + weight.rgb * result, float3(60000.0)), 1.0);
}
#endif
