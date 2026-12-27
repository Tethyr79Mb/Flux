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
    float4 shape;             // x : rayon (m) ; y : relief (m) ; z : altitude de la neige (m) ; w : portée de l'herbe (m, 0 : aucune)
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
    // Forêts (VegetationComponent), vues comme une couleur du sol au loin, jusqu'où les arbres s'arrêtent et au-delà :
    // x : nombre de biomes ; y : 1 s'il y a des forêts ; z : cosinus de la pente maximale (celle des espèces qui
    // montent le plus haut) ; w : distance où la couleur commence (m), entière au double.
    float4 forest;
    Biome biomes[MaxBiomes];  // où vont les forêts, et leur couleur
    float4 body;              // xyz : centre de la planète relatif à la caméra ; w : rayon du sol le plus bas (m, cache le soleil)
    float4 light;             // rgb : albédo vu de l'espace ; w : hauteur de l'air (m, 0 : sans air), voir PlanetBounce
    float4 shallowWater;      // rgb : couleur de l'eau près du bord (linéaire) ; w : profondeur du dégradé vers water (m)
    float4 dry;               // x : 1 climat sec (PlanetComponent::dryClimate) ; y : neige sous cette température (°C)
};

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
    // (m, 0 hors de l'eau : rien de ce qui suit n'est lu). waterOptics.rgb, absorption par mètre ; w, rayon de la mer
    // (m). waterColor.rgb : couleur de l'eau (PlanetComponent::waterColor) ; w, lumière du ciel sans atmosphère.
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

// Sommet d'un arbre des planètes (VegetationRenderer) : tourné et agrandi selon son arbre, et balancé par le vent
// d'autant plus qu'il est haut (rien au pied du tronc). Les arbres sont immobiles : leur mouvement propre est nul.
float3 TreeRotate(float4 q, float3 v)
{
    return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v);
}

// Normale du sol sous l'arbre dans son repère (x et z ; y vers le haut), rangée par computeCull (PackTree,
// Vegetation.slang) dans le w de sa rotation.
float2 TreeGround(float packed)
{
    const uint bits = asuint(packed);
    return (float2(float((bits >> 7) & 127u), float(bits & 127u)) / 127.0 - 0.5) * 1.5;
}

// Hauteur (m, à la taille du modèle) sous laquelle le modèle suit la pente du sol : pied du tronc.
static const float TreeGroundBlend = 1.5;

float3 TreePosition(float4 placement, float3 position, out float4 rotation, uint instance)
{
    // Rotation rangée sans w (positif, voir computeScatter) : w porte la teinte et la pente du sol (PackTree).
    rotation = treeInstances[instance * 2 + 1];
    // Les arbres restent droits ; le bas du modèle descend ou monte jusqu'au plan du sol (sans quoi, sur une pente,
    // le pied du tronc flotte côté aval). Le décalage s'efface en montant le tronc.
    const float2 ground = TreeGround(rotation.w);
    const float groundY = sqrt(max(1.0 - dot(ground, ground), 0.25));
    position.y -= dot(ground, position.xz) / groundY * (1.0 - smoothstep(0.0, TreeGroundBlend, position.y));
    rotation.w = sqrt(saturate(1.0 - dot(rotation.xyz, rotation.xyz)));
    // Phase propre à chaque arbre (sa taille est tirée au hasard) : la forêt ne bat pas en mesure.
    const float phase = frac(placement.w * 97.31) * 6.2831853;
    const float time = frame[0].cameraForward.w;
    const float bend = max(position.y, 0.0) * 0.08;
    const float2 sway = float2(sin(time * 1.1 + phase), sin(time * 0.9 + phase * 1.7)) * 0.12
                      + float2(sin(time * 2.7 + phase * 2.3), sin(time * 3.1 + phase)) * 0.03;
    position.xz += sway * (bend * bend);
    return placement.xyz + TreeRotate(rotation, position * placement.w);
}

// Arbres : écrits dans le G-buffer ; l'air et l'ombre des nuages viennent de la passe d'éclairage, une fois par pixel
// visible (le feuillage à seuil d'alpha se recouvre beaucoup : au pixel de l'arbre, ils coûtaient plus que lui).
struct TreeVertexOutput
{
    VertexOutput base;
    nointerpolation float3 tint : TINT; // de l'arbre (TreeTint)
};

// Teinte d'un arbre : écart de -0,5 à 0,5 tiré par computeCull (TreeSpecies::tint) ; plus clair et plus jaune d'un
// côté, plus sombre et plus bleu de l'autre.
float3 TreeTint(uint instance)
{
    const float v = float((asuint(treeInstances[instance * 2 + 1].w) >> 14) & 31u) / 31.0 - 0.5;
    return float3(1.0 + 0.9 * v, 1.0 + 0.6 * v, 1.0 - 0.1 * v);
}

// Position à l'écran d'un sommet d'arbre : la même suite de calculs pour la pré-passe de profondeur (vertexTreeDepth)
// et l'éclairage (vertexTree), qui ne garde que les pixels de même profondeur.
float4 TreeClipPosition(float3 position, uint instance, out float3 worldPosition, out float4 rotation)
{
    worldPosition = TreePosition(treeInstances[instance * 2], position, rotation, instance);
    return Transform(frame[0].viewProjection, worldPosition);
}

[shader("vertex")]
TreeVertexOutput vertexTree(VertexInput input, uint instance : SV_VulkanInstanceID)
{
    float4 rotation;
    TreeVertexOutput tree;
    VertexOutput output;
    output.draw = params.draw;
    output.material = params.material;
    output.position = TreeClipPosition(input.position, instance, output.worldPosition, rotation);
    output.normal = TreeRotate(rotation, input.normal);
    output.uv = input.uv;
    const FrameData f = frame[0];
    output.previousClip = Transform(f.previousViewProjection, output.worldPosition + f.cameraDelta.xyz);
    output.staticClip = output.previousClip;
    tree.base = output;
    tree.tint = TreeTint(instance);
    return tree;
}

// Pré-passe du feuillage : profondeur seule, pixels sous le seuil d'alpha jetés (fragmentShadow). Le feuillage se
// recouvre beaucoup, et avec son seuil d'alpha le GPU ne peut pas écarter d'avance les pixels cachés : chaque couche
// était éclairée en entier. Après elle, fragmentTree n'éclaire que la feuille visible (même profondeur), une fois.
[shader("vertex")]
ShadowOutput vertexTreeDepth(VertexInput input, uint instance : SV_VulkanInstanceID)
{
    float3 worldPosition;
    float4 rotation;
    ShadowOutput output;
    output.position = TreeClipPosition(input.position, instance, worldPosition, rotation);
    output.uv = input.uv;
    output.material = params.material;
    return output;
}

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

// --- Strates de la roche ---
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

// L'air entre la caméra et la surface (près d'une planète à atmosphère) : il voile ce qui est loin et ajoute sa
// propre lumière. Renvoie la lumière ajoutée ; transmittance : la part de celle de la surface qui passe.
// Caméra dans l'air : lu dans la table de l'air (deux tranches de distance mélangées), la phase calculée ici. Sinon,
// ou pour un point hors de la table (derrière la caméra, loin hors du champ) : 16 pas fixes, sans bruit par pixel
// (ce bruit dessinait un damier fin sur le sol, et 8 pas fixes des bandes).
// --- Sous la mer (caméra sous la sphère de la mer, FrameData::waterUp) ---

bool CameraUnderwater()
{
    return frame[0].waterUp.w > 0.0;
}

// Profondeur sous la mer d'un point relatif à la caméra (négative au-dessus). |c + p| - |c| = (2 c·p + p²) / (|c + p|
// + |c|) reste précis au mm à des milliers de km du centre, où length(c + p) en float ne garde que 0,5 m.
float WaterDepthAt(float3 worldPosition)
{
    const FrameData f = frame[0];
    const float3 c = f.waterUp.xyz * (f.waterOptics.w - f.waterUp.w);
    const float rise = (2.0 * dot(c, worldPosition) + dot(worldPosition, worldPosition)) / (length(c + worldPosition) + length(c));
    return f.waterUp.w - rise;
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
    return exp(-frame[0].waterOptics.rgb * max(WaterDepthAt(worldPosition), 0.0));
}

// Ce que l'eau ajoute et laisse passer entre la caméra et un point sous la mer : absorption par canal selon la distance,
// et la lumière renvoyée par l'eau (sa couleur, éclairée par le jour descendu à la profondeur moyenne du trajet).
// Au loin, tout prend la couleur de l'eau vue de dessus à cette profondeur.
float3 WaterTo(float3 worldPosition, out float3 transmittance)
{
    const FrameData f = frame[0];
    const float3 absorption = f.waterOptics.rgb;
    transmittance = exp(-absorption * length(worldPosition));
    const float depth = 0.5 * (max(WaterDepthAt(worldPosition), 0.0) + f.waterUp.w);
    return f.waterColor.rgb * WaterSurfaceLight() * exp(-absorption * depth) * (1.0 - transmittance);
}

float3 AirTo(float3 worldPosition, out float3 transmittance)
{
    const FrameData f = frame[0];
    // Caméra sous la mer : ce qui est dans l'eau en est voilé, pas par l'air. Ce qui est au-dessus se voit à travers la
    // surface (fragmentOcean voile), avec l'air du trajet.
    if (CameraUnderwater() && WaterDepthAt(worldPosition) >= 0.0) {
        return WaterTo(worldPosition, transmittance);
    }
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
        return AtmosphereLight(f.atmosphere, AtmosphereTableRead(f.atmosphere, rayleigh, mie), direction, f.toSun.xyz,
                               f.sunColor.rgb, transmittance);
    }
    return AtmosphereScatter(f.atmosphere, atmosphereMultiple, direction, distance, f.toSun.xyz, f.sunColor.rgb, 16, 0.5,
                             transmittance);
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

// Carte de couverture : où sont les nuages, vu d'au-dessus. Positive dans un nuage (d'autant plus qu'on va vers son
// cœur), négative dans le ciel dégagé. p : la direction (dérivée) en tailles de formation. Des régions deux fois plus
// grandes séparent ciel dégagé et ciel couvert ; le domaine est tordu (`warp`) pour des bords en volutes plutôt qu'en
// taches rondes. `octaves` : 1 à 4, la dernière en partie ; une octave effacée vaut sa moyenne.
// `minimum` : en dessous, l'appelant n'en fait rien (densité nulle). Dès que les octaves restantes, même toutes à 1,
// ne peuvent plus l'atteindre, on rend -1 sans les lire : la plupart des pas en ciel dégagé s'arrêtent après un ou
// deux bruits au lieu de cinq, pour la même image.
float CloudCoverage(PlanetData planet, float3 p, float3 warp, float octaves, float minimum)
{
    p += warp;
    // Comparé avant la division par la somme des amplitudes (0,96875), avec une marge contre les arrondis.
    const float needed = (minimum + lerp(0.72, 0.28, planet.cloudShape.x)) * 0.96875 - 1.0e-4;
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
    return value - lerp(0.72, 0.28, planet.cloudShape.x);
}

// Torsion du domaine, une fois par pixel (ou par sommet) : les volutes à l'échelle des formations.
float3 CloudWarp(float3 p)
{
    return (float3(PlanetNoise(p * 0.7 + 3.1), PlanetNoise(p * 0.7 + 11.7), PlanetNoise(p * 0.7 + 23.3)) - 0.5) * 0.9;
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
        const float weather = CloudWeather(planet, p, CloudWarp(p), 2.0);
        light *= 1.0 - (1.0 - exp(-weather * 5.0)) * planet.cloudShape.y * 0.85;
    }
    return light;
}

// --- Textures du sol (GroundTextures) ---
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

// Sol des planètes : roche dans les pentes, plage en bas, neige en haut ou quand il gèle, ailleurs herbe, terre ou
// désert selon le climat, avec des taches à grande échelle (les zones ne suivent pas des lignes droites). Chaque
// matière est une image (GroundTextures) ; sans images, une couleur unie avec un grain de bruit de près (couleur et
// petit relief, effacés au loin où ils scintilleraient).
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
    // l'éclairer. Seulement si la caméra est au-dessus de la mer : de dessous, l'eau n'est pas dessinée.
    const float sea = planet.water.w;
    if (length(local) < sea - 30.0) {
        const float3 toCamera = float3(dot(v.worldPosition, draw.normal[0].xyz), dot(v.worldPosition, draw.normal[1].xyz),
                                       dot(v.worldPosition, draw.normal[2].xyz));
        if (length(local - toCamera) > sea) {
            return GBufferUnlit(float3(0.0));
        }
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

// Vagues de l'océan (FrameData::waveOrigin et suivants) : longueur de chaque cascade (Planetology::OceanCascadeLengths)
// et côté de ses textures (Planetology::OceanWaveSize).
static const float WaveLengths[3] = {250.0, 37.0, 7.3};
static const float WaveTexels = 256.0;
// Les vagues meurent sur les hauts-fonds : entières à partir de cette profondeur (m).
static const float WaveShoreDepth = 8.0;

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
    const float seaDepth = planet.water.w - length(local);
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
    if (skirt && !lake && CameraUnderwater()) {
        position += up * draw.tint.x;
    }
    OceanVertexOutput output;
    output.base = ToOceanSurface(Output(drawIndex, position, up, float2(depth, lake ? 1.0 : 0.0)));
    output.planetPosition = up * (lake ? length(local) + lakeDepth : planet.water.w);
    output.airScattered = AirTo(output.base.worldPosition, output.airTransmittance);
    output.seaSky = float3(0.0);
    output.seaSkyThrough = float3(1.0);
    const FrameData f = frame[0];
    if (HasAtmosphere(f.atmosphere)) {
        // Vu depuis l'eau : l'air devant le ciel de l'espace.
        const float3 worldUp = normalize(draw.normal[0].xyz * up.x + draw.normal[1].xyz * up.y + draw.normal[2].xyz * up.z);
        float3 reflected = reflect(normalize(output.base.worldPosition), worldUp);
        reflected = normalize(reflected + worldUp * max(0.02 - dot(reflected, worldUp), 0.0)); // pas sous l'horizon
        if (CameraUnderwater()) {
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
struct OceanOutput
{
    float4 color : SV_Target0;
#ifdef FLUX_RAY_QUERY
    float4 sun   : SV_Target2;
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
            sky = input.seaSky + sky * input.seaSkyThrough;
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
OceanOutput fragmentOcean(OceanVertexOutput input)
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
    foam = max(foam, 0.8 * fringe);
    if (CameraUnderwater()) {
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
    const float3 water = lerp(planet.shallowWater.rgb, planet.water.rgb, 1.0 - exp(-depth / planet.shallowWater.w));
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

// Feuillage des arbres (vertexTree) : ses normales pointent vers l'extérieur de la couronne des deux côtés d'une carte
// (éclairage doux, en volume) ; les retourner sur la face arrière assombrirait une moitié de l'arbre. Après la
// pré-passe (vertexTreeDepth), les feuilles cachées sont écartées avant ce programme (profondeur testée sans être
// écrite : le seuil d'alpha ne l'empêche pas). Le seuil reste nécessaire : là où la carte est transparente, la
// profondeur est celle de ce qui est derrière, plus loin, et la carte entière serait dessinée.
// Dans le G-buffer, comme les modèles (GBufferFoliage).
[shader("fragment")]
GBufferOutput fragmentTree(TreeVertexOutput input)
{
    return MeshGBuffer(input.base, true, true, input.tint, true);
}

// Écorce des arbres : opaque, sans seuil.
[shader("fragment")]
GBufferOutput fragmentTreeOpaque(TreeVertexOutput input, bool frontFacing : SV_IsFrontFace)
{
    return MeshGBuffer(input.base, frontFacing, false, input.tint);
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
ShadowOutput vertexTreeShadow(VertexInput input, uint instance : SV_VulkanInstanceID)
{
    const FrameData f = frame[0];
    const uint c = params.cascade;
    float4 m[4] = {f.cascades[c * 4 + 0], f.cascades[c * 4 + 1], f.cascades[c * 4 + 2], f.cascades[c * 4 + 3]};
    float4 rotation;
    ShadowOutput output;
    output.position = Transform(m, TreePosition(treeInstances[instance * 2], input.position, rotation, instance));
    output.uv = input.uv;
    output.material = params.material;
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

// Pré-passe du feuillage (vertexTreeDepth) : la même couverture tramée que fragmentTree, un peu plus stricte (margin)
// pour que tout pixel gardé ici le soit aussi là-bas, sans quoi la feuille de devant, trouvée par la pré-passe mais
// jetée à l'éclairage, laisserait un trou. L'inverse ne coûte qu'un pixel éclairé en trop, ou rien devant le ciel : sans
// profondeur, computeLighting le saute. Les cartes d'ombres gardent le seuil net (fragmentShadow) : une ombre tramée
// grésillerait sous le filtrage.
[shader("fragment")]
void fragmentTreeDepth(ShadowOutput input)
{
    const MaterialData material = materials[input.material];
    const float alpha = SampleMaterialView(material.baseColorImage, input.uv).a * material.color.a;
    if (CoverageHidden(AlphaCoverage(alpha, material.alphaCutoff), input.position.xy, 1.0 / 64.0)) {
        discard;
    }
}

// Imposteurs des arbres (Planetology::TreeImpostors) : chaque espèce photographiée une fois, au chargement, sous
// ImpostorGrid x ImpostorGrid directions de la demi-sphère du haut (un arbre ne se voit jamais par-dessous), rangées
// en demi-octaèdre dans un atlas : couleur (alpha : couverture) et normales du repère de l'arbre. Au loin, un arbre est
// un carré tourné vers la caméra, qui mélange les trois vues les plus proches de la direction d'où on le regarde : il
// garde son volume et sa lumière de tous les côtés, pour le prix de deux triangles.
// Doit correspondre à TreeImpostors::Grid.
static const uint ImpostorGrid = 8;

// Direction de la demi-sphère du haut (y >= 0) <-> point de [-1, 1]² (demi-octaèdre tourné d'un quart de tour, qui
// remplit le carré).
float2 EncodeHemiOctahedron(float3 d)
{
    const float2 p = d.xz / (abs(d.x) + abs(d.y) + abs(d.z));
    return float2(p.x + p.y, p.x - p.y);
}

float3 DecodeHemiOctahedron(float2 e)
{
    const float2 p = float2(e.x + e.y, e.x - e.y) * 0.5;
    return normalize(float3(p.x, 1.0 - abs(p.x) - abs(p.y), p.y));
}

// Direction de la vue (i, j) de la grille : les coins compris, pour que l'horizon ait ses vues.
float3 ImpostorViewDirection(uint2 view)
{
    return DecodeHemiOctahedron(float2(view) / float(ImpostorGrid - 1) * 2.0 - 1.0);
}

// Repère d'une vue regardée depuis `toEye` (unitaire, repère de l'arbre) : droite et haut de l'image. Le même à la
// capture et au dessin.
void ImpostorBasis(float3 toEye, out float3 right, out float3 up)
{
    const float3 reference = abs(toEye.y) > 0.999 ? float3(0.0, 0.0, -1.0) : float3(0.0, 1.0, 0.0);
    right = normalize(cross(reference, toEye));
    up = cross(toEye, right);
}

struct ImpostorBakeOutput
{
    float4 position : SV_Position;
    float3 normal   : NORMAL;
    float2 uv       : TEXCOORD;
    nointerpolation float3 toEye : TO_EYE;
    nointerpolation uint material : MATERIAL;
};

// Capture : une primitive du modèle détaillé, vue `instance` (j x ImpostorGrid + i), projetée sans perspective dans sa
// case de l'atlas. params.color : sphère du modèle (centre, rayon) ; params.material : matériau de la primitive.
[shader("vertex")]
ImpostorBakeOutput vertexImpostorBake(VertexInput input, uint instance : SV_VulkanInstanceID)
{
    const uint2 view = uint2(instance % ImpostorGrid, instance / ImpostorGrid);
    const float3 toEye = ImpostorViewDirection(view);
    float3 right;
    float3 up;
    ImpostorBasis(toEye, right, up);
    const float4 sphere = params.color;
    const float3 local = (input.position - sphere.xyz) / sphere.w; // dans la sphère unité
    const float cell = 2.0 / float(ImpostorGrid);
    ImpostorBakeOutput output;
    // y de Vulkan vers le bas : le haut de l'arbre en haut de sa case. Profondeur en reverse-Z (plus grand = plus près).
    output.position = float4(-1.0 + cell * (float(view.x) + 0.5 + 0.5 * dot(local, right)),
                             -1.0 + cell * (float(view.y) + 0.5 - 0.5 * dot(local, up)),
                             saturate(0.5 + 0.5 * dot(local, toEye)), 1.0);
    output.normal = input.normal;
    output.uv = input.uv;
    output.toEye = toEye;
    output.material = params.material;
    return output;
}

struct ImpostorBakeTargets
{
    float4 color  : SV_Target0; // linéaire (cible sRGB) ; alpha 1 là où il y a l'arbre, 0 ailleurs (effacée)
    float4 normal : SV_Target1; // repère de l'arbre, de [-1, 1] vers [0, 1] ; alpha : profondeur dans la vue
};

[shader("fragment")]
ImpostorBakeTargets fragmentImpostorBake(ImpostorBakeOutput input)
{
    const MaterialData material = materials[input.material];
    const float4 base = SampleMaterial(material.baseColorImage, input.uv) * material.color;
    if (material.alphaCutoff > 0.0 && base.a < material.alphaCutoff) {
        discard;
    }
    // Face vue de dos (feuille double face) : éclairée comme vue de son côté, comme MeshColor. L'écorce, fermée, ne
    // montre que des faces avant.
    float3 normal = normalize(input.normal);
    normal = dot(normal, input.toEye) < 0.0 ? -normal : normal;
    // Profondeur de la vue (reverse-Z, 1 : le bord de la sphère côté œil), gardée à côté de la normale : l'imposteur
    // en refait le point 3D de l'arbre, et son ombre sur lui-même vers le soleil (ImpostorSunVisibility).
    ImpostorBakeTargets output;
    output.color = float4(base.rgb, 1.0);
    output.normal = float4(normal * 0.5 + 0.5, input.position.z);
    return output;
}

struct ImpostorVertexOutput
{
    float4 position : SV_Position;
    float3 worldPosition : POSITION;
    // Le point du carré vu dans chacune des trois vues mélangées : projeté sur leur image comme à la capture, de
    // (0, 0) en haut à gauche de sa case à (1, 1). Linéaire sur le carré, donc exact une fois interpolé.
    float2 uv0 : TEXCOORD0;
    float2 uv1 : TEXCOORD1;
    float2 uv2 : TEXCOORD2;
    nointerpolation float3 tint : TINT;
    nointerpolation uint3 views : VIEWS;      // les trois vues mélangées (j x ImpostorGrid + i)
    nointerpolation float3 weights : WEIGHTS; // leur part (somme 1)
    nointerpolation uint3 sunViews : SUN_VIEWS;      // de même vers le soleil (ImpostorSunVisibility)
    nointerpolation float3 sunWeights : SUN_WEIGHTS;
    nointerpolation float4 rotation : ROTATION; // de l'arbre (quaternion), pour ses normales
    nointerpolation float radius : RADIUS;
    nointerpolation float fade : FADE; // part de l'imposteur gardée (ImpostorFade)
};

// Fondu de l'imposteur sur le modèle de près (VegetationRenderer::ImpostorFadeShare) : dans la bande avant farDistance,
// l'arbre est dessiné en entier par son modèle et par son imposteur, dont une part de pixels de plus en plus petite
// reste en approchant. Le modèle apparaît derrière l'imposteur au lieu de le remplacer d'un coup. params.emissive :
// début de la bande et 1 / sa largeur (0 : pas de fondu).
float ImpostorFade(float3 center)
{
    return params.emissive.y > 0.0 ? saturate((length(center) - params.emissive.x) * params.emissive.y) : 1.0;
}

// Trame au pixel (bruit à gradient entrelacé, Jimenez 2014), décalée à chaque image : le TAA en fait un fondu continu.
float ImpostorDither(float2 pixel)
{
    const float shift = float(uint(frame[0].cameraForward.w * 60.0) % 64u) * 5.588238;
    pixel += shift;
    return frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
}

// Point `local` (repère de l'arbre, sphère unité) sur l'image de la vue `view`, comme vertexImpostorBake.
float2 ImpostorUv(uint view, float3 local)
{
    float3 right;
    float3 up;
    ImpostorBasis(ImpostorViewDirection(uint2(view % ImpostorGrid, view / ImpostorGrid)), right, up);
    return float2(0.5 + 0.5 * dot(local, right), 0.5 - 0.5 * dot(local, up));
}

// Les trois vues capturées autour de la direction `toEye` (repère de l'arbre, demi-sphère du haut) et leur part : la
// case de la grille où tombe la direction, coupée en deux triangles.
void ImpostorViews(float3 toEye, out uint3 views, out float3 weights)
{
    const float2 grid = (EncodeHemiOctahedron(toEye) * 0.5 + 0.5) * float(ImpostorGrid - 1);
    const float2 cell = min(floor(grid), float(ImpostorGrid - 2));
    const float2 f = saturate(grid - cell);
    const uint2 c = uint2(cell);
    if (f.x + f.y < 1.0) {
        views = uint3(c.y * ImpostorGrid + c.x, c.y * ImpostorGrid + c.x + 1, (c.y + 1) * ImpostorGrid + c.x);
        weights = float3(1.0 - f.x - f.y, f.x, f.y);
    } else {
        views = uint3((c.y + 1) * ImpostorGrid + c.x + 1, (c.y + 1) * ImpostorGrid + c.x, c.y * ImpostorGrid + c.x + 1);
        weights = float3(f.x + f.y - 1.0, 1.0 - f.x, 1.0 - f.y);
    }
}

// Point de l'arbre vu en `uv` (dans sa case, comme ImpostorUv) dans la vue `view`, à la profondeur `depth` capturée
// (fragmentImpostorBake) : dans la sphère unité de l'arbre.
float3 ImpostorPoint(uint view, float2 uv, float depth)
{
    const float3 toEye = ImpostorViewDirection(uint2(view % ImpostorGrid, view / ImpostorGrid));
    float3 right;
    float3 up;
    ImpostorBasis(toEye, right, up);
    return right * (2.0 * uv.x - 1.0) + up * (1.0 - 2.0 * uv.y) + toEye * (2.0 * depth - 1.0);
}

// Texel de l'atlas `image` (Grid x Grid cases) au point `uv` de la case de la vue `view`.
int3 ImpostorTexel(uint image, uint view, float2 uv)
{
    uint width;
    uint height;
    materialImages[NonUniformResourceIndex(image)].GetDimensions(width, height);
    const float2 atlas = (float2(view % ImpostorGrid, view / ImpostorGrid) + clamp(uv, 0.0, 0.999)) / float(ImpostorGrid);
    return int3(int2(atlas * float2(width, height)), 0);
}

// Part du soleil qui atteint le point `local` de l'arbre à travers ses propres branches : comme une carte d'ombres,
// le point comparé à la profondeur capturée dans les vues vers le soleil (`sunViews`, mélangées), 2 x 2 texels
// chacune. Le modèle détaillé reçoit cette ombre des cascades ; l'imposteur, un seul carré, la lit ici (sa propre
// ombre dans les cascades est sautée, shadowLift dans Lighting.slang). `normals` : l'atlas des normales ; `normal` :
// celle du point (repère de l'arbre).
float ImpostorSunVisibility(uint normals, float3 local, float3 normal, uint3 sunViews, float3 sunWeights)
{
    // Profondeur rangée sur 8 bits (1 / 255 du diamètre) : deux pas et demi de marge, et le point avancé de deux
    // texels le long de sa normale côté soleil (une feuille de biais s'ombrait elle-même par plaques).
    const float bias = 0.01;
    const float normalOffset = 4.0 / 256.0;
    float visible = 0.0;
    [unroll]
    for (uint k = 0; k < 3; ++k) {
        const uint view = sunViews[k];
        const float3 toSun = ImpostorViewDirection(uint2(view % ImpostorGrid, view / ImpostorGrid));
        const float3 probe = local + normal * (dot(normal, toSun) < 0.0 ? -normalOffset : normalOffset);
        const float depth = saturate(0.5 + 0.5 * dot(probe, toSun));
        const int3 texel = ImpostorTexel(normals, view, ImpostorUv(view, probe));
        float lit = 0.0;
        [unroll]
        for (uint t = 0; t < 4; ++t) {
            // 0 : rien de capturé (fond effacé), donc rien devant.
            const float front = materialImages[NonUniformResourceIndex(normals)].Load(texel + int3(t & 1u, t >> 1u, 0)).a;
            lit += front <= depth + bias ? 0.25 : 0.0;
        }
        visible += lit * sunWeights[k];
    }
    return visible;
}

// Un arbre au loin (liste Far de VegetationRenderer) : sommets 0 à 3 de son carré (index 0 1 2 2 1 3), sans tampon
// de sommets. params.color : sphère du modèle détaillé ; params.material : case de l'atlas de couleur (normales : la
// suivante) ; params.draw : entité neutre des arbres.
// Le carré fait face à la caméra ; chaque vue y est projetée selon sa propre direction (et non collée au carré) : la
// cime reste en place quand on tourne autour ou qu'on passe au-dessus. Un peu plus grand que la sphère, pour garder
// les bords de l'arbre vus d'une vue voisine (jusqu'à 1 / cos de l'écart entre deux vues).
[shader("vertex")]
ImpostorVertexOutput vertexImpostor(uint vertex : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID)
{
    const float4 placement = treeInstances[instance * 2];
    float4 rotation = treeInstances[instance * 2 + 1];
    rotation.w = sqrt(saturate(1.0 - dot(rotation.xyz, rotation.xyz)));
    const float4 sphere = params.color;
    const float3 center = placement.xyz + TreeRotate(rotation, sphere.xyz * placement.w);
    const float radius = sphere.w * placement.w;
    // D'où on le regarde, dans son repère ; jamais par-dessous (vu d'en bas, la vue de l'horizon).
    const float4 inverse = float4(-rotation.xyz, rotation.w);
    float3 toEye = TreeRotate(inverse, normalize(-center));
    toEye = normalize(float3(toEye.x, max(toEye.y, 0.0), toEye.z) + float3(0.0, 1.0e-4, 0.0));
    ImpostorVertexOutput output;
    ImpostorViews(toEye, output.views, output.weights);
    // Le soleil dans le même repère, pour l'ombre de l'arbre sur lui-même ; jamais par-dessous, comme vertexImpostorShadow.
    float3 toSun = TreeRotate(inverse, frame[0].toSun.xyz);
    toSun = normalize(float3(toSun.x, max(toSun.y, 0.0), toSun.z) + float3(0.0, 1.0e-4, 0.0));
    ImpostorViews(toSun, output.sunViews, output.sunWeights);
    float3 right;
    float3 up;
    ImpostorBasis(toEye, right, up);
    const float2 corner = float2((vertex & 1u) != 0u ? 1.0 : -1.0, (vertex & 2u) != 0u ? -1.0 : 1.0) * 1.15;
    const float3 local = right * corner.x + up * corner.y;
    output.uv0 = ImpostorUv(output.views.x, local);
    output.uv1 = ImpostorUv(output.views.y, local);
    output.uv2 = ImpostorUv(output.views.z, local);
    output.worldPosition = center + TreeRotate(rotation, local) * radius;
    output.position = Transform(frame[0].viewProjection, output.worldPosition);
    output.tint = TreeTint(instance);
    output.rotation = rotation;
    output.radius = radius;
    output.fade = ImpostorFade(center);
    return output;
}

// Dans le G-buffer (GBufferImpostor), éclairé par la passe d'éclairage.
[shader("fragment")]
GBufferOutput fragmentImpostor(ImpostorVertexOutput input)
{
    if (input.fade < 1.0 && ImpostorDither(input.position.xy) >= input.fade) {
        discard;
    }
    float4 color = float4(0.0);
    float4 packed = float4(0.0);
    const float2 uvs[3] = {input.uv0, input.uv1, input.uv2};
    [unroll]
    for (uint k = 0; k < 3; ++k) {
        const uint view = input.views[k];
        // Hors de sa case : le bord, vide (la sphère y est inscrite), plutôt que la case voisine.
        const float2 uv = (float2(view % ImpostorGrid, view / ImpostorGrid) + clamp(uvs[k], 0.002, 0.998)) / float(ImpostorGrid);
        color += SampleMaterial(params.material, uv) * input.weights[k];
        packed += SampleMaterial(params.material + 1, uv) * input.weights[k];
    }
    // Alpha : part de l'arbre dans le texel (les niveaux de mip moyennent la couverture). La couleur et les normales,
    // moyennées avec le fond noir de l'atlas, sont ramenées à celles de l'arbre seul.
    // Couverture tramée autour de 0,5, comme le feuillage de près (AlphaCoverage).
    if (CoverageHidden(AlphaCoverage(color.a, 0.5), input.position.xy)) {
        discard;
    }
    const float coverage = max(color.a, 0.01);
    const float3 base = color.rgb / coverage * input.tint;
    // Normales ramenées par la couverture (alpha de la couleur).
    const float3 treeNormal = normalize(packed.rgb / coverage * 2.0 - 1.0);
    const float3 normal = TreeRotate(input.rotation, treeNormal);
    // Le point de l'arbre vu ici, refait de la profondeur capturée par chaque vue qui l'a (texel exact, sans mip), puis
    // son ombre sur lui-même vers le soleil.
    const uint normals = params.material + 1;
    float3 local = float3(0.0);
    float found = 0.0;
    [unroll]
    for (uint k = 0; k < 3; ++k) {
        const uint view = input.views[k];
        const float depth = materialImages[NonUniformResourceIndex(normals)].Load(ImpostorTexel(normals, view, uvs[k])).a;
        if (depth > 0.0) {
            local += ImpostorPoint(view, uvs[k], depth) * input.weights[k];
            found += input.weights[k];
        }
    }
    // Aucune vue ne l'a au texel près (bord d'une branche) : le plan du carré, par le centre.
    local = found > 0.0 ? local / found : ImpostorPoint(input.views.x, input.uv0, 0.5);
    const float shade = ImpostorSunVisibility(normals, local, treeNormal, input.sunViews, input.sunWeights);
    const DrawData draw = draws[params.draw];
    // Feuillage mat (rugosité 0,8, comme les arbres de près) et immobile. L'ombre de l'arbre sur lui-même retire le
    // soleil ; son rayon, pour lire l'ombre des voisins plus près du soleil (Lighting.slang).
    return GBufferResult(float3(0.0), float2(0.0), base * draw.tint.rgb, GBufferImpostor, normal, normal,
                         float4(draw.surface.z, input.radius / ImpostorRadiusScale, shade, draw.surface.w));
}

// Ombre d'un arbre au loin (cascade params.cascade, forêts au loin) : son imposteur vu du soleil, profondeur seule. Le
// carré fait face au soleil (vu d'en dessous : la vue de l'horizon), la vue la plus proche de sa direction seulement.
struct ImpostorShadowOutput
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD; // dans la case de la vue, comme ImpostorUv
    nointerpolation uint view : VIEW;
};

[shader("vertex")]
ImpostorShadowOutput vertexImpostorShadow(uint vertex : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID)
{
    const FrameData f = frame[0];
    const float4 placement = treeInstances[instance * 2];
    float4 rotation = treeInstances[instance * 2 + 1];
    rotation.w = sqrt(saturate(1.0 - dot(rotation.xyz, rotation.xyz)));
    const float4 sphere = params.color;
    const float3 center = placement.xyz + TreeRotate(rotation, sphere.xyz * placement.w);
    const float radius = sphere.w * placement.w;
    const float4 inverse = float4(-rotation.xyz, rotation.w);
    float3 toSun = TreeRotate(inverse, f.toSun.xyz);
    toSun = normalize(float3(toSun.x, max(toSun.y, 0.0), toSun.z) + float3(0.0, 1.0e-4, 0.0));
    const uint2 nearest = uint2(round((EncodeHemiOctahedron(toSun) * 0.5 + 0.5) * float(ImpostorGrid - 1)));
    float3 right;
    float3 up;
    ImpostorBasis(toSun, right, up);
    const float2 corner = float2((vertex & 1u) != 0u ? 1.0 : -1.0, (vertex & 2u) != 0u ? -1.0 : 1.0) * 1.15;
    const float3 local = right * corner.x + up * corner.y;
    ImpostorShadowOutput output;
    output.view = nearest.y * ImpostorGrid + nearest.x;
    output.uv = ImpostorUv(output.view, local);
    const uint c = params.cascade;
    float4 m[4] = {f.cascades[c * 4 + 0], f.cascades[c * 4 + 1], f.cascades[c * 4 + 2], f.cascades[c * 4 + 3]};
    output.position = Transform(m, center + TreeRotate(rotation, local) * radius);
    return output;
}

[shader("fragment")]
void fragmentImpostorShadow(ImpostorShadowOutput input)
{
    const float2 uv = (float2(input.view % ImpostorGrid, input.view / ImpostorGrid) + clamp(input.uv, 0.002, 0.998))
                    / float(ImpostorGrid);
    // Niveau 1 fixe : les mips lointains diluent l'alpha des branches fines et l'ombre des conifères disparaissait.
    if (materialImages[NonUniformResourceIndex(params.material)].SampleLevel(uv, 1.0).a < 0.35) {
        discard;
    }
}
