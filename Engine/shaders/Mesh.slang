// Maillages (cubes et modèles glTF), opaques ou transparents : position relative à la caméra, matériaux PBR comme
// glTF (couleur de base, métal, rugosité, carte de normales, occlusion) éclairés par un soleil avec ses ombres
// (cascades), la lumière ambiante et les reflets du ciel (texture cube) et les lumières de la scène (ponctuelles et
// spots, sans ombre) ; plus la lumière propre du matériau (émissif). Lumière HDR linéaire : l'exposition et la
// courbe de tons (AgX) viennent après, dans Post.slang.
// Modèles opaques : leur surface écrite dans le G-buffer (fragmentGBuffer, passe « G-buffer »), éclairée ensuite en
// compute par Lighting.slang avec les mêmes fonctions (LightSurface, AirTo) ; les autres sont éclairés ici, au pixel.
// Modèles animés (vertexSkinned) : chaque sommet est d'abord déplacé par ses os (skinning).
// Tuiles de planète (vertexPlanet) : chaque sommet glisse vers la forme de la tuile parente en s'éloignant de la
// caméra, pour qu'un changement de niveau de détail ne fasse pas de saut (« morphing » façon CDLOD). Leur sol
// (fragmentPlanet) est choisi au pixel : roche dans les pentes, plage en bas, neige en haut, et ailleurs selon le climat
// (température et humidité) : herbe, terre nue, désert de sable, toundra, avec du bruit.
// Cartes d'ombres (vertexShadow, vertexShadowSkinned, vertexShadowPlanet, fragmentShadow) : profondeur vue du soleil, rien d'autre.
// Près d'une planète à atmosphère : le soleil rougi ou caché (nuit), la lumière du ciel, et la brume entre la caméra et
// la surface (shaders/Atmosphere.slang).

#include "Atmosphere.slang"
#include "CubeMap.slang"
#include "Octahedron.slang"
#include "PlanetClimate.slang"
#include "TileVertex.slang"

// Doit correspondre à InteriorData dans MeshRenderer.cpp : un volume intérieur (boîte), où le ciel n'éclaire pas.
struct InteriorData
{
    float4 axes[3];           // local[i] = dot(axes[i].xyz, position relative à la caméra) + axes[i].w
    float4 halfSize;          // xyz : demi-taille (m) ; w : fondu depuis les bords (m)
    float4 ambient;           // rgb : lumière ambiante dedans
};

static const uint MaxInteriors = 8;

// Doit correspondre à ProbeData dans MeshRenderer.cpp : une sonde de reflets (ReflectionProbeComponent), sa boîte et
// le point d'où elle a été capturée.
struct ProbeData
{
    float4 axes[3];  // local[i] = dot(axes[i].xyz, position relative à la caméra) + axes[i].w (axes unitaires)
    float4 halfSize; // xyz : demi-taille (m) ; w : fondu depuis les bords, en dedans (m)
    float4 origin;   // xyz : point de la capture, relatif à la caméra ; w : intensité
};

static const uint MaxProbes = 4;

// Doit correspondre à PlanetData dans MeshRenderer.cpp : le sol d'une planète (PlanetComponent).
struct PlanetData
{
    float4 shape;             // x : rayon (m) ; y : relief (m) ; z : altitude de la neige (m) ; w : pelouse instanciée, tous
                              // ses brins jusque-là (m ; 0 : aucune, LawnPlanet.slang)
    float4 rock;              // rgb : couleur (linéaire ; avec les textures du sol : teinte) ; w : rugosité
    float4 grass;
    float4 sand;
    float4 snow;
    float4 water;             // rgb : couleur de l'eau (linéaire) ; w : rayon de la surface de l'océan (0 : aucun)
    float4 soil;
    float4 climate;           // x : température à l'équateur (°C) ; y : aux pôles ; z : humidité (0 à 1)
    float4 beach;             // x : altitude du niveau de la mer (m) ; y : hauteur de la plage au-dessus (m) ; z : 1 sans zones ; w : couleurs de la roche-mère (0 à 1)
    float4 rim;               // rgb : couleur x intensité de la lumière de contour ; w : finesse (0 : aucune)
    float4 strata;            // strates de la roche : x force (0 : aucune), y épaisseur d'un banc (m), z hauteur des plis (m)
    float4 rocks;             // x : altitude de l'étage rocheux (m) ; y : cosinus de la pente où la roche commence (RockStart) ;
                              // z, w : part de la litière des forêts et de la terre sèche (GetGroundCover)
    float4 ground;            // textures du sol : x plus petite échelle (m), y sa distance (m), z début de la couleur moyenne (m), w teinte macro
    float4 clouds;            // xyz : centre de la planète relatif à la caméra ; w : rayon de la couche de nuages (0 : aucune)
    float4 cloudRotation;     // rotation de la planète (quaternion xyzw)
    float4 cloudShape;        // x : couverture ; y : opacité ; z : 1 / taille des formations (1/m) ; w : angle de dérive
    float4 cloudColor;        // rgb : couleur linéaire ; w : épaisseur de la couche (m)
    float4 cloudRegions;      // x : étage de sa carte météo ; y : écart de couverture entre les régions et la moyenne (0 : aucun) ;
                              // z : épaisseur de la couche vue du sol (m) ; w : part de la forme vue de haut (CloudAbove)
    // Forêts (VegetationComponent), vues comme une couleur du sol au loin, jusqu'où les arbres s'arrêtent et au-delà :
    // x : nombre de biomes ; y : 1 s'il y a des forêts ; z : cosinus de la pente maximale (celle des espèces qui
    // montent le plus haut) ; w : distance où la couleur commence (m), entière au double.
    float4 forest;
    Biome biomes[MaxBiomes];  // où vont les forêts, et leur couleur
    float4 body;              // xyz : centre de la planète relatif à la caméra ; w : rayon du sol le plus bas (m, cache le soleil)
    float4 light;             // rgb : albédo vu de l'espace ; w : hauteur de l'air (m, 0 : sans air), voir PlanetBounce
    float4 shallowWater;      // rgb : couleur de l'eau près du bord (linéaire) ; w : profondeur du dégradé vers water (m)
    float4 dry;               // x : 1 climat sec (PlanetComponent::dryClimate) ; y : neige sous cette température (°C) ;
                              // z : végétation ravivée vue de l'espace ; w : terres et mers de même (OrbitGround, Ocean.slang)
};

// Part de la vue de l'espace : 0 sous la moitié de l'atmosphère, 1 au-delà d'une fois et demie. Selon l'altitude de la
// caméra et non la distance du point : au sol, un horizon lointain ne change pas, et en montant toute la planète
// change ensemble. Comme le voile allégé (SkyRenderer::PrepareAtmosphere).
float OrbitShare(PlanetData planet)
{
    const float air = planet.light.w > 0.0 ? planet.light.w : 30000.0;
    return smoothstep(0.5 * air, 1.5 * air, length(planet.body.xyz) - planet.shape.x);
}

static const uint MaxPlanets = 4;

// Doit correspondre à FrameData dans MeshRenderer.cpp. Matrices par colonnes : aucune ambiguïté de convention.
struct FrameData
{
    float4 viewProjection[4];  // décalée d'un sous-pixel pour l'anticrénelage temporel (cameraRight.w, cameraUp.w)
    float4 previousViewProjection[4]; // de l'image précédente, sans décalage, relative à sa caméra
    // Cascade c : colonnes [4c, 4c + 3] ; relatif caméra -> carte (xy dans [-1, 1], z dans [0, 1]). Les 4 premières
    // dans shadowMap, les 2 suivantes (relief au loin) dans terrainShadowMap, les 2 dernières (forêts au loin, côte à
    // côte) dans forestShadowMap.
    float4 cascades[8 * 4];
    float4 cascadeEnds;       // fin de chaque tranche, en mètres devant la caméra
    float4 cascadeTexels;     // côté d'un texel de chaque cascade, en mètres
    float4 terrainCascades;   // relief au loin : xy fin de ses deux tranches, zw côté d'un texel (mètres)
    float4 forestCascade;     // forêts au loin : x début (profondeur), y rayon de la première carte, z de la seconde (m) ; w 1 si dessinée
    float4 forestTexels;      // xy : côté d'un texel de chaque tranche (m)
    float4 cameraForward;     // xyz ; w : secondes écoulées (vagues), repartent de 0 toutes les heures
    float4 cameraDelta;       // xyz : caméra moins celle de l'image précédente (relatif caméra -> relatif à l'ancienne)
    float4 toSun;             // xyz : direction du soleil (unitaire) ; w : tangente de son rayon apparent
    float4 sunColor;          // rgb : couleur x intensité
    // x : multiplie les textures du ciel ; y : pré-exposition de cette image divisée par celle de la précédente (à
    // appliquer aux historiques) ; z : niveau de mip des reflets les plus flous (rugosité 1) ; w : pré-exposition (voir
    // Radiance)
    float4 environment;
    // Rayon d'un pixel (nuages) : cameraForward + cameraRight * clip.x - cameraUp * clip.y (à l'échelle du champ), le
    // clip du pixel moins le décalage d'un sous-pixel (w de cameraRight et de cameraUp).
    float4 cameraRight;
    float4 cameraUp;
    // x : nombre de lumières dans lights ; y : nombre de volumes intérieurs ; z : de planètes ; w : numéro de l'image
    // pour les bruits qui changent à chaque image (0 : fixes, sans anticrénelage temporel)
    uint4 lightCount;
    // Rotation maximale de l'image de chaque matière du sol (radians, GroundRock et suivantes : [0].xyzw, [1].xyzw puis
    // [2].x) : pi, tournée au hasard ; moins, toutes dans à peu près le même sens (rides du sable). Voir GroundTextures.hpp.
    // [2].w : part de chaque échelle du sol fondue avec la suivante (SampleGroundScales).
    float4 groundRotations[3];
    InteriorData interiors[MaxInteriors];
    PlanetData planets[MaxPlanets];
    AtmosphereData atmosphere;
    // Pyramide de profondeur de l'image précédente (OcclusionCulling), où les paquets du sol cachés sont écartés
    // (shaders/PlanetMesh.slang) : x, y taille de la profondeur source ; z niveaux ; w 1 si elle est lisible, 0 sinon
    // (pas de test). Premier texel de chaque niveau.
    uint4 pyramidSize;
    uint4 pyramidOffsets[4];
    // x : 1 pour teinter chaque pixel selon sa carte d'ombre (CascadeDebugTint) ; y : lectures de la pénombre par pixel ;
    // z : 1 si les modèles fixes opaques sont dans sceneStructure (ombres en rayons) et plus dans les cascades proches ;
    // w : 1 si les surfaces lisses y cherchent leurs reflets (Lighting.slang, TracedReflection)
    uint4 shadowOptions;
    float4 cascadeDepthRanges; // profondeur couverte par chaque cascade proche, en mètres (de 0 à 1 dans sa carte)
    float4 terrainDepthRanges; // xy : celle des deux cascades du relief
    ProbeData probes[MaxProbes];
    // Capture d'une sonde (vertexProbe) : face f de la texture cube aux colonnes [4f, 4f + 3], relatif caméra -> clip
    // de la face ; probeEye.xyz, le point de la capture (relatif à la caméra).
    float4 probeFaces[6 * 4];
    float4 probeEye;
    uint4 probeOptions; // x : sondes dans probes
    // Vagues de l'océan (OceanWavesGpu) d'une seule planète, posées sur le plan tangent à sa mer sous la caméra
    // (OceanWavePlane) : waveOrigin.xyz, point d'ancrage relatif à la caméra ; w, la planète dans planets (-1 : aucune).
    // waveEast, waveNorth : axes x et z des cascades (xyz) ; w, portée du déplacement des sommets, puis des vagues au
    // pixel (m). waveOffsets : place de l'ancrage dans chaque cascade (fraction de sa longueur), [0].xy, [0].zw, [1].xy ;
    // [1].z, nombre de cascades.
    float4 waveOrigin;
    float4 waveEast;
    float4 waveNorth;
    float4 waveOffsets[2];
    // Caméra sous la mer (MeshRenderer::PrepareUnderwater) : waterUp.xyz, la verticale à la caméra ; w, sa profondeur
    // (m, vagues comprises ; 0 ou moins hors de l'eau). waterOptics.rgb, absorption par mètre ; w, rayon de la mer (m) à
    // la hauteur de cette vague (0 : caméra hors de l'eau, et pas à fleur d'eau). waterColor.rgb : couleur de l'eau (PlanetComponent::waterColor) ; w, lumière du ciel sans atmosphère.
    float4 waterUp;
    float4 waterOptics;
    float4 waterColor;
    // Sol dans les rayons des reflets (RayGround) : xy, adresse de ses sommets copiés (RayGroundVertex) ; zw, des
    // indices communs des tuiles.
    uint4 rayGround;
    // Ce qui multiplie les dérivées des UV des textures lues pour l'image (1 : mip habituel) : x, couleurs
    // (TemporalView::mipScale) ; y, relief et rugosité (TemporalView::reliefMipScale).
    float4 textureOptions;
};

// Doit correspondre à LightData dans MeshRenderer.cpp : une lumière de la scène.
struct LightData
{
    float4 positionRange;     // xyz : position relative à la caméra ; w : portée (m)
    float4 color;             // rgb : couleur x intensité ; w : 1 spot, 0 ponctuelle
    float4 direction;         // xyz : axe du spot (unitaire) ; w : cosinus du demi-angle du cône
    float4 spot;              // x : 1 / (cosinus du début du fondu - w de direction)
};

// Doit correspondre à DrawData dans MeshRenderer.cpp : une entité dessinée.
struct DrawData
{
    float4 world[4];          // relatif à la caméra, par colonnes
    // Matrice des normales par colonnes dans xyz. normal[1].w : premier os du modèle dans jointColumns (bits d'un
    // entier), modèles animés seulement. normal[0].w : 1 pour la primitive « Sphère » (normale exacte au pixel, voir
    // ReadMeshMaterial), 0 pour les autres modèles ; normal[2].w : case du modèle dans rayModels (bits d'un entier,
    // NoRayModel sans). Tuiles de planète : normal[0].w, distance où commence le glissement vers la forme parente ;
    // normal[2].w, 1 / sa longueur (0 : pas de glissement).
    float4 normal[3];
    // Lumière de contour : couleur x intensité (rgb), finesse (w ; 0 : aucune). Tuiles de planète : xyz, centre de la
    // tuile dans le repère de la planète ; w, indice dans FrameData::planets (bits d'un entier).
    float4 rim;
    // Tuile de planète : xyz, centre de rim modulo GroundPeriod (MeshRenderer.hpp) ; w, son altitude (m, précise).
    // Modèle animé à formes : x, bits de (sa place dans morphDeltas - son premier sommet dans la page) ; y, 1.
    float4 ground;
    float4 previousWorld[4];  // world à l'image précédente, relative à sa caméra (tuiles de planète : non lue)
    // De l'entité (pas des tuiles de planète), combinés à ceux du matériau (DrawParams) : un même appel dessine des
    // entités de teintes différentes.
    float4 tint;              // multiplie la couleur du matériau ; tuiles de planète : x, profondeur de leurs jupes (m)
    float4 emissive;          // ajouté à celui du matériau ; w : 1 si surface remplace métal et rugosité
    // x : métal, y : rugosité (multiplient ceux du matériau, ou les remplacent) ; z : fondu entre deux niveaux de
    // détail (LodFadeHidden ; 0 : aucun) ; w : 1 si la caméra est dans la boîte du modèle (fragmentGlass) ;
    // arbres : zw, ShadeFoliage
    float4 surface;
};

// Doit correspondre à DrawParams dans MeshRenderer.cpp : réglages de l'appel. Les modèles n'y lisent que cascade et
// transparent (leur matériau est dans la table, MaterialData) ; le sol et l'eau des planètes, tout.
struct DrawParams
{
    float4 color;             // linéaire : couleur de base
    float4 emissive;          // linéaire : lumière propre (rgb)
    uint cascade;             // carte d'ombres en cours de dessin
    float alphaCutoff;        // 0 : pas de seuil
    uint transparent;         // 1 : l'alpha sort vers le mélange ; 0 : opaque (alpha 1)
    float metallic;
    float roughness;
    float normalScale;        // 0 : pas de carte de normales
    float occlusionStrength;  // 0 : pas d'occlusion
    // Arbres des planètes (vertexTree) : matériau de la primitive, et entité neutre (teinte blanche, sans contour) dont
    // MeshColor lit les réglages.
    uint material;
    uint draw;
};

[[vk::push_constant]] ConstantBuffer<DrawParams> params;

// Doit correspondre à MaterialData dans ModelCache.cpp : une case de la table des matériaux de tous les modèles.
struct MaterialData
{
    float4 color;             // linéaire : couleur de base du matériau
    float4 emissive;          // linéaire : lumière propre du matériau (rgb), multipliée par l'image émissive
    float metallic;           // x canal bleu de l'image métal-rugosité
    float roughness;          // x canal vert
    float normalScale;        // 0 : pas de carte de normales
    float occlusionStrength;  // 0 : pas d'occlusion
    float alphaCutoff;        // 0 : pas de seuil
    // Cases de materialImages (0 : blanche) : couleur de base, émissive, métal-rugosité (vert : rugosité, bleu : métal),
    // normales (repère tangent, comme glTF), occlusion (rouge).
    uint baseColorImage;
    uint emissiveImage;
    uint metallicRoughnessImage;
    uint normalImage;
    uint occlusionImage;
    // Couches (matériau multicouche, MaterialLayerData) : cases [firstLayer, firstLayer + layerCount) ; leur masque
    // dans materialImages (0 : blanc, couches partout). Champs séparés : un uint3 serait aligné sur 16 octets.
    uint firstLayer;
    uint layerCount;
    uint maskImage;
    float parallaxDepth; // en unités d'UV, hauteur dans l'alpha de la carte de normales ; 0 : pas de relief creusé
    // Verre (fragmentGlass) : part transmise (0 : verre d'un ancien modèle, son alpha la donne), indice de réfraction ;
    // absorption : rgb, coefficient par mètre (loi de Beer) ; a, épaisseur traversée de face (m).
    float transmission;
    float ior;
    float4 absorption;
};

// Doit correspondre à MaterialLayerData dans ModelCache.cpp : une couche d'un matériau multicouche, matière répétée
// (peinture, métal nu, saleté) posée sur le matériau du modèle là où le dit son canal du masque.
struct MaterialLayerData
{
    float4 tint;          // rgb : multiplie la couleur ; a : opacité de la couche
    float metallic;       // x alpha de l'image de données
    float roughness;      // x son bleu
    float tiling;         // répétitions par unité d'UV du modèle
    float normalScale;    // 0 : pas de relief
    float sharpness;      // netteté du bord (1 : fondu sur tout le masque)
    float heightInfluence; // part du relief de la couche (alpha de sa couleur) dans son bord
    uint colorImage;      // rgb : couleur (sRGB) ; a : hauteur
    uint dataImage;       // rouge-vert : normale (repère tangent) ; bleu : rugosité ; alpha : métal
    uint maskChannel;     // 0 à 3 ; 4 : partout
    float rotation;       // radians : rotation maximale tirée par case (LayerNoRepeat) ; 0 : image répétée telle quelle
    uint detail;          // 1 : nuance ce qui est dessous (images centrées sur 0,5) ; 0 : le remplace
    uint padding2;
};

// Groupe 0 : tuiles de planète avec textures du sol (GroundTextures.hpp), une couche par matière (GroundLayer). Images
// blanches pour les autres maillages, qui ne les lisent pas.
[[vk::binding(5, 0)]] Sampler2DArray groundColorTexture;  // alpha : rugosité
[[vk::binding(6, 0)]] Sampler2DArray groundNormalTexture; // rouge-vert : repère tangent (OpenGL : vert vers le haut), bleu : occlusion, alpha : hauteur

// Groupe 1 : l'image en cours.
// Matrices des os de tous les modèles animés de l'image (monde du modèle x inverse de liaison), 4 colonnes par os.
[[vk::binding(0, 1)]] StructuredBuffer<float4> jointColumns;
[[vk::binding(1, 1)]] StructuredBuffer<DrawData> draws;
[[vk::binding(2, 1)]] StructuredBuffer<FrameData> frame;
// Cartes des cascades, en 2 x 2 dans une seule texture (cascade c : colonne c % 2, ligne c / 2).
[[vk::binding(3, 1)]] Sampler2DShadow shadowMap;
// Relief au loin (cascades 4 et 5), côte à côte dans une texture deux fois plus large que haute : seul le sol des
// planètes y est dessiné, gardé plusieurs images (MeshRenderer::ChooseTerrainCascades).
[[vk::binding(14, 1)]] Sampler2DShadow terrainShadowMap;
// Les mêmes, lues sans comparaison : profondeur des obstacles, d'où la largeur de la pénombre (CascadeVisibility).
[[vk::binding(16, 1)]] Sampler2D shadowDepth;
[[vk::binding(17, 1)]] Sampler2D terrainShadowDepth;
// Écarts des formes (morph targets) des modèles animés qui en ont, deux par sommet (position, normale), mélangés par
// shaders/Morph.slang.
[[vk::binding(32, 1)]] StructuredBuffer<float4> morphDeltas;
// Forêts au loin (cascades 6 et 7) : les arbres seuls, de la fin des cascades proches à leur portée, refaite à chaque image
// (MeshRenderer::DrawForestShadows).
[[vk::binding(18, 1)]] Sampler2DShadow forestShadowMap;
#ifdef FLUX_RAY_QUERY
// Structure haute de l'image (RayTracingScene) : les modèles fixes, relatifs à la caméra. Seulement dans les variantes
// *Rays.slang : un module qui la déclare ne se charge pas sur un GPU sans ray queries.
[[vk::binding(19, 1)]] RaytracingAccelerationStructure sceneStructure;
#endif
// Lumières de la scène qui touchent le champ de la caméra (frame[0].lightCount.x).
[[vk::binding(4, 1)]] StructuredBuffer<LightData> lights;
// Le ciel tout autour vu dans un reflet (EnvironmentRenderer, HDR) : un niveau de mip par rugosité, préfiltré GGX.
[[vk::binding(5, 1)]] SamplerCube environmentMap;
// Lumière diffuse du ciel reçue par une surface de chaque orientation, divisée par pi (EnvironmentRenderer).
[[vk::binding(15, 1)]] SamplerCube irradianceMap;
// Reflets des sondes (FrameData::probes), préfiltrés comme environmentMap (un niveau de mip par rugosité). Quatre
// liaisons plutôt qu'un tableau : le RHI n'a de tableaux que pour les images des matériaux.
[[vk::binding(21, 1)]] SamplerCube probeMap0;
[[vk::binding(22, 1)]] SamplerCube probeMap1;
[[vk::binding(23, 1)]] SamplerCube probeMap2;
[[vk::binding(24, 1)]] SamplerCube probeMap3;
// Entités des lots de modèles, lot après lot : l'instance i d'un appel dessine l'entité instances[i].x avec le
// matériau instances[i].y (les appels des tuiles de planète donnent directement l'indice dans draws).
[[vk::binding(6, 1)]] StructuredBuffer<uint2> instances;
// Arbres des planètes retenus pour l'image (shaders/Vegetation.slang) : deux float4 chacun, position relative à la
// caméra et taille, puis rotation (quaternion).
[[vk::binding(7, 1)]] StructuredBuffer<float4> treeInstances;
// Table de l'air entre la caméra et ce qu'elle voit (SkyRenderer, shaders/Atmosphere.slang), quand elle est dans
// l'air d'une planète.
[[vk::binding(8, 1)]] Sampler2D airRayleigh;
[[vk::binding(9, 1)]] Sampler2D airMie;
// Diffusion multiple de l'air de la planète (AtmosphereMultipleLight), pour les marches hors des tables.
[[vk::binding(20, 1)]] Sampler2D atmosphereMultiple;
// Vagues de l'océan, une texture par cascade (OceanWavesGpu) : déplacement (x, hauteur, z ; a : écume), pentes
// (d hauteur / dx, d hauteur / dz, d x / dx, d z / dz). Sans troisième cascade, la deuxième une seconde fois.
[[vk::binding(25, 1)]] Sampler2D waveDisplacement0;
[[vk::binding(26, 1)]] Sampler2D waveDisplacement1;
[[vk::binding(27, 1)]] Sampler2D waveDisplacement2;
[[vk::binding(28, 1)]] Sampler2D waveSlopes0;
[[vk::binding(29, 1)]] Sampler2D waveSlopes1;
[[vk::binding(30, 1)]] Sampler2D waveSlopes2;
// Boîtes des sommets compacts des tuiles de planète, par case (PlanetTileCompute : deux float4, TileBox).
[[vk::binding(31, 1)]] StructuredBuffer<float4> tileBoxes;
// Cartes météo des nuages (Planetology::WeatherMap), un étage par planète ; voir CloudRegion.
[[vk::binding(33, 1)]] Sampler2D weatherMap;

// Groupe 2 : tables de tous les modèles chargés (ModelCache). Images des matériaux, choisies par indice : couleurs en
// sRGB (le GPU les ramène en linéaire à la lecture), données (métal-rugosité, normales, occlusion) telles quelles.
[[vk::binding(0, 2)]] Sampler2D materialImages[];
[[vk::binding(1, 2)]] StructuredBuffer<MaterialData> materials;
[[vk::binding(2, 2)]] StructuredBuffer<MaterialLayerData> materialLayers;

// Doit correspondre à RayModelData dans ModelCache.cpp : un modèle fixe de la structure du ray tracing, de quoi
// retrouver le triangle qu'un rayon touche (reflets, Lighting.slang). Adresses basse puis haute.
struct RayModelData
{
    uint2 vertices;      // premier sommet du modèle (ModelVertex : position, normale, uv, 8 flottants)
    uint2 indices;       // indices de sa page (relatifs au premier sommet du modèle)
    uint firstGeometry;  // dans rayParts, chaque géométrie de sa structure, dans l'ordre : x premier indice, y 1 si une face
    uint firstPrimitive; // puis ses primitives, dans l'ordre des indices : x premier indice, y nombre, z matériau
    uint primitiveCount;
    uint unused;
};
// Case d'un modèle sans table (DrawData::normal[2].w) : ses reflets sont gris.
static const uint NoRayModel = 0xFFFFFFFFu;
// Masques des instances de la structure des rayons (RayTracingScene::RayMask…) : les ombres ne voient que les objets ;
// les reflets voient aussi le sol proche (RayGround), dont la forme copiée, plus grossière que celle dessinée,
// l'ombrerait lui-même.
static const uint RayMaskObjects = 0x01u;
static const uint RayMaskAll = 0xFFu;
// Bit de l'indice d'une instance du sol (MeshRenderer::RayGroundFlag) ; le reste : ses données dans draws.
static const uint RayGroundFlag = 0x800000u;
[[vk::binding(3, 2)]] StructuredBuffer<RayModelData> rayModels;
[[vk::binding(4, 2)]] StructuredBuffer<uint4> rayParts;

// Un même appel dessine des matériaux différents : l'indice peut changer d'un pixel voisin à l'autre. Mip habituel :
// cartes d'ombres et captures (imposteurs), que FSR n'agrandit pas ; pour l'image, SampleMaterialView.
float4 SampleMaterial(uint image, float2 uv)
{
    return materialImages[NonUniformResourceIndex(image)].Sample(uv);
}

// Ce qui multiplie les dérivées des UV d'une texture vue dans l'image (textureOptions). Une sonde de reflets n'est pas
// agrandie : mip habituel.
float MipScale()
{
    return probeCapture ? 1.0 : frame[0].textureOptions.x;
}

// De même pour le relief et la rugosité, réglés à part : trop fins pour un pixel, ils font scintiller les reflets.
float ReliefMipScale()
{
    return probeCapture ? 1.0 : frame[0].textureOptions.y;
}

// Avec les dérivées données : celles des UV du sommet quand les UV lues sont décalées par pixel (ParallaxUv), sans
// quoi les sauts du décalage choisiraient de petits niveaux de mip au bord des fissures.
float4 SampleMaterialGrad(uint image, float2 uv, float2 dx, float2 dy)
{
    const float scale = MipScale();
    return materialImages[NonUniformResourceIndex(image)].SampleGrad(uv, dx * scale, dy * scale);
}

// Carte de normales (et sa hauteur) ou de métal-rugosité.
float4 SampleReliefGrad(uint image, float2 uv, float2 dx, float2 dy)
{
    const float scale = ReliefMipScale();
    return materialImages[NonUniformResourceIndex(image)].SampleGrad(uv, dx * scale, dy * scale);
}

// Texture d'une surface vue dans l'image : le mip choisi pour la taille affichée, pas celle, plus petite, du rendu.
float4 SampleMaterialView(uint image, float2 uv)
{
    return SampleMaterialGrad(image, uv, ddx(uv), ddy(uv));
}

// Normale du repère tangent lue dans une carte de normales. En BC5 (ModelLoader), seuls le rouge et le vert sont gardés
// et le bleu se lit 0 : z est recalculé (normale unitaire). Une carte RGB n'a jamais un bleu à 0, ce qui voudrait dire
// une normale tournée vers l'intérieur de la surface.
float3 DecodeTangentNormal(float4 texel)
{
    float3 mapped = texel.xyz * 2.0 - 1.0;
    if (texel.z == 0.0) {
        mapped.z = sqrt(saturate(1.0 - dot(mapped.xy, mapped.xy)));
    }
    return mapped;
}

struct VertexInput
{
    [[vk::location(0)]] float3 position;
    [[vk::location(1)]] float3 normal;
    [[vk::location(2)]] float2 uv; // (0, 0) en haut à gauche de l'image, comme en glTF
};

struct SkinnedVertexInput
{
    [[vk::location(0)]] float3 position;
    [[vk::location(1)]] float3 normal;
    [[vk::location(2)]] float2 uv;
    [[vk::location(3)]] uint4 joints;    // indices des os dans le modèle
    [[vk::location(4)]] float4 weights;  // somme 1
};

// Sommet compact d'une tuile de planète (TileVertex.slang), décodé par ReadTileVertex.
struct PlanetVertexInput
{
    [[vk::location(0)]] uint4 a;
    [[vk::location(1)]] uint4 b;
};

// Les ombres n'ont besoin que de la position et du glissement (premier mot).
struct PlanetShadowInput
{
    [[vk::location(0)]] uint4 a;
};

struct VertexOutput
{
    float4 position : SV_Position;
    float3 worldPosition : POSITION; // relatif à la caméra
    float3 normal   : NORMAL;
    float2 uv       : TEXCOORD;
    nointerpolation uint draw : DRAW; // dans draws
    nointerpolation uint material : MATERIAL; // dans materials (modèles seulement)
    // Le point à l'image précédente (clip space, sans décalage), là où était l'entité et là où il serait resté
    // immobile : leur écart est le mouvement propre de l'entité (voir Motion). Nuls pour les tuiles de planète.
    float4 previousClip : PREVIOUS_CLIP;
    float4 staticClip   : STATIC_CLIP;
};

float4 Transform(float4 columns[4], float3 p)
{
    return columns[0] * p.x + columns[1] * p.y + columns[2] * p.z + columns[3];
}

// Le point p (relatif à la caméra) dans la face `face` de la sonde en cours de capture (FrameData::probeFaces).
float4 ProbeTransform(uint face, float3 p)
{
    const uint c = face * 4;
    return frame[0].probeFaces[c] * p.x + frame[0].probeFaces[c + 1] * p.y + frame[0].probeFaces[c + 2] * p.z
         + frame[0].probeFaces[c + 3];
}

// Sommet déformé par les formes de l'entité (visage, silhouette), dans le repère de son maillage, avant les os.
// `vertex` : SV_VulkanVertexID, qui compte depuis le début de la page (vertexOffset des commandes compris).
SkinnedVertexInput Morphed(SkinnedVertexInput input, uint vertex, uint draw)
{
    const float4 morph = draws[draw].ground;
    if (morph.y != 0.0) {
        const uint index = (vertex + asuint(morph.x)) * 2;
        input.position += morphDeltas[index].xyz;
        input.normal += morphDeltas[index + 1].xyz;
    }
    return input;
}

// Position et normale du sommet dans le modèle, déplacées par ses os (moyenne pondérée de leurs matrices).
void Skin(SkinnedVertexInput input, uint firstJoint, out float3 position, out float3 normal)
{
    float4 column0 = float4(0.0);
    float4 column1 = float4(0.0);
    float4 column2 = float4(0.0);
    float4 column3 = float4(0.0);
    [unroll]
    for (int k = 0; k < 4; ++k) {
        const float weight = input.weights[k];
        const uint base = (firstJoint + input.joints[k]) * 4;
        column0 += jointColumns[base + 0] * weight;
        column1 += jointColumns[base + 1] * weight;
        column2 += jointColumns[base + 2] * weight;
        column3 += jointColumns[base + 3] * weight;
    }
    position = (column0 * input.position.x + column1 * input.position.y + column2 * input.position.z + column3).xyz;
    // Les os tournent sans étirer (en pratique) : leur 3x3 convient aux normales, renormalisées au pixel.
    normal = column0.xyz * input.normal.x + column1.xyz * input.normal.y + column2.xyz * input.normal.z;
}

// drawIndex : l'indice de l'instance (SV_VulkanInstanceID), que MeshRenderer donne à chaque dessin, direct ou indirect.
VertexOutput Output(uint drawIndex, float3 position, float3 normal, float2 uv)
{
    const DrawData draw = draws[drawIndex];
    VertexOutput output;
    output.draw = drawIndex;
    output.material = 0;
    output.worldPosition = Transform(draw.world, position).xyz;
    output.position = Transform(frame[0].viewProjection, output.worldPosition);
    output.normal = draw.normal[0].xyz * normal.x + draw.normal[1].xyz * normal.y + draw.normal[2].xyz * normal.z;
    output.uv = uv;
    output.previousClip = float4(0.0);
    output.staticClip = float4(0.0);
    return output;
}

// Output, plus où était le sommet à l'image précédente (entités seulement : les planètes ne bougent pas). La pose de
// l'image précédente n'est pas gardée : le mouvement des os d'un modèle animé n'est pas compté, seulement celui de
// l'entité.
VertexOutput MovingOutput(uint drawIndex, float3 position, float3 normal, float2 uv)
{
    VertexOutput output = Output(drawIndex, position, normal, uv);
    const FrameData f = frame[0];
    output.previousClip = Transform(f.previousViewProjection, Transform(draws[drawIndex].previousWorld, position).xyz);
    output.staticClip = Transform(f.previousViewProjection, output.worldPosition + f.cameraDelta.xyz);
    return output;
}

[shader("vertex")]
VertexOutput vertexMain(VertexInput input, uint instance : SV_VulkanInstanceID)
{
    const uint2 entry = instances[instance];
    VertexOutput output = MovingOutput(entry.x, input.position, input.normal, input.uv);
    output.material = entry.y;
    return output;
}

// Capture d'une sonde (MeshRenderer::CaptureProbe) : la face params.cascade de sa texture cube, vue de son centre.
[shader("vertex")]
VertexOutput vertexProbe(VertexInput input, uint instance : SV_VulkanInstanceID)
{
    const uint2 entry = instances[instance];
    VertexOutput output = Output(entry.x, input.position, input.normal, input.uv);
    output.position = ProbeTransform(params.cascade, output.worldPosition);
    output.material = entry.y;
    return output;
}

[shader("vertex")]
VertexOutput vertexProbeSkinned(SkinnedVertexInput input, uint instance : SV_VulkanInstanceID, uint vertex : SV_VulkanVertexID)
{
    const uint2 entry = instances[instance];
    float3 position;
    float3 normal;
    Skin(Morphed(input, vertex, entry.x), asuint(draws[entry.x].normal[1].w), position, normal);
    VertexOutput output = Output(entry.x, position, normal, input.uv);
    output.position = ProbeTransform(params.cascade, output.worldPosition);
    output.material = entry.y;
    return output;
}

[shader("vertex")]
VertexOutput vertexSkinned(SkinnedVertexInput input, uint instance : SV_VulkanInstanceID, uint vertex : SV_VulkanVertexID)
{
    const uint2 entry = instances[instance];
    float3 position;
    float3 normal;
    Skin(Morphed(input, vertex, entry.x), asuint(draws[entry.x].normal[1].w), position, normal);
    VertexOutput output = MovingOutput(entry.x, position, normal, input.uv);
    output.material = entry.y;
    return output;
}

#include "Tree.slang"
#include "PlanetVertex.slang"

// Pixel de l'écran en cours (fragments) : fait tourner les lectures de la pénombre d'un pixel à l'autre. Reste à zéro
// par sommet (océan, arbres lointains) : une rotation fixe.
static float2 shadowPixel = float2(0.0);
// Ray tracing (MeshRays.slang) : les pixels opaques écrivent à part la lumière directe du soleil (sunRadiance, sortie
// SV_Target2), ombrée ensuite en rayons par RayShadows.slang. Seuls les transparents et l'eau lancent leur rayon ici
// (traceSunHere, fixé par leur programme de pixel : les autres ne contiennent pas le code du rayon).
static float3 sunDirect = float3(0.0);   // lumière directe du soleil de LightSurface
static float3 sunRadiance = float3(0.0); // la même, telle qu'elle arrive dans l'image (air, exposition)
static bool traceSunHere = false;
// Capture d'une sonde de reflets (fragmentProbe) : l'œil est au point de la capture, les reflets viennent du ciel seul
// (pas des sondes, qu'elle est en train de refaire), et la lumière sort sans pré-exposition.
static bool probeCapture = false;
// Ombre simple (fixée par le programme de pixel, herbe) : cascades proches sans recherche d'obstacles ni pénombre
// variable, pénombre la plus étroite et 4 lectures. L'herbe est trop fine et bouge trop pour qu'on voie la différence,
// et c'était une bonne part de son coût au pixel.
static bool simpleShadow = false;

// La lumière directe du soleil n'entre pas dans la couleur : écrite à part (SV_Target2), RayShadowRenderer l'ajoute
// ensuite, multipliée par la part qui arrive. L'ajouter plutôt que retirer ce qui n'arrive pas : une soustraction de
// deux grands nombres en demi-flottants laissait des restes négatifs (points magenta et verts sur un mur à l'ombre).
bool SunApart()
{
#ifdef FLUX_RAY_QUERY
    return frame[0].shadowOptions.z != 0 && !traceSunHere;
#else
    return false;
#endif
}

// 16 points répartis dans le disque unité (disque de Poisson) : lectures de la pénombre, tournées à chaque pixel.
static const float2 PoissonDisk[16] = {
    float2(-0.9420, -0.3991), float2(0.9456, -0.7689), float2(-0.0942, -0.9294), float2(0.3450, 0.2939),
    float2(-0.9159, 0.4577), float2(-0.8154, -0.8791), float2(-0.3828, 0.2768), float2(0.9748, 0.7565),
    float2(0.4432, -0.9751), float2(0.5374, -0.4737), float2(-0.2650, -0.4189), float2(0.7920, 0.1909),
    float2(-0.2419, 0.9971), float2(-0.8141, 0.9144), float2(0.1998, 0.7864), float2(0.1438, -0.1410)};

// Pénombre la plus étroite, en texels de la carte : même un obstacle posé au sol garde un bord filtré sur quatre
// texels. Sous un soleil rasant, un texel s'étire au sol (5 fois à 12°) : à 1 texel, le bord d'une plaque posée près
// du sol gardait des dents.
static const float MinPenumbraTexels = 2.0;
// La plus large qu'une carte filtre elle-même, en texels (rayon). Plus large, la pénombre est lue dans une cascade plus
// grossière (NearVisibility) : sa largeur en mètres ne dépend pas de la carte, donc pas du regard.
static const float MaxPenumbraTexels = 16.0;

// Angle de rotation des lectures de ce pixel (bruit à gradient entrelacé), décalé à chaque image quand l'anticrénelage
// temporel tourne : il moyenne le bruit en un bord lisse.
float ShadowRotation()
{
    const float2 p = shadowPixel + float(frame[0].lightCount.w % 64u) * 5.588238;
    return 6.2831853 * frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

// Un point vu par une carte d'ombre : où la lire, à quelle profondeur comparer.
struct ShadowPoint
{
    float2 uv;         // dans la texture (atlas des cascades)
    float2 low;        // bornes de la case de la cascade : les lectures n'en débordent pas sur la voisine
    float2 high;
    float2 atlasTexel; // un texel de la texture, en uv
    float z;           // profondeur du point dans la carte (0 : côté soleil)
    float texel;       // côté d'un texel, en mètres
    float depthRange;  // mètres couverts par la profondeur de la carte
    float2 slope;      // pente du plan du point : profondeur par unité d'uv (voir LocateShadow)
};

// Le point dans la cascade `cascade` (case `cell` parmi `cells` dans `map`) ; false s'il sort de sa carte.
// offset : décalage le long de la normale en texels, en plein soleil.
bool LocateShadow(Sampler2DShadow map, float2 cells, float2 cell, uint cascade, float texel, float depthRange,
                  float3 worldPosition, float3 normal, float sunFacing, float offset, out ShadowPoint p)
{
    const FrameData f = frame[0];
    // Décalé le long de la normale : un demi-texel pour les cascades proches, où la pente du plan (plus bas) et celle
    // des obstacles dessinés (depthBiasSlope) gardent une surface de sa propre ombre. Avant la pente du plan, ce
    // décalage montait à 3 texels sous un soleil rasant (70 cm dans la dernière cascade) : l'ombre d'une caisse basse
    // disparaissait au loin. Plus grand tout près du terminateur, où la pente du plan est bornée.
    const float3 offsetPosition = worldPosition + normal * texel * (offset + 2.5 * (1.0 - saturate(sunFacing / 0.1)));
    float4 m[4] = {f.cascades[cascade * 4 + 0], f.cascades[cascade * 4 + 1], f.cascades[cascade * 4 + 2],
                   f.cascades[cascade * 4 + 3]};
    const float3 light = Transform(m, offsetPosition).xyz;
    const float2 local = light.xy * 0.5 + 0.5;
    p.uv = float2(0.0);
    p.low = float2(0.0);
    p.high = float2(0.0);
    p.atlasTexel = float2(0.0);
    p.z = 0.0;
    p.texel = texel;
    p.depthRange = depthRange;
    p.slope = float2(0.0);
    if (any(local < 0.0) || any(local > 1.0) || light.z > 1.0) {
        return false;
    }
    uint width;
    uint height;
    map.GetDimensions(width, height);
    p.atlasTexel = 1.0 / float2(width, height);
    const float2 size = 1.0 / cells;
    p.low = cell * size + p.atlasTexel * 1.5;
    p.high = (cell + 1.0) * size - p.atlasTexel * 1.5;
    p.uv = clamp(cell * size + local * size, p.low, p.high);
    p.z = light.z;

    // Pente de la profondeur sur le plan du point (receiver plane) : une lecture voisine se compare à la profondeur
    // de ce plan à son endroit, pas à celle du point. Sans elle, sous un soleil rasant, le sol à quelques texels côté
    // soleil passait pour un obstacle : la recherche des obstacles trouvait toujours le sol (pénombre réduite au
    // minimum, grands obstacles lointains jamais cherchés : bord de l'ombre de la tour coupé net, largeur variable).
    // Deux directions du plan, l'une perpendiculaire au soleil, passées dans la carte, donnent sa pente.
    const float3 side = cross(normal, f.toSun.xyz);
    if (dot(side, side) > 1.0e-8) {
        const float3 across = normalize(side);
        const float3 along = cross(across, normal);
        const float3 a = (m[0] * across.x + m[1] * across.y + m[2] * across.z).xyz;
        const float3 b = (m[0] * along.x + m[1] * along.y + m[2] * along.z).xyz;
        const float det = a.x * b.y - a.y * b.x; // tend vers 0 avec sunFacing : bornée en dessous de 3°
        const float2 clipSlope = float2(a.z * b.y - b.z * a.y, a.x * b.z - b.x * a.z)
                               / (det >= 0.0 ? max(det, 1.0e-30) : min(det, -1.0e-30));
        p.slope = clipSlope * (2.0 * cells) * saturate(sunFacing / 0.05); // clip -> uv de l'atlas
    }
    return true;
}

// Obstacles dans un rayon de `radius` mètres autour du point (au plus MaxPenumbraTexels) : leur nombre parmi les
// lectures, et leur distance moyenne au point vers le soleil (mètres) dans `distance`.
float FindBlockers(Sampler2D depthMap, ShadowPoint p, float radius, float2x2 rotation, out float distance)
{
    const uint taps = max(frame[0].shadowOptions.y, 1u);
    const float texels = clamp(radius / p.texel, MinPenumbraTexels, MaxPenumbraTexels);
    float sum = 0.0;
    float count = 0.0;
    for (uint i = 0; i < taps; ++i) {
        const float2 at = clamp(p.uv + mul(rotation, PoissonDisk[i * 16 / taps]) * (texels * p.atlasTexel), p.low, p.high);
        const float depth = depthMap.SampleLevel(at, 0.0).r;
        if (depth < p.z + dot(p.slope, at - p.uv)) {
            sum += depth;
            count += 1.0;
        }
    }
    // Un obstacle plus loin que la carte n'en couvre y est aplati à 0 (depth clamp) : distance sous-estimée, au pire
    // une pénombre un peu étroite.
    distance = count > 0.0 ? (p.z - sum / count) * p.depthRange : 0.0;
    return count;
}

// Part de lumière filtrée sur une pénombre de rayon `penumbra` mètres (bornée en texels de la carte).
float FilterShadow(Sampler2DShadow map, ShadowPoint p, float penumbra, float2x2 rotation)
{
    const uint taps = simpleShadow ? min(max(frame[0].shadowOptions.y, 1u), 4u) : max(frame[0].shadowOptions.y, 1u);
    const float texels = clamp(penumbra / p.texel, MinPenumbraTexels, MaxPenumbraTexels);
    float lit = 0.0;
    for (uint i = 0; i < taps; ++i) {
        const float2 at = clamp(p.uv + mul(rotation, PoissonDisk[i * 16 / taps]) * (texels * p.atlasTexel), p.low, p.high);
        lit += map.SampleCmpLevelZero(at, p.z + dot(p.slope, at - p.uv)); // compare 2 x 2 texels, filtrés
    }
    return lit / float(taps);
}

float2x2 ShadowRotationMatrix()
{
    const float angle = ShadowRotation();
    return float2x2(cos(angle), -sin(angle), sin(angle), cos(angle));
}

// Part de la lumière du soleil vue par la cascade `cascade` (cases de `cells` x 1 ou 2 x 2 dans `map`, celle-ci en
// `cell`) ; négatif si le point sort de sa carte. Pénombre comme sous un vrai soleil (PCSS) : nette au contact de
// l'obstacle, plus large à mesure qu'il s'éloigne (distance obstacle-sol x tangente du rayon apparent du soleil).
// Sert au relief au loin ; les cascades proches passent par NearVisibility.
float CascadeVisibility(Sampler2DShadow map, Sampler2D depthMap, float2 cells, float2 cell, uint cascade, float texel,
                        float depthRange, float maxBlocker, float3 worldPosition, float3 normal, float sunFacing)
{
    ShadowPoint p;
    // Le relief des cartes du relief est dessiné avec des tuiles plus grossières que celles vues, et gardé plusieurs
    // images : le sol vu s'écarte de celui de la carte de plus d'un demi-texel (taches d'ombre sur les collines avec
    // 0,5). Deux texels, comme avant la pente du plan (#283) ; leurs texels de plusieurs mètres n'ombrent que le relief.
    if (!LocateShadow(map, cells, cell, cascade, texel, depthRange, worldPosition, normal, sunFacing, 2.0, p)) {
        return -1.0;
    }
    const float tanSun = frame[0].toSun.w;
    const float2x2 rotation = ShadowRotationMatrix();
    float distance;
    if (FindBlockers(depthMap, p, maxBlocker * tanSun, rotation, distance) == 0.0) {
        return 1.0; // aucun obstacle : en pleine lumière, sans filtrer
    }
    return FilterShadow(map, p, distance * tanSun, rotation);
}

// Distance obstacle-sol la plus grande dont la pénombre est cherchée (mètres) : objets (une tour, une station à
// quelques centaines de mètres), puis relief (une montagne à quelques kilomètres). Au-delà, la pénombre reste celle
// de cette distance.
static const float NearMaxBlocker = 500.0;
static const float TerrainMaxBlocker = 3000.0;

// Ombre du relief, tranche `slice` (0 : jusqu'à 3 km, 1 : jusqu'à 40 km) ; négatif hors de sa carte.
float TerrainSlice(uint slice, float3 worldPosition, float3 normal, float sunFacing)
{
    const FrameData f = frame[0];
    const float texel = slice == 0 ? f.terrainCascades.z : f.terrainCascades.w;
    const float depthRange = slice == 0 ? f.terrainDepthRanges.x : f.terrainDepthRanges.y;
    return CascadeVisibility(terrainShadowMap, terrainShadowDepth, float2(2.0, 1.0), float2(float(slice), 0.0), 4 + slice,
                             texel, depthRange, TerrainMaxBlocker, worldPosition, normal, sunFacing);
}

// Ombre du relief. La tranche est choisie par la distance à la caméra, pas par la profondeur devant elle : un point
// garde la même carte quand la caméra tourne (sinon, ses ombres changeaient de finesse et de décalage selon le
// regard). Fondu dans la tranche suivante sur le dernier dixième ; l'autre carte si le point sort de la sienne.
float TerrainVisibility(float3 worldPosition, float3 normal, float sunFacing)
{
    const FrameData f = frame[0];
    const float distance = length(worldPosition);
    if (distance > f.terrainCascades.y) {
        return 1.0; // trop loin : pas d'ombre
    }
    const uint slice = distance > f.terrainCascades.x ? 1 : 0;
    const float end = slice == 0 ? f.terrainCascades.x : f.terrainCascades.y;
    float lit = TerrainSlice(slice, worldPosition, normal, sunFacing);
    if (lit < 0.0) {
        lit = TerrainSlice(1 - slice, worldPosition, normal, sunFacing);
        return lit < 0.0 ? 1.0 : lit;
    }
    const float fade = saturate((end - distance) / (0.1 * end));
    if (fade >= 1.0) {
        return lit;
    }
    float next = 1.0;
    if (slice == 0) {
        next = TerrainSlice(1, worldPosition, normal, sunFacing);
        next = next < 0.0 ? lit : next;
    }
    return lerp(next, lit, fade);
}

// Ombre des arbres au loin (cascades 6 et 7, côte à côte, centrées sur la caméra et choisies par la distance comme le
// relief), à partir du dernier dixième de la dernière cascade proche, où celle-ci s'efface. Pénombre fixe la plus
// étroite (les arbres touchent le sol qu'ils ombrent) ; négatif hors de la carte.
float ForestSlice(uint slice, float3 worldPosition, float3 normal, float sunFacing)
{
    const FrameData f = frame[0];
    ShadowPoint p;
    if (!LocateShadow(forestShadowMap, float2(2.0, 1.0), float2(float(slice), 0.0), 6 + slice, f.forestTexels[slice], 1.0,
                      worldPosition, normal, sunFacing, 2.0, p)) {
        return -1.0;
    }
    return FilterShadow(forestShadowMap, p, 0.0, ShadowRotationMatrix());
}

// 1 au-delà de la portée ou sans forêt.
float ForestVisibility(float depth, float3 worldPosition, float3 normal, float sunFacing)
{
    const FrameData f = frame[0];
    const float distance = length(worldPosition);
    if (f.forestCascade.w == 0.0 || depth < f.forestCascade.x || distance > f.forestCascade.z) {
        return 1.0;
    }
    float lit;
    if (distance > f.forestCascade.y) {
        lit = ForestSlice(1, worldPosition, normal, sunFacing);
    } else {
        lit = ForestSlice(0, worldPosition, normal, sunFacing);
        // Dernier dixième de la première carte : fondu vers la seconde, sans marche visible.
        const float fade = saturate((f.forestCascade.y - distance) / (0.1 * f.forestCascade.y));
        if (fade < 1.0 && f.forestCascade.y < f.forestCascade.z) {
            const float next = ForestSlice(1, worldPosition, normal, sunFacing);
            lit = lerp(next < 0.0 ? lit : next, lit, fade);
        }
    }
    // Près de la portée, les arbres rapetissent jusqu'à disparaître : leur ombre aussi.
    return lit < 0.0 ? 1.0 : lerp(1.0, lit, saturate((f.forestCascade.z - distance) / (0.1 * f.forestCascade.z)));
}

// Une cascade proche lue au point : false s'il sort de sa carte.
bool LocateNear(uint cascade, float3 worldPosition, float3 normal, float sunFacing, out ShadowPoint p)
{
    const FrameData f = frame[0];
    return LocateShadow(shadowMap, float2(2.0), float2(float(cascade % 2), float(cascade / 2)), cascade,
                        f.cascadeTexels[cascade], f.cascadeDepthRanges[cascade], worldPosition, normal, sunFacing, 0.5, p);
}

// Ombre des cascades proches, avec sa pénombre (PCSS). `used` dit quelle cascade a filtré (4 : aucune) ; négatif hors
// de toutes. La cascade du point (sa tranche, ou la suivante s'il sort de sa carte, gardée d'une image précédente)
// cherche les petits obstacles proches ; une cascade assez grossière pour couvrir NearMaxBlocker cherche les grands et
// lointains (une tour à 300 m : plus d'un mètre de pénombre). La pénombre se filtre ensuite dans la plus fine qui la
// contient : sa largeur en mètres est la même quelle que soit la tranche, donc quel que soit le regard (avant, chaque
// carte la bornait à sa propre taille, et le bord d'une grande ombre changeait de flou en tournant la caméra).
float NearVisibility(float3 worldPosition, float3 normal, float sunFacing, float depth, out uint used)
{
    const FrameData f = frame[0];
    used = 4;
    uint fine = 0;
    while (fine < 4 && depth > f.cascadeEnds[fine]) {
        ++fine;
    }
    // Sur le dernier quart de la tranche, une part croissante des pixels lit déjà la suivante (tirage par pixel,
    // moyenné par l'anticrénelage temporel) : le bord d'une petite ombre, filtré sur au moins MinPenumbraTexels de sa
    // carte, s'élargit en fondu au lieu d'une coupure nette à la limite (plaque à 5 cm : 4 px puis 13 px).
    if (fine < 3) {
        const float start = fine == 0 ? 0.0 : f.cascadeEnds[fine - 1];
        const float blend = saturate((depth - lerp(start, f.cascadeEnds[fine], 0.75)) / (0.25 * (f.cascadeEnds[fine] - start)));
        if (ShadowRotation() * (1.0 / 6.2831853) < blend) {
            ++fine;
        }
    }
    ShadowPoint finePoint;
    while (fine < 4 && !LocateNear(fine, worldPosition, normal, sunFacing, finePoint)) {
        ++fine;
    }
    if (fine >= 4) {
        return -1.0;
    }
    const float2x2 rotation = ShadowRotationMatrix();
    if (simpleShadow) {
        used = fine;
        return FilterShadow(shadowMap, finePoint, 0.0, rotation);
    }
    const float tanSun = f.toSun.w;
    const float reach = NearMaxBlocker * tanSun; // pénombre la plus large cherchée (rayon, mètres)

    float distance;
    float found = FindBlockers(shadowDepth, finePoint, reach, rotation, distance);
    // Les grands obstacles lointains, dans la première cascade dont MaxPenumbraTexels couvrent `reach`.
    if (found == 0.0 && reach > MaxPenumbraTexels * finePoint.texel) {
        for (uint coarse = fine + 1; coarse < 4; ++coarse) {
            ShadowPoint coarsePoint;
            if ((reach <= MaxPenumbraTexels * f.cascadeTexels[coarse] || coarse == 3)
                && LocateNear(coarse, worldPosition, normal, sunFacing, coarsePoint)) {
                found = FindBlockers(shadowDepth, coarsePoint, reach, rotation, distance);
                break;
            }
        }
    }
    if (found == 0.0) {
        used = fine;
        return 1.0; // aucun obstacle : en pleine lumière, sans filtrer
    }

    // Pénombre filtrée dans la plus fine des cascades qui la contient. Un obstacle plus loin que NearMaxBlocker
    // (aplati devant la carte, distance inconnue) prend la pénombre de NearMaxBlocker, la même quel que soit le regard.
    const float penumbra = min(distance, NearMaxBlocker) * tanSun;
    for (uint c = fine; c < 4; ++c) {
        ShadowPoint p = finePoint;
        if (c != fine && !LocateNear(c, worldPosition, normal, sunFacing, p)) {
            continue;
        }
        if (penumbra <= MaxPenumbraTexels * p.texel || c == 3) {
            used = c;
            return FilterShadow(shadowMap, p, penumbra, rotation);
        }
    }
    used = fine;
    return FilterShadow(shadowMap, finePoint, penumbra, rotation);
}

// Part de la lumière du soleil qui atteint ce point (0 : dans l'ombre, 1 : éclairé). Jusqu'à 200 m devant la caméra,
// le plus sombre des cascades proches (objets, arbres et sol, obstacles à 300 m au plus) et du relief (montagnes plus
// loin vers le soleil) ; au-delà, le relief jusqu'à 40 km et les arbres jusqu'à leur portée.
float SunVisibility(float3 worldPosition, float3 normal, float sunFacing)
{
    const FrameData f = frame[0];
    const float depth = dot(worldPosition, f.cameraForward.xyz);
    float terrain = min(TerrainVisibility(worldPosition, normal, sunFacing),
                        ForestVisibility(depth, worldPosition, normal, sunFacing));
#ifdef FLUX_RAY_QUERY
    if (f.shadowOptions.z != 0 && traceSunHere && terrain > 0.0) {
        terrain = min(terrain, TracedSunVisibility(worldPosition, normal));
    }
#endif
    if (depth > f.cascadeEnds[3]) {
        return terrain;
    }
    uint used;
    float lit = NearVisibility(worldPosition, normal, sunFacing, depth, used);
    lit = lit < 0.0 ? 1.0 : lit;
    lit = lerp(1.0, lit, saturate((f.cascadeEnds[3] - depth) / (0.1 * f.cascadeEnds[3])));
    return min(lit, terrain);
}

#ifdef FLUX_RAY_QUERY
// Plus loin, pas de rayon : l'ombre d'un objet sur un point à 20 km ne se voit plus.
static const float MaxTracedShadow = 20000.0;

// Lumière du soleil vue à travers les modèles fixes opaques (0 ou 1) : un rayon vers un point du disque du soleil, tiré
// à chaque pixel et à chaque image (bruit à gradient entrelacé, comme ShadowRotation). L'anticrénelage temporel en fait
// une pénombre : nette au contact, large loin de l'obstacle, comme sous le vrai soleil. Les géométries à seuil d'alpha
// (grilles, feuilles) ne sont pas opaques dans la structure : elles restent dans les cascades.
float TracedSunVisibility(float3 worldPosition, float3 normal)
{
    const FrameData f = frame[0];
    const float distance = length(worldPosition);
    if (distance > MaxTracedShadow) {
        return 1.0;
    }
    const float angle = ShadowRotation();
    const float2 p = shadowPixel.yx + float(frame[0].lightCount.w % 64u) * 7.123617;
    const float radius = sqrt(frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715)))));
    const float3 toSun = f.toSun.xyz;
    const float3 side = normalize(abs(toSun.y) < 0.9 ? cross(toSun, float3(0.0, 1.0, 0.0)) : cross(toSun, float3(1.0, 0.0, 0.0)));
    const float3 up = cross(side, toSun);
    const float2 disk = radius * float2(cos(angle), sin(angle)) * f.toSun.w;
    RayDesc ray;
    // Départ décalé le long de la normale : la surface ne se touche pas elle-même (normales lissées d'un modèle
    // anguleux, précision des positions relatives à la caméra, qui baisse avec la distance).
    ray.Origin = worldPosition + normal * (0.01 + 2.0e-5 * distance);
    ray.Direction = normalize(toSun + side * disk.x + up * disk.y);
    ray.TMin = 0.0;
    ray.TMax = MaxTracedShadow;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_CULL_NON_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    query.TraceRayInline(sceneStructure, 0, RayMaskObjects, ray);
    query.Proceed();
    return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 0.0 : 1.0;
}
#endif

// Vue de débogage (FrameData::shadowOptions.x) : teinte de la carte d'ombre que lit ce point.
float3 CascadeDebugTint(float3 worldPosition, float3 normal, float sunFacing)
{
    const FrameData f = frame[0];
    const float depth = dot(worldPosition, f.cameraForward.xyz);
    if (depth <= f.cascadeEnds[3]) {
        uint used;
        NearVisibility(worldPosition, normal, sunFacing, depth, used);
        const float3 near[4] = {float3(1.0, 0.25, 0.25), float3(0.25, 1.0, 0.25), float3(0.3, 0.45, 1.0), float3(1.0, 1.0, 0.25)};
        if (used < 4) {
            return near[used];
        }
    }
    const float distance = length(worldPosition);
    if (distance <= f.terrainCascades.y) {
        return distance > f.terrainCascades.x ? float3(0.25, 1.0, 1.0) : float3(1.0, 0.3, 1.0);
    }
    return float3(0.5);
}

// Surface vue en un pixel, de quoi l'éclairer (BRDF de Cook-Torrance : GGX, Smith, Schlick, comme glTF).
struct Surface
{
    float3 normal;     // unitaire, vers l'œil pour une face arrière double face
    float3 toEye;      // unitaire
    float3 diffuse;    // couleur diffuse (zéro pour un métal)
    float3 f0;         // reflet vu de face : 4 % pour un isolant, la couleur de base pour un métal
    float roughness;   // perçue, de 0 (miroir) à 1 (mat)
};

static const float Pi = 3.14159265;

// Lumière renvoyée vers l'œil par une lumière qui arrive de `toLight` avec l'éclairement `light` (perpendiculaire).
// Multipliée par pi : une surface blanche mate face à une lumière 1 renvoie 1, comme l'ancien éclairage diffus.
float3 Shade(Surface s, float3 toLight, float3 light)
{
    const float nl = dot(s.normal, toLight);
    if (nl <= 0.0) {
        return float3(0.0);
    }
    const float3 h = normalize(toLight + s.toEye);
    const float nv = max(dot(s.normal, s.toEye), 1.0e-4);
    const float nh = saturate(dot(s.normal, h));
    const float vh = saturate(dot(s.toEye, h));
    // Une rugosité nulle donnerait un reflet infiniment fin (et des pixels qui scintillent) : un plancher.
    const float alpha = max(s.roughness * s.roughness, 0.002);
    const float a2 = alpha * alpha;
    const float d = nh * nh * (a2 - 1.0) + 1.0;
    const float distribution = a2 / (Pi * d * d);
    // Visibilité de Smith corrélée (masquage de la lumière et du regard par les microfacettes), divisée par 4 nl nv.
    const float visibility = 0.5 / (nl * sqrt(nv * nv * (1.0 - a2) + a2) + nv * sqrt(nl * nl * (1.0 - a2) + a2));
    const float3 fresnel = s.f0 + (1.0 - s.f0) * pow(1.0 - vh, 5.0);
    const float3 specular = fresnel * (distribution * visibility * Pi);
    return (s.diffuse * (1.0 - fresnel) + specular) * light * nl;
}


// Feuillage : ses normales sont celles de la couronne, pas des feuilles. Le reflet de Cook-Torrance n'y a pas de
// sens, et à contre-jour (lumière derrière la carte, vue rasante) son Fresnel tend vers 1 : les feuilles viraient au
// blanc. Diffus seulement, et la face à l'ombre reçoit la lumière qui traverse, de la couleur de la feuille.
// leaves (VegetationComponent) : x, éclairage enveloppant (la lumière déborde au-delà de la face éclairée : les
// feuilles sont inclinées dans tous les sens autour de la normale de la couronne, qui n'est qu'une moyenne) ; y, part
// du soleil qui traverse une feuille vue à contre-jour (feuilles réelles : 10 à 30 %, plus ici car la couronne en
// couches renvoie aussi la lumière entre ses feuilles).
float3 ShadeFoliage(Surface s, float3 toLight, float3 light, float2 leaves)
{
    const float nl = dot(s.normal, toLight);
    const float front = saturate((nl + leaves.x) / (1.0 + leaves.x));
    return s.diffuse * light * max(front, -nl * leaves.y);
}

// Lumière ambiante et reflets, venus du ciel : la lumière diffuse est la texture du ciel très réduite (une moyenne
// du côté vers lequel la surface est tournée) ; le reflet la lit dans la direction réfléchie, d'autant plus floue
// que la surface est rugueuse. La part du reflet vient de l'approximation de Karis (pré-intégration de la BRDF).
// Volume intérieur où se trouve ce point : son poids (0 dehors, 1 bien dedans, fondu près des bords) et sa lumière.
float InteriorAt(float3 worldPosition, out float3 interiorLight)
{
    const FrameData f = frame[0];
    float inside = 0.0;
    interiorLight = float3(0.0);
    for (uint i = 0; i < f.lightCount.y; ++i) {
        const InteriorData volume = f.interiors[i];
        const float3 local = float3(dot(volume.axes[0].xyz, worldPosition) + volume.axes[0].w,
                                    dot(volume.axes[1].xyz, worldPosition) + volume.axes[1].w,
                                    dot(volume.axes[2].xyz, worldPosition) + volume.axes[2].w);
        // Distance au bord le plus proche, positive dedans. La boîte entière compte (sol et murs posés sur ses faces) ;
        // le fondu se fait dehors, sur halfSize.w mètres.
        const float3 margin = volume.halfSize.xyz - abs(local);
        const float weight = saturate(1.0 + min(margin.x, min(margin.y, margin.z)) / volume.halfSize.w);
        if (weight > inside) {
            inside = weight;
            interiorLight = volume.ambient.rgb;
        }
    }
    return inside;
}

float3 SampleProbe(uint index, float3 direction, float mip)
{
    switch (index) {
        case 0: return probeMap0.SampleLevel(direction, mip).rgb;
        case 1: return probeMap1.SampleLevel(direction, mip).rgb;
        case 2: return probeMap2.SampleLevel(direction, mip).rgb;
        default: return probeMap3.SampleLevel(direction, mip).rgb;
    }
}

// Sonde de reflets où se trouve ce point (la plus en dedans de sa boîte) : son poids (0 dehors, 1 au-delà du fondu
// depuis les bords), son reflet dans `direction` et sa lumière diffuse autour de `normal`. Le reflet est recalé sur la
// boîte (correction de parallaxe) : le rayon réfléchi part du point, touche un mur de la boîte, et c'est ce point du
// mur qu'on lit, vu du centre de la capture. Juste pour une pièce dont les murs sont ceux de la boîte, approché
// ailleurs. Diffus : le niveau le plus flou (rugosité 1), proche de la moyenne pondérée par le cosinus.
float ProbeAt(float3 worldPosition, float3 direction, float3 normal, float mip, out float3 specular, out float3 diffuse)
{
    specular = float3(0.0);
    diffuse = float3(0.0);
    const FrameData f = frame[0];
    if (probeCapture) {
        return 0.0;
    }
    float best = 0.0;
    uint chosen = 0;
    for (uint i = 0; i < f.probeOptions.x; ++i) {
        const ProbeData probe = f.probes[i];
        const float3 local = float3(dot(probe.axes[0].xyz, worldPosition) + probe.axes[0].w,
                                    dot(probe.axes[1].xyz, worldPosition) + probe.axes[1].w,
                                    dot(probe.axes[2].xyz, worldPosition) + probe.axes[2].w);
        const float3 margin = probe.halfSize.xyz - abs(local);
        const float weight = saturate(min(margin.x, min(margin.y, margin.z)) / probe.halfSize.w);
        if (weight > best) {
            best = weight;
            chosen = i;
        }
    }
    if (best <= 0.0) {
        return 0.0;
    }
    const ProbeData probe = f.probes[chosen];
    const float3 local = float3(dot(probe.axes[0].xyz, worldPosition) + probe.axes[0].w,
                                dot(probe.axes[1].xyz, worldPosition) + probe.axes[1].w,
                                dot(probe.axes[2].xyz, worldPosition) + probe.axes[2].w);
    const float3 localDirection = float3(dot(probe.axes[0].xyz, direction), dot(probe.axes[1].xyz, direction),
                                         dot(probe.axes[2].xyz, direction));
    // Sortie de la boîte le long du rayon : le plus proche des trois plans vers lesquels il va.
    const float3 safe = select(abs(localDirection) > 1.0e-6, localDirection, float3(1.0e-6));
    const float3 exits = (sign(safe) * probe.halfSize.xyz - local) / safe;
    const float distance = max(min(exits.x, min(exits.y, exits.z)), 0.0);
    specular = SampleProbe(chosen, worldPosition + direction * distance - probe.origin.xyz, mip) * probe.origin.w;
    diffuse = SampleProbe(chosen, normal, f.environment.z) * probe.origin.w;
    return best;
}

// Reflet de l'environnement du dernier appel d'Ambient, que Lighting.slang remplace par un rayon (TracedReflection) :
// sa direction, la lumière lue sans la sonde (ciel ou volume intérieur) et avec elle, et leur poids dans la lumière
// renvoyée (Fresnel et occlusion compris).
static float3 ambientReflectDirection = float3(0.0, 1.0, 0.0);
static float3 ambientSkySpecular = float3(0.0);
static float3 ambientSpecular = float3(0.0);
static float3 ambientSpecularWeight = float3(0.0);
static float3 ambientSpecularColor = float3(0.0); // le même poids, sans l'occlusion

// specularOcclusion : part des reflets gardée, si elle diffère de `occlusion` (négative : la même ; Lighting.slang la tire
// de l'occlusion ambiante de l'écran).
float3 Ambient(Surface s, float3 worldPosition, float occlusion, float inside, float3 interiorLight, float skyScale,
               float specularOcclusion = -1.0)
{
    const FrameData f = frame[0];
    const float sky = f.environment.x * skyScale;
    // Dans un volume intérieur, la lumière du volume remplace celle du ciel (fondue près des bords).
    float3 diffuseLight = lerp(irradianceMap.SampleLevel(s.normal, 0.0).rgb * sky, interiorLight, inside);
    const float3 reflected = reflect(-s.toEye, s.normal);
    // Rugueux : la direction du reflet glisse vers la normale (le lobe s'élargit autour d'elle).
    const float3 reflectDirection = normalize(lerp(reflected, s.normal, s.roughness * s.roughness));
    const float mip = s.roughness * f.environment.z;
    float3 specularLight = lerp(environmentMap.SampleLevel(reflectDirection, mip).rgb * sky, interiorLight, inside);
    ambientSkySpecular = specularLight;
    ambientReflectDirection = reflectDirection;
    // Dans une sonde, ce qu'elle a vu remplace le ciel et le volume intérieur : la pièce et ses objets, éclairés.
    float3 probeSpecular;
    float3 probeDiffuse;
    const float probe = ProbeAt(worldPosition, reflectDirection, s.normal, mip, probeSpecular, probeDiffuse);
    specularLight = lerp(specularLight, probeSpecular, probe);
    ambientSpecular = specularLight;
    diffuseLight = lerp(diffuseLight, probeDiffuse, probe);
    const float nv = saturate(dot(s.normal, s.toEye));
    const float4 c0 = float4(-1.0, -0.0275, -0.572, 0.022);
    const float4 c1 = float4(1.0, 0.0425, 1.04, -0.04);
    const float4 r = s.roughness * c0 + c1;
    const float a004 = min(r.x * r.x, exp2(-9.28 * nv)) * r.x + r.y;
    const float2 scaleBias = float2(-1.04, 1.04) * a004 + r.zw;
    const float3 specular = s.f0 * scaleBias.x + scaleBias.y;
    ambientSpecularColor = specular;
    ambientSpecularWeight = specular * (specularOcclusion < 0.0 ? occlusion : specularOcclusion);
    return s.diffuse * diffuseLight * occlusion + specularLight * ambientSpecularWeight;
}

// Lumière renvoyée vers l'œil par les lumières de la scène (ponctuelles et spots) : leur intensité (l'éclairement à
// 1 m, LightComponent::lumens) divisée par le carré de la distance, comme une vraie ampoule, sans descendre sous
// 10 cm (la taille d'une ampoule : pas d'infini contre la surface), puis éteinte en douceur à leur portée (le fondu
// de Karis, Unreal 2013).
float3 SceneLights(float3 worldPosition, Surface s)
{
    float3 sum = float3(0.0);
    const uint count = frame[0].lightCount.x;
    for (uint i = 0; i < count; ++i) {
        const LightData light = lights[i];
        const float3 toLight = light.positionRange.xyz - worldPosition;
        const float distanceSquared = dot(toLight, toLight);
        const float range = light.positionRange.w;
        if (distanceSquared >= range * range) {
            continue;
        }
        const float distance = sqrt(distanceSquared);
        const float3 direction = toLight / max(distance, 1.0e-4);
        if (dot(s.normal, direction) <= 0.0) {
            continue;
        }
        const float ratio = distanceSquared / (range * range);
        const float window = saturate(1.0 - ratio * ratio);
        float attenuation = window * window / max(distanceSquared, 0.01);
        if (light.color.w > 0.5) {
            // Spot : plein dans le cœur du cône, fondu vers son bord.
            const float cosine = dot(-direction, light.direction.xyz);
            const float edge = saturate((cosine - light.direction.w) * light.spot.x);
            attenuation *= edge * edge;
        }
        sum += Shade(s, direction, light.color.rgb * attenuation);
    }
    return sum;
}

// Normale de la carte de normales, sans tangentes dans les sommets : le repère tangent est retrouvé au pixel par
// les dérivées de la position et des UV (« cotangent frame » de Schüler). Marche aussi avec des UV en miroir.
// tangent et bitangent reçoivent ce repère, mis à l'échelle de la plus longue ; false si les UV sont dégénérées.
bool CotangentFrame(float3 normal, float3 worldPosition, float2 uv, out float3 tangent, out float3 bitangent)
{
    const float3 dp1 = ddx(worldPosition);
    const float3 dp2 = ddy(worldPosition);
    const float2 duv1 = ddx(uv);
    const float2 duv2 = ddy(uv);
    const float3 dp2perp = cross(dp2, normal);
    const float3 dp1perp = cross(normal, dp1);
    // glTF : v des UV vers le bas de l'image, la bitangente de la carte vers son haut.
    tangent = dp2perp * duv1.x + dp1perp * duv2.x;
    bitangent = -(dp2perp * duv1.y + dp1perp * duv2.y);
    const float lengthSquared = max(dot(tangent, tangent), dot(bitangent, bitangent));
    if (lengthSquared <= 1.0e-20) {
        return false; // UV dégénérées (toutes égales) : pas de relief
    }
    const float scale = rsqrt(lengthSquared);
    tangent *= scale;
    bitangent *= scale;
    return true;
}

// uv : celles du sommet, qui donnent le repère et les dérivées ; sampleUv : où lire la carte (relief creusé).
float3 PerturbNormal(MaterialData material, float3 normal, float3 worldPosition, float2 uv, float2 sampleUv)
{
    float3 mapped = DecodeTangentNormal(SampleReliefGrad(material.normalImage, sampleUv, ddx(uv), ddy(uv)));
    mapped.xy *= material.normalScale;
    float3 tangent;
    float3 bitangent;
    if (!CotangentFrame(normal, worldPosition, uv, tangent, bitangent)) {
        return normal;
    }
    return normalize(tangent * mapped.x + bitangent * mapped.y + normal * mapped.z);
}

// Relief creusé (parallax occlusion mapping) : le rayon de l'œil descend par pas dans la hauteur (alpha de la carte
// de normales, clair : en relief) jusqu'à toucher le fond ; les images sont ensuite lues à ce point. Les fissures de
// l'écorce se creusent et se cachent l'une l'autre de biais, sans un triangle de plus ; le contour reste lisse.
// Effacé entre ParallaxFadeStart et ParallaxFadeEnd (m) : au-delà, un pixel couvre déjà plusieurs fissures.
static const float ParallaxFadeStart = 15.0;
static const float ParallaxFadeEnd = 25.0;

float2 ParallaxUv(MaterialData material, float3 normal, float3 worldPosition, float2 uv)
{
    // Repère et dérivées pris avant toute branche par pixel : les lectures de la boucle passent par SampleGrad.
    float3 tangent;
    float3 bitangent;
    const bool framed = CotangentFrame(normal, worldPosition, uv, tangent, bitangent);
    const float2 dx = ddx(uv);
    const float2 dy = ddy(uv);
    const float range = length(worldPosition);
    const float depth = material.parallaxDepth * saturate((ParallaxFadeEnd - range) / (ParallaxFadeEnd - ParallaxFadeStart));
    if (!framed || depth <= 0.0) {
        return uv;
    }
    // Vers l'œil dans le repère de la carte (bitangente vers le haut de l'image : v des UV décroît).
    const float3 toEye = -worldPosition / max(range, 1.0e-4);
    const float3 local = float3(dot(toEye, tangent), dot(toEye, bitangent), dot(toEye, normal));
    const float facing = max(local.z, 0.25); // de biais, le décalage reste borné
    const float2 shift = local.xy / facing * depth;
    const float2 stride = float2(-shift.x, shift.y);
    // Plus de pas de biais, où le rayon traverse plus de relief.
    const int steps = int(lerp(16.0, 6.0, saturate(local.z)));
    const float layer = 1.0 / float(steps);
    float rayDepth = 0.0;
    float2 at = uv;
    float surfaceDepth = 1.0 - SampleReliefGrad(material.normalImage, at, dx, dy).a;
    if (surfaceDepth <= 0.0) {
        return uv; // au sommet du relief : rien ne cache ce point
    }
    float gapBefore = surfaceDepth; // > 0 tant que le rayon est au-dessus de la surface
    for (int i = 0; i < steps && rayDepth < surfaceDepth; ++i) {
        gapBefore = surfaceDepth - rayDepth;
        at += stride * layer;
        rayDepth += layer;
        surfaceDepth = 1.0 - SampleReliefGrad(material.normalImage, at, dx, dy).a;
    }
    // Entre les deux derniers pas, là où le rayon croise la surface (interpolation linéaire) ; sans croisement (pas
    // épuisés), le dernier point.
    const float gapAfter = surfaceDepth - rayDepth;
    const float back = gapAfter < 0.0 ? gapAfter / (gapAfter - gapBefore) : 0.0;
    return at - stride * layer * back;
}

// Une couche lue sans répétition visible, comme les matières du sol des planètes (SampleGroundNoRepeat) : pavage en
// triangles fondus, à chaque sommet l'image tournée (jusqu'à layer.rotation) et décalée au hasard ; le plus faible des
// trois poids est retiré des autres, d'où une ou deux lectures le plus souvent. Normale ramenée dans le repère des UV
// (rotation inverse) puis rangée comme dans l'image (rouge-vert entre 0 et 1).
void LayerNoRepeat(out float4 color, out float4 data, MaterialLayerData layer, float2 uv, float2 gx, float2 gy, uint seed)
{
    const float bf = uv.y / GroundTriangleHeight;
    const float af = uv.x / GroundTriangleSide - 0.5 * bf;
    const int2 base = int2(floor(float2(af, bf)));
    const float2 f = float2(af, bf) - float2(base);
    const bool upper = f.x + f.y > 1.0;
    const int2 v0 = base + (upper ? int2(1, 1) : int2(0, 0));
    const int2 v1 = base + (upper ? int2(0, 1) : int2(1, 0));
    const int2 v2 = base + (upper ? int2(1, 0) : int2(0, 1));
    float3 w = upper ? float3(f.x + f.y - 1.0, 1.0 - f.x, 1.0 - f.y) : float3(1.0 - f.x - f.y, f.x, f.y);
    w = pow(max(w, 0.0), GroundBlendSharpness);
    w = max(w - min(w.x, min(w.y, w.z)), 0.0) + 1.0e-6;
    w /= w.x + w.y + w.z;
    color = float4(0.0);
    data = float4(0.0);
    float kept = 0.0;
    [unroll]
    for (int i = 0; i < 3; ++i) {
        if (w[i] > GroundMinimumWeight) {
            const int2 v = i == 0 ? v0 : i == 1 ? v1 : v2;
            const uint variant = uint(v.x) * 0x9e3779b1U ^ GroundHash(uint(v.y) + 101u + seed * 0x632be5abU);
            const float2 random = GroundRandom(variant * 0x68e31da4U + 17u);
            const float angle = (random.x * 2.0 - 1.0) * layer.rotation;
            const float c = cos(angle);
            const float s = sin(angle);
            const float2x2 rotation = float2x2(c, -s, s, c);
            const float2 at = mul(rotation, uv) + GroundRandom(variant * 0xb5297a4dU + 71u);
            const float2 rgx = mul(rotation, gx);
            const float2 rgy = mul(rotation, gy);
            const float4 c4 = materialImages[NonUniformResourceIndex(layer.colorImage)].SampleGrad(at, rgx * MipScale(), rgy * MipScale());
            float4 d4 = materialImages[NonUniformResourceIndex(layer.dataImage)].SampleGrad(at, rgx * ReliefMipScale(), rgy * ReliefMipScale());
            d4.rg = mul(d4.rg * 2.0 - 1.0, rotation) * 0.5 + 0.5; // transposée : rotation inverse
            color += c4 * w[i];
            data += d4 * w[i];
            kept += w[i];
        }
    }
    color /= kept;
    data /= kept;
}

// Matière d'une surface pendant le mélange des couches.
struct LayeredSurface
{
    float3 color;
    float metallic;
    float roughness;
    float3 detail; // relief des couches (repère tangent), ajouté à celui du modèle
};

// Pose les couches d'un matériau multicouche dans l'ordre, chacune par-dessus les précédentes : couleur, métal et
// rugosité remplacés là où elle est posée, son relief à la place de celui des couches dessous, ajouté au relief du
// modèle (les panneaux de la coque restent sous la peinture). Lectures par SampleGrad, dérivées prises une fois avant
// la boucle : une couche absente du pixel (masque à 0, le cas de la plupart des pixels pour l'usure) est sautée sans
// rien lire, ce qu'un Sample ordinaire interdit (dérivées indéfinies dans une branche qui diverge).
LayeredSurface ApplyMaterialLayers(MaterialData material, float2 uv, LayeredSurface s)
{
    const float4 mask = SampleMaterialView(material.maskImage, uv);
    const float2 dx = ddx(uv);
    const float2 dy = ddy(uv);
    const float colorScale = MipScale();
    const float reliefScale = ReliefMipScale();
    for (uint i = 0; i < material.layerCount; ++i) {
        const MaterialLayerData layer = materialLayers[material.firstLayer + i];
        const bool masked = layer.maskChannel < 4u;
        const float coverage = masked ? mask[layer.maskChannel] : 1.0;
        // Bord : le masque, déplacé par le relief de la couche (la saleté s'accroche d'abord à ses grains), puis
        // resserré. Le relief déplace le masque d'au plus heightInfluence / 2 : sous ce seuil, rien à lire.
        const float threshold = 0.5 - 0.5 / layer.sharpness;
        if (layer.tint.a <= 0.0 || (masked && coverage + 0.5 * layer.heightInfluence <= threshold)) {
            continue;
        }
        const float2 layerUv = uv * layer.tiling;
        float4 color;
        float4 data;
        if (layer.rotation > 0.0) {
            LayerNoRepeat(color, data, layer, layerUv, dx * layer.tiling, dy * layer.tiling, material.firstLayer + i);
        } else {
            color = materialImages[NonUniformResourceIndex(layer.colorImage)].SampleGrad(layerUv, dx * (layer.tiling * colorScale), dy * (layer.tiling * colorScale));
            // Sans image de données : la blanche, lue comme rugosité et métal pleins ; normalScale vaut alors 0.
            data = materialImages[NonUniformResourceIndex(layer.dataImage)].SampleGrad(layerUv, dx * (layer.tiling * reliefScale), dy * (layer.tiling * reliefScale));
        }
        float weight = layer.tint.a;
        if (masked) {
            weight *= saturate((coverage + (color.a - 0.5) * layer.heightInfluence - 0.5) * layer.sharpness + 0.5);
        }
        if (weight <= 0.0) {
            continue;
        }
        const float2 slope = (data.rg * 2.0 - 1.0) * layer.normalScale;
        const float3 detail = float3(slope, sqrt(saturate(1.0 - dot(slope, slope))));
        if (layer.detail != 0u) {
            // Au loin, les niveaux réduits des images tendent vers le gris moyen : plus aucun effet. Métal inchangé. Sans
            // image de données (blanche, normalScale 0), la rugosité ne bouge pas non plus.
            s.color = saturate(s.color * lerp(float3(1.0), color.rgb * layer.tint.rgb * 2.0, weight));
            if (layer.dataImage != 0u) {
                s.roughness = saturate(s.roughness + (data.b - 0.5) * 2.0 * layer.roughness * weight);
            }
            s.detail = normalize(float3(s.detail.xy + detail.xy * weight, s.detail.z));
            continue;
        }
        s.color = lerp(s.color, color.rgb * layer.tint.rgb, weight);
        s.metallic = lerp(s.metallic, layer.metallic * data.a, weight);
        s.roughness = lerp(s.roughness, layer.roughness * data.b, weight);
        s.detail = lerp(s.detail, detail, weight);
    }
    return s;
}

// Couleur écrite dans l'image HDR de la scène : la lumière linéaire, sans exposition ni courbe de tons (appliquées
// après le bloom, shaders/Post.slang), bornée à ce que tient un float 16 bits.
// Lumière écrite dans l'image de la scène (16 bits) : multipliée d'avance par l'exposition de l'image
// (pré-exposition, Renderer) : avec des lumières en unités physiques, un ciel de jour à 10 000 nits ou le disque du
// soleil dépasseraient sinon ce que tient un nombre de 16 bits (65 504).
float3 Radiance(float3 color)
{
    return min(color * frame[0].environment.w, float3(60000.0));
}

// Lumière renvoyée vers l'œil par une surface : soleil (ombres, rougi par l'air), ambiante du ciel ou du volume
// intérieur, lumières de la scène. inside : poids du volume intérieur où elle se trouve.
// Albédo moyen du sol des planètes, pour la lumière qu'il renvoie (herbe, roche et terre autour de 0,15 à 0,3).
static const float GroundBounceAlbedo = 0.2;

// Lumière renvoyée par les planètes : mêmes calculs que Flux/Planetology/PlanetLight.hpp (PlanetLightTests), toute
// modification des deux côtés. Voir PlanetLitShare, SphereIrradiance et SunOutsidePlanet là-bas.
float PlanetLitShare(float cosSun, float sinAngle)
{
    const float c = clamp(cosSun, -1.0, 1.0);
    const float g = acos(c);
    const float far = (2.0 / 3.0) * ((Pi - g) * c + sin(g)) / Pi;
    return lerp(far, max(c, 0.0), saturate(sinAngle));
}

float SphereIrradiance(float cosTheta, float sinSquared)
{
    const float s = clamp(sinSquared, 0.0, 0.9999);
    const float c = clamp(cosTheta, -1.0, 1.0);
    if (c * c > s) {
        return s * max(c, 0.0);
    }
    const float sinTheta = max(sqrt(1.0 - c * c), 1.0e-4);
    const float x = sqrt(1.0 / s - 1.0);
    const float y = clamp(-x * c / sinTheta, -1.0, 1.0);
    const float q = sinTheta * sqrt(1.0 - y * y);
    return max(((c * acos(y) - x * q) * s + atan2(q, x)) / Pi, 0.0);
}

float SunOutsidePlanet(float separation, float planetAngle, float sunAngle)
{
    const float width = max(sunAngle, 1.0e-3);
    return smoothstep(0.0, 1.0, (separation - planetAngle + width) / (2.0 * width));
}

// Éclairement (à l'échelle du soleil) que les planètes de l'image renvoient sur une face de normale normal : la sphère
// éclairée vue d'ici (taille apparente, part au jour, albédo vu de l'espace). Près du sol d'une planète à air, le rebond
// d'un sol plat d'avant (albédo GroundBounceAlbedo, soleil rougi par l'air jusqu'ici, plus le ciel), qui passe à
// l'albédo vu de l'espace en montant jusqu'au haut de l'air. sunColor : le soleil arrivé ici. eclipse : part du disque
// du soleil qu'aucune planète ne cache.
float3 PlanetBounce(float3 worldPosition, float3 normal, float3 sunColor, out float eclipse)
{
    const FrameData f = frame[0];
    float3 bounce = float3(0.0);
    eclipse = 1.0;
    const float sunAngle = atan(f.toSun.w);
    for (uint i = 0; i < f.lightCount.z; ++i) {
        const PlanetData planet = f.planets[i];
        const float3 toCenter = planet.body.xyz - worldPosition;
        const float range = max(length(toCenter), 1.0);
        const float3 down = toCenter / range;
        // Soleil derrière son sol le plus bas.
        const float hidden = asin(min(planet.body.w / range, 1.0));
        eclipse *= SunOutsidePlanet(acos(clamp(dot(f.toSun.xyz, down), -1.0, 1.0)), hidden, sunAngle);
        const float sinAngle = min(planet.shape.x / range, 1.0);
        const float share = PlanetLitShare(-dot(down, f.toSun.xyz), sinAngle);
        float3 incoming = f.sunColor.rgb * share * planet.light.rgb;
        if (planet.light.w > 0.0) {
            const float climb = saturate((range - planet.shape.x) / planet.light.w);
            float3 ground = f.sunColor.rgb * share; // une autre planète à air que celle de l'image : sans le ciel
            if (HasAtmosphere(f.atmosphere) && distance(planet.body.xyz, f.atmosphere.center.xyz) < 1.0e-3 * planet.shape.x) {
                const float3 local = worldPosition - f.atmosphere.center.xyz;
                ground = sunColor * share + AtmosphereAmbient(f.atmosphere, local, -down, f.toSun.xyz) * Pi;
            }
            incoming = lerp(ground * GroundBounceAlbedo, incoming, climb);
        }
        bounce += incoming * SphereIrradiance(dot(normal, down), sinAngle * sinAngle);
    }
    return bounce;
}

// foliage : éclairée par ShadeFoliage (réglages leaves), et l'ombre lue aussi pour la face à l'ombre (la lumière la traverse).
// shadowLift : l'ombre lue ce nombre de mètres plus près du soleil (imposteurs, pour ne pas lire leur propre ombre).
// specularOcclusion : voir Ambient.
float3 LightSurface(Surface surface, float3 geometryNormal, float3 worldPosition, float occlusion, float clouds, out float inside,
                    bool foliage = false, float2 leaves = float2(0.0), float shadowLift = 0.0, float specularOcclusion = -1.0)
{
    const FrameData f = frame[0];
    const float3 toSun = f.toSun.xyz;
    // Ombre lue avec la vraie face (le relief de la carte ne déplace pas les ombres).
    float sunFacing = dot(geometryNormal, toSun);
    if (foliage && sunFacing < 0.0) {
        geometryNormal = -geometryNormal; // décalage de la lecture vers le soleil, comme pour la face éclairée
        sunFacing = -sunFacing;
    }
    const float sun = sunFacing > 0.0 ? SunVisibility(worldPosition + toSun * shadowLift, geometryNormal, sunFacing) * clouds : 0.0;
    float3 interiorLight;
    inside = InteriorAt(worldPosition, interiorLight);
    float3 sunColor = f.sunColor.rgb;
    float skyScale = 1.0;
    if (HasAtmosphere(f.atmosphere)) {
        skyScale = AtmosphereNightSky(f.atmosphere, worldPosition - f.atmosphere.center.xyz, toSun);
    }
    float3 ambient = Ambient(surface, worldPosition, occlusion, inside, interiorLight, skyScale, specularOcclusion);
    if (HasAtmosphere(f.atmosphere)) {
        // Le soleil traverse l'air jusqu'ici ; le ciel éclaire aussi (pas dans un volume intérieur).
        const float3 local = worldPosition - f.atmosphere.center.xyz;
        sunColor *= AtmosphereSunTransmittance(f.atmosphere, local, toSun);
        // Le tableau du ciel donne une luminance moyenne ; la lumière du soleil de Shade est un éclairement (sans le
        // 1 / π de Lambert) : x π pour les mettre à la même échelle. Sans lui, le côté à l'ombre était trois fois trop
        // sombre, noir à contre-jour.
        const float3 skyLight = AtmosphereAmbient(f.atmosphere, local, surface.normal, toSun) * (Pi * (1.0 - inside) * occlusion);
        ambient += (surface.diffuse + surface.f0 * (1.0 - surface.roughness)) * skyLight;
    }
    // Lumière renvoyée par les planètes, reçue par les faces tournées vers elles : le dessous du menton, d'une aile,
    // n'est plus noir, au sol comme en orbite (lueur de la planète, selon sa phase).
    float eclipse;
    const float3 bounce = PlanetBounce(worldPosition, surface.normal, sunColor, eclipse);
    ambient += surface.diffuse * bounce * ((1.0 - inside) * occlusion);
    sunColor *= eclipse;
    const float3 direct = foliage ? ShadeFoliage(surface, toSun, sunColor * sun, leaves) : Shade(surface, toSun, sunColor * sun);
    const float3 lit = direct + ambient + SceneLights(worldPosition, surface);
    if (f.shadowOptions.x != 0) {
        sunDirect = float3(0.0); // vue de débogage : pas d'ombre en rayons retirée de la teinte
        return lit * CascadeDebugTint(worldPosition, geometryNormal, max(sunFacing, 0.0));
    }
    sunDirect = direct;
    return SunApart() ? lit - direct : lit;
}

#include "Underwater.slang"

// L'air entre la caméra et la surface (près d'une planète à atmosphère) : il voile ce qui est loin et ajoute sa
// propre lumière. Renvoie la lumière ajoutée ; transmittance : la part de celle de la surface qui passe.
// AirOnlyTo : l'air seul, sans l'eau (AirTo, plus bas).
// Caméra dans l'air : lu dans la table de l'air (deux tranches de distance mélangées), la phase calculée ici. Sinon,
// ou pour un point hors de la table (derrière la caméra, loin hors du champ) : 16 pas fixes, sans bruit par pixel
// (ce bruit dessinait un damier fin sur le sol, et 8 pas fixes des bandes).
float3 AirOnlyTo(float3 worldPosition, out float3 transmittance)
{
    const FrameData f = frame[0];
    transmittance = float3(1.0);
    if (!HasAtmosphere(f.atmosphere)) {
        return float3(0.0);
    }
    const float distance = length(worldPosition);
    const float3 direction = worldPosition / max(distance, 1.0e-4);
    float2 uv;
    if (HasAtmosphereTables(f.atmosphere)
        && AtmosphereAirUv(worldPosition, f.cameraForward.xyz, f.cameraRight.xyz, f.cameraUp.xyz, uv)) {
        const float slice = AtmosphereDistanceSlice(f.atmosphere, distance) * float(AtmosphereAirSlices - 1);
        const uint first = min(uint(slice), AtmosphereAirSlices - 2);
        // Mélange selon la distance, pas selon la tranche : les sommes croissent presque comme la distance (en tranche,
        // le mélange s'écartait de 7 % près de la caméra).
        const float firstDistance = AtmosphereSliceDistance(f.atmosphere, float(first) / float(AtmosphereAirSlices - 1));
        const float nextDistance = AtmosphereSliceDistance(f.atmosphere, float(first + 1) / float(AtmosphereAirSlices - 1));
        const float t = saturate((distance - firstDistance) / (nextDistance - firstDistance));
        const float2 near = AtmosphereAirTexel(uv, first);
        const float2 far = AtmosphereAirTexel(uv, first + 1);
        const float4 rayleigh = lerp(airRayleigh.SampleLevel(near, 0.0), airRayleigh.SampleLevel(far, 0.0), t);
        const float4 mie = lerp(airMie.SampleLevel(near, 0.0), airMie.SampleLevel(far, 0.0), t);
        float3 scattered = AtmosphereLight(f.atmosphere, AtmosphereTableRead(f.atmosphere, rayleigh, mie), direction,
                                           f.toSun.xyz, f.sunColor.rgb, transmittance);
        AtmosphereClear(f.atmosphere, worldPosition, direction, scattered, transmittance);
        return scattered;
    }
    float3 scattered = AtmosphereScatter(f.atmosphere, atmosphereMultiple, direction, distance, f.toSun.xyz, f.sunColor.rgb,
                                         16, 0.5, transmittance);
    AtmosphereClear(f.atmosphere, worldPosition, direction, scattered, transmittance);
    return scattered;
}

// L'air, ou l'eau : caméra sous la mer, ce qui est dans l'eau en est voilé, pas par l'air. Ce qui est au-dessus se voit à
// travers la surface (fragmentOcean voile), avec l'air du trajet.
float3 AirTo(float3 worldPosition, out float3 transmittance)
{
    float veil = 0.0;
    if (CameraUnderwater()) {
        // Caméra vraiment sous l'eau : la surface, opaque d'en dessous, cache ce qui est à l'air ; tout ce qu'on voit est donc
        // dans l'eau. S'en remettre à la hauteur seule laissait sans voile, d'un creux de vague, le fond au ras du rivage
        // (un trait beige). Progressif sur 10 cm : à la surface même, la plage se voit encore par-dessus l'eau.
        veil = WaterVeil() * (WaterDepthAt(worldPosition) >= 0.0 ? 1.0 : saturate(frame[0].waterUp.w * 10.0));
    }
    if (veil >= 1.0) {
        return WaterTo(worldPosition, transmittance);
    }
    const float3 scattered = AirOnlyTo(worldPosition, transmittance);
    if (veil <= 0.0) {
        return scattered;
    }
    float3 waterTransmittance;
    const float3 waterScattered = WaterTo(worldPosition, waterTransmittance);
    transmittance = lerp(transmittance, waterTransmittance, veil);
    return lerp(scattered, waterScattered, veil);
}

float3 ThroughAir(float3 lit, float3 worldPosition)
{
    float3 transmittance;
    const float3 scattered = AirTo(worldPosition, transmittance);
    return lit * transmittance + scattered;
}

// --- Nuages des planètes (CloudsComponent) : une couche épaisse entre deux sphères autour du centre de la planète. ---

// v ramené dans le repère de la rotation q (quaternion xyzw) : q* v q.
float3 RotateInverse(float4 q, float3 v)
{
    const float3 t = 2.0 * cross(-q.xyz, v);
    return v + q.w * t + cross(-q.xyz, t);
}

// Entrée et sortie d'une sphère de centre `center` (relatif à l'origine du rayon) : x > y si manquée. Distance au
// centre par la perpendiculaire au rayon : plus précis que b² - c quand la sphère est loin.
float2 RaySphere(float3 center, float3 direction, float radius)
{
    const float b = dot(center, direction);
    const float3 closest = center - direction * b;
    const float discriminant = radius * radius - dot(closest, closest);
    if (discriminant < 0.0) {
        return float2(1.0, -1.0);
    }
    const float root = sqrt(discriminant);
    return float2(b - root, b + root);
}

// Direction (repère de la planète, unitaire) entraînée par la dérive : la couche tourne autour de l'axe y.
float3 CloudDrift(PlanetData planet, float3 direction)
{
    const float c = cos(planet.cloudShape.w);
    const float s = sin(planet.cloudShape.w);
    return float3(c * direction.x + s * direction.z, direction.y, c * direction.z - s * direction.x);
}

static const float WeatherMapSize = 1024.0;  // WeatherMap::Size
static const float WeatherMapLayers = 4.0;   // WeatherMap::Layers

// Couverture de la région (carte météo de la planète) : autour de la couverture réglée, plus dans les zones couvertes,
// moins dans les dégagées. Sous 0, pas un nuage ; au plus 0,95, pour garder des trouées dans les plus couvertes.
// direction : repère de la planète, dérivée (CloudDrift) : la météo avance avec ses nuages.
float CloudRegion(PlanetData planet, float3 direction)
{
    if (planet.cloudRegions.y <= 0.0) {
        return planet.cloudShape.x;
    }
    // Du centre du premier texel à celui du dernier : le filtrage ne déborde pas sur l'étage voisin.
    const float2 texel = EncodeOctahedron(direction) * (WeatherMapSize - 1.0) + 0.5;
    const float2 uv = float2(texel.x, texel.y + planet.cloudRegions.x * WeatherMapSize) / float2(WeatherMapSize, WeatherMapSize * WeatherMapLayers);
    const float region = weatherMap.SampleLevel(uv, 0.0).r * 2.0 - 1.0;
    return clamp(planet.cloudShape.x + region * planet.cloudRegions.y, -0.2, max(planet.cloudShape.x, 0.95));
}

// Part des nuages vus de haut (Clouds.slang, CloudDensityAbove) : 0 au sol, 1 depuis l'espace, selon la hauteur de la caméra.
float CloudAbove(PlanetData planet) { return planet.cloudRegions.w; }

// Carte de couverture : où sont les nuages, vu d'au-dessus. Positive dans un nuage (d'autant plus qu'on va vers son
// cœur), négative dans le ciel dégagé. p : la direction (dérivée) en tailles de formation. Des régions deux fois plus
// grandes séparent ciel dégagé et ciel couvert ; le domaine est tordu (`warp`) pour des bords en volutes plutôt qu'en
// taches rondes. `octaves` : 1 à 4, la dernière en partie ; une octave effacée vaut sa moyenne.
// `minimum` : en dessous, l'appelant n'en fait rien (densité nulle). Dès que les octaves restantes, même toutes à 1,
// ne peuvent plus l'atteindre, on rend -1 sans les lire : la plupart des pas en ciel dégagé s'arrêtent après un ou
// deux bruits au lieu de cinq, pour la même image.
float CloudCoverage(PlanetData planet, float3 p, float3 warp, float octaves, float minimum)
{
    const float threshold = lerp(0.72, 0.28, CloudRegion(planet, normalize(p)));
    p += warp;
    // Comparé avant la division par la somme des amplitudes (0,96875), avec une marge contre les arrondis.
    const float needed = (minimum + threshold) * 0.96875 - 1.0e-4;
    float value = PlanetNoise(p * 0.5 + 31.0) * 0.5;
    // Le plus que peuvent encore ajouter les octaves pas encore lues : une octave effacée n'ajoute que sa moyenne.
    float remaining = 0.0;
    [unroll]
    for (int i = 0; i < 4; ++i) {
        remaining += 0.25 / float(1 << i) * (0.5 + 0.5 * saturate(octaves - float(i)));
    }
    float amplitude = 0.25;
    float frequency = 1.0;
    [unroll]
    for (int i = 0; i < 4; ++i) {
        if (value + remaining <= needed) {
            return -1.0;
        }
        const float weight = saturate(octaves - float(i));
        const float noise = weight > 0.0 ? PlanetNoise(p * frequency + float(i) * 7.31) : 0.5;
        value += lerp(0.5, noise, weight) * amplitude;
        remaining -= amplitude * (0.5 + 0.5 * weight);
        amplitude *= 0.5;
        frequency *= 2.0;
    }
    value /= 0.96875; // somme des amplitudes : de 0 à 1
    return value - threshold;
}

// Torsion du domaine, une fois par pixel (ou par sommet) : les volutes à l'échelle des formations.
float3 CloudWarp(float3 p)
{
    return (float3(PlanetNoise(p * 0.7 + 3.1), PlanetNoise(p * 0.7 + 11.7), PlanetNoise(p * 0.7 + 23.3)) - 0.5) * 0.9;
}

static const float CloudFormationSlope = 4.0;
static const float CloudFormationOffset = 0.08;

// Force d'une formation vue de haut, négative dans le ciel dégagé. Les mêmes bruits que CloudCoverage, torsion comprise : en
// descendant, les masses vues de haut laissent place aux nuages du sol là où elles sont, au lieu de s'effacer pendant que
// d'autres naissent à côté. p : comme CloudCoverage ; warped : p dans le domaine tordu, où lire le relief.
float CloudFormation(PlanetData planet, float3 p, out float3 warped)
{
    const float threshold = lerp(0.72, 0.28, CloudRegion(planet, normalize(p)));
    warped = p + CloudWarp(p);
    // La quatrième octave, plus petite que les bosses du relief, vaut sa moyenne.
    const float value = PlanetNoise(warped * 0.5 + 31.0) * 0.5 + PlanetNoise(warped) * 0.25 + PlanetNoise(warped * 2.0 + 7.31) * 0.125 + 0.046875;
    return (value / 0.96875 - threshold) * CloudFormationSlope + CloudFormationOffset;
}

// Carte météo des nuages (shaders/Clouds.slang) : la part de nuage vue d'au-dessus, 0 au bord d'une formation, 1 dans
// ses cœurs. p : la direction (dérivée) en tailles de formation ; `octaves` comme CloudCoverage.
float CloudWeather(PlanetData planet, float3 p, float3 warp, float octaves)
{
    return saturate(CloudCoverage(planet, p, warp, octaves, 0.0) / 0.18);
}

// Part du soleil qui passe à travers les nuages jusqu'à ce point (1 : aucun nuage entre les deux). La carte météo seule,
// là où le rayon vers le soleil traverse le tiers de la couche, peu d'octaves : une ombre de nuage est floue. La même
// carte que les nuages dessinés (Clouds.slang), torsion comprise : l'ombre tombe sous eux.
float CloudShadow(float3 worldPosition)
{
    const FrameData f = frame[0];
    float light = 1.0;
    for (uint i = 0; i < f.lightCount.z; ++i) {
        const PlanetData planet = f.planets[i];
        if (planet.clouds.w <= 0.0) {
            continue;
        }
        const float3 origin = worldPosition - planet.clouds.xyz;
        const float radius = planet.clouds.w + planet.cloudColor.w * 0.3;
        const float2 hit = AtmosphereRaySphere(origin, f.toSun.xyz, radius);
        const float t = hit.x > 0.0 ? hit.x : hit.y; // sous la couche : la sortie ; au-dessus : l'entrée
        if (hit.x > hit.y || t <= 0.0) {
            continue;
        }
        const float3 direction = CloudDrift(planet, RotateInverse(planet.cloudRotation, normalize(origin + f.toSun.xyz * t)));
        const float3 p = direction * (planet.clouds.w * planet.cloudShape.z);
        // La forme dessinée : celle du sol, celle vue de haut, ou leur mélange en descendant.
        const float above = CloudAbove(planet);
        float weather = above < 1.0 ? CloudWeather(planet, p, CloudWarp(p), 2.0) : 0.0;
        if (above > 0.0) {
            float3 warped;
            weather = lerp(weather, smoothstep(0.05, 0.9, CloudFormation(planet, p, warped)) * 0.5, above);
        }
        light *= 1.0 - (1.0 - exp(-weather * 5.0)) * planet.cloudShape.y * 0.85;
    }
    return light;
}

#include "GroundCover.slang"
#include "LawnTufts.slang"

// Couleur de la scène, et mouvement propre de ce qu'on voit (l'anticrénelage temporel y ajoute celui de la caméra).
struct SceneOutput
{
    float4 color  : SV_Target0;
    float2 motion : SV_Target1;
#ifdef FLUX_RAY_QUERY
    float4 sun    : SV_Target2; // rgb : sunRadiance
#endif
};

// Passe des transparents : ses deux cibles seulement.
struct TransparentOutput
{
    float4 color  : SV_Target0;
    float2 motion : SV_Target1;
};

// Verre (RHI::BlendMode::Transmission, mélange à deux sources) : fond x transmittance + couleur. Le mouvement n'est
// pas écrit (celui du fond reste).
struct GlassOutput
{
    [[vk::location(0)]] float4 color : SV_Target0;                   // reflets, lumière propre, air devant le verre
    [[vk::location(0), vk::index(1)]] float4 transmittance : SV_Target1; // rgb : part du fond qui traverse
};

// Sortie d'un pixel de la scène : couleur, mouvement et, avec le ray tracing, la lumière du soleil à part.
SceneOutput SceneResult(float4 color, float2 motion)
{
    SceneOutput output;
    output.color = color;
    output.motion = motion;
#ifdef FLUX_RAY_QUERY
    output.sun = float4(sunRadiance, 0.0);
#endif
    return output;
}

// Mouvement propre à l'écran (en fraction de l'image, comme les uv) : où le point était à l'image précédente, moins
// où il aurait été s'il n'avait pas bougé dans le monde. Nul pour tout ce qui est immobile, cockpit autour de la
// caméra compris : il bouge avec elle, son mouvement propre annule celui de la caméra.
float2 Motion(VertexOutput input)
{
    if (input.previousClip.w <= 0.0 || input.staticClip.w <= 0.0) {
        return float2(0.0); // derrière l'ancienne caméra : rien de mieux que la reprojection par la profondeur
    }
    return (input.previousClip.xy / input.previousClip.w - input.staticClip.xy / input.staticClip.w) * 0.5;
}

#include "PlanetGround.slang"
#include "Ocean.slang"

// Matériau à seuil d'alpha (feuillage, grillage) : les pixels sous le seuil sont jetés.
[shader("fragment")]
SceneOutput fragmentMain(VertexOutput input, bool frontFacing : SV_IsFrontFace)
{
    const float4 color = MeshColor(input, frontFacing, true);
    return SceneResult(color, Motion(input));
}

// Transparents (passe des transparents, sans la lumière du soleil à part) : avec le ray tracing, leur rayon vers le
// soleil est lancé ici. Ils couvrent peu de pixels ; le code du rayon reste hors des programmes des opaques.
[shader("fragment")]
TransparentOutput fragmentTransparent(VertexOutput input, bool frontFacing : SV_IsFrontFace)
{
    traceSunHere = true;
    TransparentOutput output;
    output.color = MeshColor(input, frontFacing, true);
    output.motion = Motion(input); // pas écrit (Pipelines::transparent) : le mouvement reste celui du fond
    return output;
}

// Verre (GpuMaterial::glass : Transmission du glTF, ou transparent lisse d'un ancien modèle) : ses reflets s'ajoutent
// au fond, qu'il laisse passer teinté de sa couleur, moins ce qu'il reflète (Fresnel : presque tout en rasant) et ce
// que son épaisseur absorbe. Le mélange à deux sources multiplie le fond par une couleur : deux verres l'un derrière
// l'autre, ou les deux faces d'une bulle, se composent sans copie de l'image. Pas encore de réfraction ni de flou.
[shader("fragment")]
GlassOutput fragmentGlass(VertexOutput input, bool frontFacing : SV_IsFrontFace)
{
    traceSunHere = true;
    shadowPixel = input.position.xy;
    const MaterialData material = materials[input.material];
    const MeshMaterial m = ReadMeshMaterial(input, frontFacing, true);
    // Ancien modèle (alphaMode BLEND, sans Transmission) : son alpha est l'opacité, sa couleur de base la teinte (à
    // pleine clarté : l'alpha seul assombrit), il ne diffuse rien.
    // Avec Transmission : l'alpha (fondu de l'entité) couvre le verre entier.
    const bool transmissive = material.transmission > 0.0;
    const float transmission = transmissive ? material.transmission : 1.0 - m.base.a;
    const float coverage = transmissive ? m.base.a : 1.0;
    Surface surface;
    surface.normal = m.normal;
    surface.toEye = normalize(-input.worldPosition);
    // Reflet de face d'après l'indice : ((n - 1) / (n + 1))², 4 % pour 1,5. Un verre d'un ancien modèle reste un
    // diélectrique quel que soit son métal (0,5 pour la Raie en faisait un miroir orange à 22 %).
    const float ior = transmissive ? max(material.ior, 1.0) : 1.5;
    const float r = (ior - 1.0) / (ior + 1.0);
    const float metallic = transmissive ? m.metallic : 0.0;
    surface.f0 = lerp(float3(r * r), m.base.rgb, metallic);
    // La part qui ne traverse pas diffuse comme un matériau ordinaire (verre teinté dans la masse, peint en partie).
    surface.diffuse = transmissive ? m.base.rgb * (1.0 - metallic) * (1.0 - transmission) : float3(0.0);
    surface.roughness = m.roughness;
    // Vu de sa face arrière (de l'intérieur d'une verrière ou d'un hublot, normales tournées vers l'extérieur), son reflet
    // est l'habitacle, sombre et absent du cube du ciel : on n'y garde que le soleil et les lampes.
    const float occlusion = frontFacing ? m.occlusion : 0.0;
    float inside;
    float3 lit = LightSurface(surface, m.geometryNormal, input.worldPosition, occlusion, CloudShadow(input.worldPosition), inside);
    lit += MeshUnlit(input, m.normal, surface.toEye, inside);

    // Transmise : 1 - Fresnel (Schlick, du côté de l'œil), teinte de la couleur de base, absorption le long du trajet
    // réfracté dans l'épaisseur (plus long en biais : Snell).
    const float nv = saturate(dot(m.normal, surface.toEye));
    const float3 fresnel = surface.f0 + (1.0 - surface.f0) * pow(1.0 - nv, 5.0);
    const float3 tint = transmissive ? m.base.rgb * (1.0 - metallic) : m.base.rgb / max(max(m.base.r, max(m.base.g, m.base.b)), 1.0e-4);
    float3 transmittance = transmission * (1.0 - fresnel) * tint;
    const float thickness = material.absorption.w;
    if (thickness > 0.0 && any(material.absorption.rgb > 0.0)) {
        const float cosRefracted = sqrt(max(1.0 - (1.0 - nv * nv) / (ior * ior), 1.0e-4));
        transmittance *= exp(-material.absorption.rgb * (thickness / cosRefracted));
    }
    // De l'intérieur (face arrière, caméra dans la boîte du modèle), la verrière ne colore plus la vue : l'œil du pilote
    // s'habitue à la teinte, l'écran non. Gris du canal le plus clair : un verre fumé reste sombre. D'ailleurs, la paroi
    // du fond d'une bulle garde sa couleur.
    if (!frontFacing) {
        const float neutral = max(transmittance.r, max(transmittance.g, transmittance.b));
        transmittance = lerp(transmittance, float3(neutral), draws[input.draw].surface.w);
    }
    // Entité en fondu : le verre ne couvre qu'une part du pixel.
    transmittance = lerp(float3(1.0), transmittance, coverage);
    // L'air entre l'œil et le verre est déjà dans le fond : il n'en reste devant que ce que le verre ne laisse pas passer.
    float3 airTransmittance;
    const float3 scattered = AirTo(input.worldPosition, airTransmittance);
    lit = lit * coverage * airTransmittance + scattered * (1.0 - transmittance);
    sunRadiance = float3(0.0);
    GlassOutput output;
    output.color = float4(Radiance(lit), 1.0);
    output.transmittance = float4(transmittance, 1.0);
    return output;
}

// Matériau opaque sans seuil : aucun pixel jeté. Un programme qui peut jeter des pixels oblige le GPU à attendre sa
// fin pour tester la profondeur ; sans, il écarte avant tout calcul les pixels cachés par un objet plus proche.
[shader("fragment")]
SceneOutput fragmentOpaque(VertexOutput input, bool frontFacing : SV_IsFrontFace)
{
    const float4 color = MeshColor(input, frontFacing, false);
    return SceneResult(color, Motion(input));
}

// Capture d'une sonde : la couleur seule, sans mouvement ni lumière du soleil à part (le rayon vers le soleil est
// lancé ici, comme pour les transparents). Les faces d'une texture cube sont vues en miroir (repère indirect) : ce que
// le GPU croit être une face arrière est une face avant.
[shader("fragment")]
float4 fragmentProbe(VertexOutput input, bool frontFacing : SV_IsFrontFace) : SV_Target
{
    probeCapture = true;
    traceSunHere = true;
    return float4(MeshColor(input, !frontFacing, true).rgb, 1.0);
}

// Fond de la capture d'une sonde : le ciel tel que les surfaces le reflètent (environmentMap x environment.x), sans
// tampon de sommets (un triangle qui couvre la face).
struct ProbeSkyOutput
{
    float4 position : SV_Position;
    float2 clip     : TEXCOORD;
};

[shader("vertex")]
ProbeSkyOutput vertexProbeSky(uint vertexId : SV_VulkanVertexID)
{
    const float2 clip = float2((vertexId << 1) & 2, vertexId & 2) * 2.0 - 1.0;
    ProbeSkyOutput output;
    output.position = float4(clip, 0.0, 1.0);
    output.clip = clip;
    return output;
}

[shader("fragment")]
float4 fragmentProbeSky(ProbeSkyOutput input) : SV_Target
{
    const float3 direction = CubeFaceDirection(params.cascade, input.clip.x, input.clip.y);
    return float4(environmentMap.SampleLevel(direction, 0.0).rgb * frame[0].environment.x, 1.0);
}

// Matériau d'un modèle vu en un pixel, avant tout éclairage (MeshColor, MeshGBuffer).
struct MeshMaterial
{
    float4 base;           // couleur de base, teintes comprises, et alpha
    float3 geometryNormal; // de la face, retournée vers l'œil sur une face arrière double face
    float3 normal;         // avec la carte de normales
    float metallic;
    float roughness;
    float occlusion;
};

// Fondu entre deux niveaux de détail d'un modèle (MeshRenderer, LodFadeSeconds) : les deux sont dessinés, et chaque
// pixel n'en garde qu'un selon un bruit qui change à chaque image (l'anticrénelage temporel en fait un fondu).
// surface.z = t > 0 : le niveau qui arrive, gardé là où le bruit est sous t ; -t : celui qui part, gardé ailleurs.
bool LodFadeHidden(float fade, float2 pixel)
{
    if (fade == 0.0) {
        return false;
    }
    const float2 p = pixel + float(frame[0].lightCount.w % 64u) * 5.588238;
    const float noise = frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
    return fade > 0.0 ? noise >= fade : noise < -fade;
}

// Couverture du pixel par un matériau à seuil d'alpha, façon alpha-to-coverage sans MSAA (le moteur n'en a pas) :
// l'alpha est raidi pour passer de 0 à 1 sur la largeur d'un pixel autour du seuil (fwidth), au lieu d'une coupure
// nette au centre du pixel. Un bord, ou une aiguille plus fine qu'un pixel, devient une couverture partielle que
// CoverageHidden trame et que l'anticrénelage temporel (ou FSR) rend en fondu : les aiguilles restent des traits
// continus au lieu de pointillés qui scintillent. Sans seuil (cutoff 0), tout est couvert.
float AlphaCoverage(float alpha, float cutoff)
{
    if (cutoff <= 0.0) {
        return 1.0;
    }
    return saturate((alpha - cutoff) / max(fwidth(alpha), 0.0001) + 0.5);
}

// Pixel jeté selon sa couverture : bruit qui change à chaque image avec l'anticrénelage temporel (décalage de la
// projection non nul), seuil fixe 0,5 sans (un bruit fixe resterait en grain). Autre motif que LodFadeHidden, pour ne
// pas jeter les mêmes pixels deux fois. margin > 0 jette un peu plus (pré-passe des arbres, fragmentTreeDepth).
bool CoverageHidden(float coverage, float2 pixel, float margin = 0.0)
{
    if (coverage >= 1.0) {
        return false;
    }
    float threshold = 0.5;
    if (frame[0].cameraRight.w != 0.0 || frame[0].cameraUp.w != 0.0) {
        const float2 p = pixel.yx + float(frame[0].lightCount.w % 64u) * 3.318213;
        threshold = frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
    }
    return coverage < threshold + margin;
}

// alphaTest connu à chaque appel : la branche disparaît, et avec elle le discard. Un modèle en fondu entre deux
// niveaux de détail passe par le pipeline à seuil d'alpha (MeshRenderer) : seul celui-là paie le discard.
[ForceInline]
MeshMaterial ReadMeshMaterial(VertexOutput input, bool frontFacing, bool alphaTest, float3 tint = float3(1.0),
                              bool lodFade = true)
{
    const DrawData draw = draws[input.draw];
    const MaterialData material = materials[input.material];
    MeshMaterial m;
    float3 normal = input.normal;
    if (draw.normal[0].w > 0.0) {
        // Primitive « Sphère » : la normale de la vraie sphère (ou de l'ellipsoïde étiré), pas celle des sommets
        // interpolée sur chaque triangle, dont les cassures se voient en facettes dans un reflet miroir. Point dans la
        // sphère de base u = M⁻¹ d = Nᵀ d (N = M⁻ᵀ, la matrice des normales), puis sa normale N u.
        const float3 d = input.worldPosition - draw.world[3].xyz;
        const float3 u = float3(dot(draw.normal[0].xyz, d), dot(draw.normal[1].xyz, d), dot(draw.normal[2].xyz, d));
        normal = draw.normal[0].xyz * u.x + draw.normal[1].xyz * u.y + draw.normal[2].xyz * u.z;
    }
    const float3 faceNormal = normalize(normal) * (frontFacing ? 1.0 : -1.0);
    float2 uv = input.uv;
    if (material.parallaxDepth > 0.0) { // le même pour toute la primitive
        uv = ParallaxUv(material, faceNormal, input.worldPosition, input.uv);
    }
    const float2 uvDx = ddx(input.uv);
    const float2 uvDy = ddy(input.uv);
    const float4 materialColor = SampleMaterialGrad(material.baseColorImage, uv, uvDx, uvDy) * material.color;
    const float4 entityTint = draw.tint * float4(tint, 1.0);
    m.base = materialColor * entityTint;
    // Pas de fondu dans une sonde : elle ne dessine qu'un niveau (MeshRenderer::ProbeLod). Ni pour un transparent :
    // seul le niveau qui arrive est dessiné (MeshRenderer, m_transparent), le tramer y faisait des trous, le verre
    // clignotait à chaque changement de niveau.
    const bool fading = lodFade && !probeCapture && params.transparent == 0;
    if (alphaTest) {
        // Couverture tramée seulement dans l'image résolue par l'anticrénelage : une sonde ou un transparent garde le
        // seuil net. Calculée hors de toute branche (fwidth).
        const float coverage = AlphaCoverage(m.base.a, material.alphaCutoff);
        const bool hidden = probeCapture || params.transparent != 0 ? m.base.a < material.alphaCutoff
                                                                     : CoverageHidden(coverage, input.position.xy);
        if (hidden || (fading && LodFadeHidden(draw.surface.z, input.position.xy))) {
            discard;
        }
    }
    // Face arrière d'un matériau double face : éclairée comme vue de son côté.
    m.geometryNormal = faceNormal;
    m.normal = m.geometryNormal;
    const float4 metallicRoughness = SampleReliefGrad(material.metallicRoughnessImage, uv, uvDx, uvDy);
    float metallic = material.metallic * metallicRoughness.b;
    float roughness = material.roughness * metallicRoughness.g;
    if (material.layerCount == 0u) { // le même pour toute la primitive
        if (material.normalScale != 0.0) {
            m.normal = PerturbNormal(material, m.geometryNormal, input.worldPosition, input.uv, uv);
        }
    } else {
        LayeredSurface s;
        s.color = materialColor.rgb;
        s.metallic = metallic;
        s.roughness = roughness;
        s.detail = float3(0.0, 0.0, 1.0);
        s = ApplyMaterialLayers(material, uv, s);
        m.base.rgb = s.color * entityTint.rgb;
        metallic = s.metallic;
        roughness = s.roughness;
        float3 mapped = float3(0.0, 0.0, 1.0);
        if (material.normalScale != 0.0) {
            mapped = DecodeTangentNormal(SampleReliefGrad(material.normalImage, uv, uvDx, uvDy));
            mapped.xy *= material.normalScale;
        }
        // Relief des couches sur celui du modèle (mélange « whiteout » : pentes ajoutées).
        mapped = float3(mapped.xy + s.detail.xy, mapped.z * s.detail.z);
        float3 tangent;
        float3 bitangent;
        if (CotangentFrame(m.geometryNormal, input.worldPosition, input.uv, tangent, bitangent)) {
            m.normal = normalize(tangent * mapped.x + bitangent * mapped.y + m.geometryNormal * mapped.z);
        }
    }
    // Métal et rugosité de l'entité : à la place de ceux du matériau et de son image (ModelComponent), ou en facteur.
    const bool fixed = draw.emissive.w != 0.0;
    m.metallic = saturate(fixed ? draw.surface.x : metallic * draw.surface.x);
    m.roughness = saturate(fixed ? draw.surface.y : roughness * draw.surface.y);
    m.occlusion = 1.0 + material.occlusionStrength * (SampleMaterialGrad(material.occlusionImage, uv, uvDx, uvDy).r - 1.0);
    return m;
}

// Lumière propre d'un modèle, qu'aucune autre n'éclaire : son émissif, et sa lumière de contour, d'autant plus forte
// que la surface est vue de profil (terme de Fresnel), avec le relief. Le contour est éteint dans les volumes
// intérieurs (inside) : les murs du cockpit et de la soute ne s'allument pas.
[ForceInline]
float3 MeshUnlit(VertexOutput input, float3 normal, float3 toEye, float inside)
{
    const DrawData draw = draws[input.draw];
    const MaterialData material = materials[input.material];
    float3 unlit = float3(0.0);
    const float3 emissive = material.emissive.rgb + draw.emissive.rgb;
    if (any(emissive > 0.0)) { // le même pour toute l'entité : pas d'image lue sans émissif
        unlit += emissive * SampleMaterialView(material.emissiveImage, input.uv).rgb;
    }
    const float4 rim = draw.rim;
    if (rim.w > 0.0 && inside < 1.0) {
        unlit += rim.rgb * (pow(1.0 - saturate(dot(normal, toEye)), rim.w) * (1.0 - inside));
    }
    return unlit;
}

// Rendu direct d'un modèle (transparents, sondes de reflets) : les opaques passent par le G-buffer (MeshGBuffer).
[ForceInline]
float4 MeshColor(VertexOutput input, bool frontFacing, bool alphaTest)
{
    shadowPixel = input.position.xy;
    const MeshMaterial m = ReadMeshMaterial(input, frontFacing, alphaTest);
    const float4 base = m.base;
    const float3 geometryNormal = m.geometryNormal;
    const float3 normal = m.normal;
    const float metallic = m.metallic;
    Surface surface;
    surface.normal = normal;
    // La caméra est à l'origine ; pendant la capture d'une sonde, l'œil est à son centre.
    surface.toEye = normalize((probeCapture ? frame[0].probeEye.xyz : float3(0.0)) - input.worldPosition);
    surface.diffuse = base.rgb * (1.0 - metallic);
    surface.f0 = lerp(float3(0.04), base.rgb, metallic);
    surface.roughness = m.roughness;
    // Transparent rugueux (fumée, plastique dépoli ; les verres passent par fragmentGlass) : mélange prémultiplié, sa
    // lumière pèse son alpha ; l'air devant lui aussi (derrière, le fond a déjà le sien).
    const bool transparent = params.transparent != 0;
    float inside;
    float3 lit = LightSurface(surface, geometryNormal, input.worldPosition, m.occlusion, CloudShadow(input.worldPosition), inside);
    lit += MeshUnlit(input, normal, surface.toEye, inside);
    const float alpha = transparent ? base.a : 1.0;
    float3 transmittance;
    const float3 scattered = AirTo(input.worldPosition, transmittance);
    lit = lit * alpha * transmittance + scattered * alpha;
    sunRadiance = transparent ? float3(0.0) : Radiance(sunDirect * transmittance);
    // Sonde : la lumière telle quelle, à l'échelle du ciel qu'elle remplace (environmentMap x environment.x).
    return float4(probeCapture ? min(lit, float3(60000.0)) : Radiance(lit), alpha);
}

// --- G-buffer : passe « G-buffer » (modèles opaques, arbres, herbe, sol des planètes), éclairée ensuite en compute par
// Lighting.slang (LightingRenderer). L'air, l'ombre des nuages et les volumes intérieurs y sont calculés une fois par
// pixel visible, au lieu de par sommet ou par carré de brins : pas de surcoût du recouvrement, et plus de dégradé
// grossier d'une grande tuile lointaine à l'autre. ---

// Sorte de matière (alpha de GBufferOutput::base), et ce que contient alors GBufferOutput::surface. 0 : rien d'écrit
// (fond, fond de mer caché, mesure « sans pixels »), la passe d'éclairage saute le pixel.
static const float GBufferStandard = 1.0 / 255.0; // modèles, écorce, sol : métal, rugosité, occlusion, reflet (GBufferSpecular)
static const float GBufferFoliage = 2.0 / 255.0;  // feuillage (ShadeFoliage) : leaves.x, rugosité, occlusion, leaves.y
static const float GBufferGrass = 3.0 / 255.0;    // brins : comme GBufferFoliage, ombre simplifiée (simpleShadow)
static const float GBufferImpostor = 4.0 / 255.0; // arbre au loin : leaves.x, rayon / ImpostorRadiusScale, soleil passé entre ses branches, leaves.y
// Reflet de face des non-métaux (f0) rangé sur 8 bits : f0 / GBufferSpecular, 0,5 pour les 4 % habituels ; le pré
// (PlanetColor) descend à 1 %.
static const float GBufferSpecular = 0.08;
// Rayon d'un imposteur rangé sur 8 bits (25 cm près) : son ombre est lue 1,2 rayon plus près du soleil.
static const float ImpostorRadiusScale = 64.0;

// Cibles de la passe « G-buffer » (LightingRenderer::BaseFormat et suivants). Avec le ray tracing, la lumière du soleil
// à part (SV_Target5) est effacée, pas écrite : la passe d'éclairage la remplit.
struct GBufferOutput
{
    float4 color   : SV_Target0; // lumière propre (MeshUnlit, contour d'une planète), multipliée par l'exposition, avant l'air
    float2 motion  : SV_Target1;
    float4 base    : SV_Target2; // rgb : couleur de base ; a : sorte de matière (GBufferStandard…)
    float4 normals : SV_Target3; // xy : normale de la carte ; zw : de la face (EncodeOctahedron)
    float4 surface : SV_Target4; // selon la sorte de matière
};

GBufferOutput GBufferResult(float3 unlit, float2 motion, float3 base, float kind, float3 normal, float3 geometryNormal,
                            float4 surface)
{
    GBufferOutput output;
    output.color = float4(Radiance(unlit), 1.0);
    output.motion = motion;
    output.base = float4(base, kind);
    output.normals = float4(EncodeOctahedron(normal), EncodeOctahedron(geometryNormal));
    output.surface = surface;
    return output;
}

// Rien à éclairer : `color` écrite telle quelle (déjà en lumière de l'image), la passe d'éclairage saute le pixel.
GBufferOutput GBufferUnlit(float3 color)
{
    GBufferOutput output;
    output.color = float4(color, 1.0);
    output.motion = float2(0.0);
    output.base = float4(0.0);
    output.normals = float4(0.5);
    output.surface = float4(0.0);
    return output;
}

// Modèle ou arbre (tint : TreeTint). foliage : feuillage des arbres (ShadeFoliage, réglages leaves de l'entité), sa
// rugosité au moins 0,7 comme dans MeshColor ; son métal ignoré (des feuilles).
[ForceInline]
GBufferOutput MeshGBuffer(VertexOutput input, bool frontFacing, bool alphaTest, float3 tint = float3(1.0), bool foliage = false)
{
    // Arbres : leur surface.zw sert à ShadeFoliage, pas au fondu des niveaux de détail des modèles.
    const MeshMaterial m = ReadMeshMaterial(input, frontFacing, alphaTest, tint, !foliage);
    const DrawData draw = draws[input.draw];
    // Le volume intérieur n'éteint que le contour : cherché seulement s'il y en a un.
    float inside = 0.0;
    if (draw.rim.w > 0.0) {
        float3 interiorLight;
        inside = InteriorAt(input.worldPosition, interiorLight);
    }
    const float3 unlit = MeshUnlit(input, m.normal, normalize(-input.worldPosition), inside);
    if (foliage) {
        return GBufferResult(unlit, Motion(input), m.base.rgb, GBufferFoliage, m.normal, m.geometryNormal,
                             float4(draw.surface.z, max(m.roughness, 0.7), m.occlusion, draw.surface.w));
    }
    return GBufferResult(unlit, Motion(input), m.base.rgb, GBufferStandard, m.normal, m.geometryNormal,
                         float4(m.metallic, m.roughness, m.occlusion, 0.04 / GBufferSpecular));
}

// Modèle opaque sans seuil d'alpha (voir fragmentOpaque) et avec seuil (fragmentMain), dans le G-buffer.
[shader("fragment")]
GBufferOutput fragmentGBuffer(VertexOutput input, bool frontFacing : SV_IsFrontFace)
{
    return MeshGBuffer(input, frontFacing, false);
}

[shader("fragment")]
GBufferOutput fragmentGBufferMasked(VertexOutput input, bool frontFacing : SV_IsFrontFace)
{
    return MeshGBuffer(input, frontFacing, true);
}

// Cartes d'ombres : la position vue du soleil (cascade params.cascade), et l'image seulement pour le seuil d'alpha.
struct ShadowOutput
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD;
    nointerpolation uint material : MATERIAL;
};

ShadowOutput ShadowVertex(uint draw, float3 position, float2 uv)
{
    const FrameData f = frame[0];
    const uint c = params.cascade;
    float4 m[4] = {f.cascades[c * 4 + 0], f.cascades[c * 4 + 1], f.cascades[c * 4 + 2], f.cascades[c * 4 + 3]};
    ShadowOutput output;
    output.position = Transform(m, Transform(draws[draw].world, position).xyz);
    output.uv = uv;
    output.material = 0;
    return output;
}

[shader("vertex")]
ShadowOutput vertexShadow(VertexInput input, uint instance : SV_VulkanInstanceID)
{
    const uint2 entry = instances[instance];
    ShadowOutput output = ShadowVertex(entry.x, input.position, input.uv);
    output.material = entry.y;
    return output;
}

[shader("vertex")]
ShadowOutput vertexShadowSkinned(SkinnedVertexInput input, uint instance : SV_VulkanInstanceID, uint vertex : SV_VulkanVertexID)
{
    const uint2 entry = instances[instance];
    float3 position;
    float3 normal;
    Skin(Morphed(input, vertex, entry.x), asuint(draws[entry.x].normal[1].w), position, normal);
    ShadowOutput output = ShadowVertex(entry.x, position, input.uv);
    output.material = entry.y;
    return output;
}

[shader("vertex")]
ShadowOutput vertexShadowPlanet(PlanetShadowInput packed, uint draw : SV_VulkanInstanceID)
{
    const TileBox box = ReadTileBox(draw);
    const float3 position = TilePosition(box, packed.a);
    return ShadowVertex(draw, position + TileMorphOffset(box, packed.a) * PlanetMorph(draw, position), float2(0.0));
}

[shader("fragment")]
void fragmentShadow(ShadowOutput input)
{
    const MaterialData material = materials[input.material];
    if (material.alphaCutoff > 0.0 && SampleMaterial(material.baseColorImage, input.uv).a * material.color.a < material.alphaCutoff) {
        discard;
    }
}

#include "TreeImpostor.slang"
