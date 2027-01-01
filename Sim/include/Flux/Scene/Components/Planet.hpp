// Composants : les planètes et ce qui modifie leur sol, leurs plantes et leurs nuages.
#pragma once

#include "Flux/Math/Color.hpp"
#include "Flux/Planetology/TileErosion.hpp"

#include <cstdint>
#include <string>

namespace Flux {
    // Planète en cube-sphère centrée sur l'entité (qui la fait tourner ; son échelle est ignorée) : une sphère de
    // `radius` mètres déformée par un relief généré (le même pour une même graine), plus détaillée près de la caméra
    // (Flux/Planetology/Planet.hpp). Son sol est solide (personnages, objets simulés, vaisseaux qui se posent) et elle
    // attire vers son centre jusqu'à deux rayons de distance ; au-delà, c'est la gravité du monde (PhysicsWorld). Son
    // atmosphère colore le ciel et voile le lointain.
    struct PlanetComponent
    {
        float radius = 60000.0f; // m, au niveau zéro du relief
        float relief = 800.0f;   // m, hauteur des plus hautes montagnes (et profondeur des creux)
        // m, écart entre les grandes crêtes : les montagnes et les collines gardent cette taille quel que soit le rayon
        // (sinon elles grandiraient avec lui). Une planète trop petite pour elles les garde à sa mesure.
        float mountainWidth = 50000.0f;
        // m, écart entre deux chaînes de montagnes : les zones de montagnes et de collines, ce qui les tord et le détail
        // des plaines gardent cette taille quel que soit le rayon. Plus petit : chaînes plus serrées, moins de plaines.
        // Par défaut, la taille qu'ils ont naturellement à 200 km de rayon (relief réglé sur la scène Gameplay).
        float zoneWidth = 420000.0f;
        // m, taille des continents (et des océans entre eux) : la même quel que soit le rayon. Par défaut, leur taille à
        // 200 km de rayon ; plus grand, de plus grands continents.
        float continentWidth = 840000.0f;
        // Forme du relief (Planetology::ReliefShape), 1 : comme à l'origine. Part des terres en montagne (largeur des
        // chaînes) et en collines, hauteur des collines, chance qu'un sommet pousse (0 à 1), détail fin des plaines et des
        // reliefs, profondeur des ravines, érosion (versants lisses), déformation (côtes et chaînes tordues).
        float mountainShare = 1.0f;
        float hillShare = 1.0f;
        float hillHeight = 1.0f;
        float peakDensity = 0.85f;
        float plainRoughness = 1.0f;
        float reliefRoughness = 1.0f;
        float gullyDepth = 1.0f;
        float gullyDetail = 1.5f; // place laissée aux ravines fines sur les flancs des grandes (1 : peu, 3 : beaucoup)
        float erosion = 1.0f;
        float warp = 1.0f;
        // Ondulations douces des plaines (pas des collines) : écart en mètres entre creux et bosses (0 : aucune), et
        // longueur d'onde de la plus grande (les deux suivantes font sa moitié et son quart). Effacées dans les montagnes.
        float undulationHeight = 120.0f;
        float undulationWidth = 6000.0f;
        // Paysages par région (hors montagnes) : plaines lisses, vallons, plateaux et buttes à falaises se succèdent.
        // landscapes : leur force (0 : aucun, les plaines sont toutes pareilles) ; landscapeWidth : écart entre deux
        // régions semblables ; hauteur et largeur des plateaux, puis des vallons (m).
        float landscapes = 1.0f;
        float landscapeWidth = 150000.0f;
        float mesaHeight = 220.0f;
        float mesaWidth = 18000.0f;
        float valeHeight = 140.0f;
        float valeWidth = 4500.0f;
        std::int32_t seed = 1;
        // Sol, choisi au pixel (shaders/PlanetGround.slang, fragmentPlanet) : roche dans les pentes (color, roughness), plage
        // de sable jusqu'à beachHeight mètres au-dessus du niveau de la mer (elle suit la mer), neige au-dessus de
        // snowLevel (en % du relief, au-dessus du niveau zéro : elle suit quand le relief change). Ailleurs, le climat choisit (biomes) : la température baisse vers les pôles (axe y
        // de la planète) et en altitude (6,5 °C par km) ; l'humidité (bruit à grande échelle, plus forte près de la
        // mer) va de déserts (sable) à prairies (herbe) en passant par la terre nue ; le froid jaunit l'herbe
        // (toundra) puis la couvre de neige.
        // Avec les images du dossier Textures/Sol des assets (un sous-dossier par matière : roche, herbe, terre, sable,
        // neige), chaque matière est une texture plaquée sur le relief et les couleurs ci-dessous ne servent plus (les
        // teintes, si) ; sans elles, couleurs unies.
        // Sans zones : roche partout (une lune).
        Math::LinearColor color{0.42f, 0.38f, 0.33f};
        float roughness = 0.9f;
        bool zones = true;
        Math::LinearColor grassColor{0.07f, 0.11f, 0.035f};
        Math::LinearColor sandColor{0.5f, 0.42f, 0.3f};
        Math::LinearColor snowColor{0.85f, 0.88f, 0.92f};
        Math::LinearColor soilColor{0.14f, 0.09f, 0.055f};
        // Teintes des textures du sol, multipliées à leur couleur sans changer leur luminosité : blanc (ou un gris) garde
        // l'image telle quelle, un jaune clair la dore. L'herbe est verdie : son image, brun olive en moyenne, se confond
        // de loin avec la roche et la terre.
        Math::LinearColor rockTint{1.0f, 1.0f, 1.0f};
        Math::LinearColor grassTint{0.25f, 1.0f, 0.2f};
        Math::LinearColor soilTint{1.0f, 1.0f, 1.0f};
        Math::LinearColor sandTint{1.0f, 1.0f, 1.0f};
        Math::LinearColor snowTint{1.0f, 1.0f, 1.0f};
        // Couleurs de la roche-mère (0 à 1) : granit, calcaire, grès et basalte teintent la roche, le sable et la terre
        // par régions de plusieurs dizaines de km (basalte sombre). 0 : la même couleur partout.
        float lithologyTint = 1.0f;
        // Strates : bancs de roche horizontaux, visibles dans les pentes et les falaises (rien sur la collision). Force
        // (0 : aucune ; nettes dans le calcaire et le grès, en coulées épaisses dans le basalte, presque rien dans le
        // granit), épaisseur d'un banc (m ; ils se groupent par ~5 et par ~25) et hauteur de leurs plis sur des km (m).
        float strata = 1.0f;
        float strataThickness = 2.5f;
        float strataFolds = 60.0f;
        // Roche à nu : sur les pentes à partir de rockSlope (°, pour une terre moyenne : plus tôt sur les crêtes, plus
        // tard au fond des vallons) ; au-dessus de rockLine (% du relief, comme snowLevel), l'étage rocheux : roche dès
        // 10° et éboulis, ni herbe ni arbres. Les arbres ne poussent pas non plus sur la roche des pentes.
        float rockSlope = 28.0f;
        float rockLine = 45.0f;
        // Textures du sol à plusieurs échelles (pour que la descente ne montre aucun saut) : chaque image est plaquée
        // à 4 tailles, groundScale puis x4, x16 et x64 (m, puissance de 2 de 1 à 8) ; la plus petite jusqu'à
        // groundScaleDistance (m), chaque suivante à une distance 4 fois plus grande, en fondu. Au-delà de
        // groundAverageDistance (m), la couleur moyenne de chaque matière (moins de lectures). groundMacroTint : force
        // des variations de teinte sur des centaines de mètres et des kilomètres (0 : clarté seule), les mêmes à
        // toute altitude, pour un sol varié vu de haut.
        float groundScale = 4.0f;
        float groundScaleDistance = 40.0f;
        float groundAverageDistance = 8000.0f;
        float groundMacroTint = 1.0f;
        // Litière (feuilles et brindilles) sous les forêts, à la place de l'herbe, et terre sèche craquelée sur le plat
        // des régions sèches, entre le désert et la prairie : 0 aucune, 1 normale, jusqu'à 2 (plus étendue). Avec les
        // textures du sol (litiere, sec) ; sans elles, une teinte de la terre.
        float litter = 1.0f;
        float dryGround = 1.0f;
        float temperature = 20.0f;      // °C à l'équateur, au niveau zéro
        float poleTemperature = -30.0f; // °C aux pôles
        float humidity = 0.5f;          // 0 : planète désertique, 1 : très humide
        // Climat sec (Mars) : pas de ceintures de pluie selon la latitude (équateur humide, forêts tempérées), rien ne
        // pousse (ni herbe, ni arbres, ni forêts au loin) ; le sable couvre le plus sec même quand il gèle, la terre nue
        // le reste. Sur Terre, le sable ne vient qu'au chaud et la neige dès qu'il gèle.
        bool dryClimate = false;
        // °C sous lesquels le sol se couvre de neige (entièrement 6 °C plus bas) : -2 comme sur Terre ; bien plus bas
        // pour une planète froide et sèche, dont seuls les pôles portent une calotte (Mars : -100 environ).
        float frostTemperature = -2.0f;
        float beachHeight = 10.0f; // m au-dessus du niveau de la mer (seaLevel)
        float snowLevel = 65.0f;
        // Océan : une surface lisse au niveau de la mer (seaLevel, en % du relief comme le sable), au-dessus du fond qui
        // garde son relief. Claire là où il est peu profond (on voit le fond), de la couleur de l'eau au large.
        bool ocean = true;
        float seaLevel = 0.0f;
        Math::LinearColor waterColor{0.01f, 0.045f, 0.07f};
        // Dégradé de l'eau : shallowWaterColor près du bord, waterColor au large ; à shallowWaterDepth m de fond, l'eau
        // a fait les deux tiers du chemin vers waterColor.
        Math::LinearColor shallowWaterColor{0.03f, 0.16f, 0.16f};
        float shallowWaterDepth = 12.0f;
        // Vue sous la mer : distance où l'on ne voit presque plus rien (m) et teinte de la lumière qui porte le plus loin
        // (le reste s'éteint plus vite : le rouge d'abord dans l'eau de mer).
        float waterClarity = 30.0f;
        Math::LinearColor waterTint{0.25f, 0.8f, 1.0f};
        // Vagues (Flux/Planetology/OceanWaves.hpp) : une mer levée par un vent de waveWind (m/s) soufflant vers
        // waveDirection (degrés depuis l'est, vers le nord) sur waveFetch (km, la distance sur laquelle il souffle :
        // plus elle est longue, plus la houle est haute et longue). waveChoppiness : crêtes pointues (0 : vagues rondes) ;
        // waveSpread : 0,5 houle rangée dans le vent, 2 mer croisée. Le hasard vient de la graine de la planète.
        float waveWind = 8.0f;
        float waveDirection = 0.0f;
        float waveFetch = 100.0f;
        float waveChoppiness = 0.9f;
        float waveSpread = 1.0f;
        float gravity = 9.81f; // m/s², au niveau du sol ; décroît comme 1 / distance² au-dessus
        // Atmosphère (Flux/Planetology/Atmosphere.hpp) : ciel coloré vu du sol, brume au loin, halo vu de l'espace.
        float atmosphere = 1.0f;          // densité : 0 aucune, 1 comme sur Terre
        float atmosphereHeight = 30000.0f; // m au-dessus du sol, là où elle s'arrête (presque tout est dans le bas)
        Math::LinearColor skyColor{0.175f, 0.41f, 1.0f}; // ce que l'air diffuse le plus : bleu sur Terre, orangé sur Mars
        // Poussières de l'air (diffusion de Mie : la brume blanchâtre, le halo autour du soleil). dust : quantité (1 comme
        // sur Terre ; Mars, à l'air mince mais chargé, des dizaines de fois plus). dustColor : ce qu'elles renvoient de
        // chaque couleur plutôt que de l'absorber (gris clair sur Terre ; ocre sur Mars : le bleu absorbé teinte le ciel
        // de jour en caramel). dustHeight : leur hauteur (1 : le bas de l'air comme sur Terre, jusqu'à ~6,7 : mêlées à
        // tout l'air, comme sur Mars). dustHalo : la lumière qu'elles diffusent continue droit (0 : dans tous les sens,
        // 0,95 : un halo serré autour du soleil) ; dustBlueHalo : le bleu plus droit que le rouge (sur Mars, ~0,15 :
        // le coucher bleu, le reste du ciel ocre).
        float dust = 1.0f;
        Math::LinearColor dustColor{0.909091f, 0.909091f, 0.909091f};
        float dustHeight = 1.0f;
        float dustHalo = 0.76f;
        float dustBlueHalo = 0.0f;
        // Couleur moyenne de la planète vue de l'espace (albédo), pour la lumière qu'elle renvoie sur les vaisseaux et
        // les lunes proches (Flux/Planetology/PlanetLight.hpp) : estimée depuis le sol, la mer, les nuages et l'air, ou
        // spaceAlbedo quand autoSpaceAlbedo est décoché (la Terre : 0,3 environ).
        bool autoSpaceAlbedo = true;
        Math::LinearColor spaceAlbedo{0.3f, 0.3f, 0.32f};
        // Prés et forêts plus vifs vus de l'espace, où l'air les voile de bleu : 0, comme au sol. Rien ne change sous la
        // moitié de l'atmosphère (OrbitGround dans shaders/GroundCover.slang).
        float spaceVegetation = 1.0f;
        // Air plus clair vu de l'espace : la part du voile bleu retirée au-dessus du sol vu d'aplomb (0 : l'air réel). Le
        // bord du disque garde son bleu, et rien ne change sous la moitié de l'atmosphère (SkyRenderer, AirOnlyTo).
        float spaceClarity = 0.7f;
        // Terres nues plus chaudes, mer plus bleue et côtes soulignées d'un liseré clair, vues de l'espace (OrbitGround,
        // Ocean.slang) ; 0 : les couleurs du sol.
        float spaceColors = 1.0f;
    };

    // Cratères d'une planète (modificateur du relief, sur l'entité de son PlanetComponent), pour les lunes et les
    // planètes sans air : creusés dans le relief, sur le GPU (tuiles) comme sur le CPU (collision). De toutes tailles,
    // du plus grand au plus petit, beaucoup plus de petits que de grands (comme sur la Lune). Chacun : une cuvette, un
    // rebord relevé, des éjectas autour ; les grands ont un fond plat et un pic central. En mètres, indépendants du
    // réglage « Relief » de la planète (une lune peut n'avoir que ses cratères).
    struct CraterComponent
    {
        // 0 : aucun ; jusqu'à 1, chance qu'une place porte un cratère ; au-delà, plusieurs réseaux superposés (jusqu'à
        // 4 : un sol saturé, chaque unité coûte un réseau de plus par taille).
        float density = 1.5f;
        float maxRadius = 8000.0f;     // m, rayon des plus grands (au plus 12 % du rayon de la planète)
        float minRadius = 15.0f;       // m, rayon des plus petits (environ ; au plus 10 tailles, chacune moitié de la précédente)
        float smallShare = 1.0f;       // part des petits par rapport aux grands, 1 : comme sur la Lune
        float depth = 0.2f;            // profondeur d'un cratère frais (du rebord au fond) / son diamètre
        float rimHeight = 0.04f;       // hauteur du rebord au-dessus du sol / diamètre
        float wear = 0.5f;             // 0 à 1 : usure des plus vieux (rebord et cuvette adoucis)
        float complexRadius = 3000.0f; // m, rayon à partir duquel un cratère prend un fond plat et un pic central
    };

    // Érosion d'une planète (modificateur du relief, sur l'entité de son PlanetComponent) : de vraies vallées, creusées
    // par l'eau qui coule de la pluie jusqu'à la mer (ou au point le plus bas), sur une carte de toute la planète
    // (Flux/Planetology/ErosionMap.hpp). Calculée une fois depuis la graine sur un fil à part (plusieurs secondes sur
    // une grande planète), puis relue du cache bin/Cache ; le détail fin du relief reste par-dessus.
    struct ErosionComponent
    {
        float cellSize = 1000.0f;   // m, finesse de la carte (au plus 2 048 mailles par côté de face)
        float strength = 1.0f;      // vitesse de creusement des cours d'eau
        float rain = 1.0f;          // pluie (débit de chaque maille)
        float valleyDepth = 0.3f;   // creusement le plus profond, en fraction du relief
        float valleySlope = 20.0f;  // °, pente des versants des vallées
        float channelArea = 4.0f;   // mailles drainées à partir desquelles l'eau creuse (en dessous : crêtes intactes)
        float riverArea = 50.0f;    // km² drainés à partir desquels un cours d'eau a son lit (sable, berges, forêts)
        float riverWidth = 60.0f;   // m, largeur du lit des plus grands fleuves (0 : pas de lit)
        float riverMinWidth = 20.0f; // m, largeur du lit des plus petites rivières (au plus riverWidth)
        bool lakes = true;          // eau dans les creux de la carte que l'eau remplit (couleur de l'eau de Planète)
        float lakeArea = 2.0f;      // km², surface d'un lac au moins
        float lakeDepth = 20.0f;    // m, profondeur d'un lac au moins (les creux moins profonds : la rivière les traverse)
        float lakeShare = 3.0f;     // %, part des terres sous les lacs au plus (les plus grands gardés, les autres percés)
        float deposition = 1.0f;    // dépôts : part de la matière venue de l'amont gardée là où le courant faiblit (0 : aucun)
    };

    // Banc d'essai de l'érosion à la demande par tuile (Planetology/TileErosion.hpp, scène Rendu/Erosion) : une surface
    // plate de tiles x tiles tuiles, centrée sur l'entité, recalculée en arrière-plan quand un réglage change (la
    // console donne le temps de calcul). Pas de collision. Les réglages des gouttes sont en mailles : les mêmes à toute
    // finesse.
    struct ErosionTestComponent
    {
        Planetology::TileErosionView view = Planetology::TileErosionView::Tiles;
        Planetology::TileSeam seam = Planetology::TileSeam::Overlap;
        bool showTiles = false; // une tuile sur deux plus sombre (damier)
        std::int32_t seed = 1;
        std::int32_t tiles = 8;       // tuiles par côté
        std::int32_t tileCells = 128; // mailles par côté d'une tuile
        float cellSize = 2.0f;        // m
        float height = 800.0f;        // m, amplitude du relief de départ
        float scale = 1500.0f;        // m, plus grande longueur d'onde
        float ridges = 0.7f;          // 0 : bosses arrondies, 1 : crêtes vives
        std::int32_t octaves = 6;
        float coarseCell = 32.0f;     // m, maille de la carte grossière
        float coarseDrops = 0.5f;     // gouttes par maille grossière
        float drops = 0.2f;           // gouttes par maille fine
        std::int32_t life = 64;       // pas d'une goutte au plus
        float inertia = 0.1f;
        float capacity = 2.0f;
        float erosion = 0.15f;
        float deposition = 0.1f;
        float evaporation = 0.02f;
        float radius = 2.0f;          // mailles
        float overlap = 0.5f;         // part d'une tuile ajoutée aux fenêtres (bande de fondu des raccords)
        float filterDepth = 9.0f;     // m
        float filterSpacing = 48.0f;  // m
        std::int32_t filterOctaves = 4;
        std::int32_t motifs = 4;          // motifs d'érosion calculés une fois (vue Motifs)
        std::int32_t motifCells = 256;    // mailles par côté d'un motif
        float motifSlope = 0.5f;          // pente du plan érodé
        float motifDrops = 1.0f;          // gouttes par maille
        float motifStrength = 1.0f;
        // Textures du sol des planètes (Textures/Sol) : herbe partout, roche sur les pentes plus raides que rockAngle
        // (fondu sur rockBlend degrés), répétées tous les textureSize mètres. Sans : couleur unie.
        bool textured = true;
        float rockAngle = 32.0f;   // °
        float rockBlend = 8.0f;    // °
        float textureSize = 4.0f;  // m
        Math::LinearColor color{0.30f, 0.27f, 0.24f, 1.0f}; // roche brune claire (sans textures)
        float roughness = 0.9f;
    };

    enum class LawnTestMethod : std::uint8_t {
        Stored, // brins fabriqués une fois et gardés en mémoire vidéo
        Direct, // les mêmes brins refaits à chaque image, pour mesurer la différence
    };

    // Essai d'une herbe instanciée (shaders/LawnTest.slang, scène Rendu/Pelouse) : quelques carrés de pelouse fabriqués
    // une fois par le GPU, puis répétés autour de la caméra. Une pelouse carrée centrée sur l'entité (sa position seule
    // compte), sur un relief en formule, sans collision. Une seule par scène : la première trouvée.
    // Sur l'entité d'une planète qui a de la végétation (scène Rendu/PelousePlanete) : posée sur son sol à la place de son
    // herbe, là où elle en montre. method, size, bare, relief, green et earth n'y servent pas : la planète les donne.
    struct LawnTestComponent
    {
        LawnTestMethod method = LawnTestMethod::Stored;
        float size = 400.0f;         // m, côté de la pelouse
        std::int32_t variants = 8;   // carrés différents
        float density = 2000.0f;     // brins par m²
        float tuftBlades = 50.0f;    // brins par touffe : plus il y en a, plus les touffes sont grosses et espacées
        float tuftRadius = 0.05f;    // m, du pied d'une touffe moyenne
        float height = 0.22f;        // m, d'un brin moyen
        float width = 0.008f;        // m
        float disorder = 0.7f;       // 0 : touffes serrées et dressées, 1 : très ouvertes, brins en tous sens
        float dry = 0.25f;           // part de brins secs
        float bare = 0.15f;          // part de terre nue
        float fullDistance = 6.0f;   // m : tous les brins jusque-là, puis moins et plus larges
        float range = 150.0f;        // m : plus de brins au-delà (la couleur du pré reste sur le sol)
        float wind = 0.3f;
        float windDistance = 25.0f;  // m : brins immobiles au-delà
        float reliefHeight = 1.5f;   // m
        float reliefLength = 40.0f;  // m, longueur d'onde
        Math::LinearColor green{0.065f, 0.135f, 0.03f};
        Math::LinearColor dryColor{0.36f, 0.29f, 0.13f};
        Math::LinearColor earth{0.13f, 0.09f, 0.055f};
    };

    // Végétation d'une planète (sur l'entité de son PlanetComponent) : des arbres semés par le GPU autour de la caméra,
    // toujours aux mêmes endroits (Planetology/VegetationRenderer.hpp). Seulement là où pousserait l'herbe du sol : pente
    // douce, assez humide, ni plage, ni neige, ni gel ; en forêts (cover : part de ces plaines couverte) plutôt
    // qu'éparpillés. Détaillé de près, simplifié au-delà de lodDistance (il fait aussi les ombres), imposteur (le
    // détaillé photographié sous 64 vues, deux triangles par arbre) au-delà de farDistance, tous gardés jusqu'à range ;
    // plus loin, la couleur des forêts sur le sol. Le modèle lointain sert le temps que l'imposteur soit pris. Pas de
    // collision.
    struct VegetationComponent
    {
        // Biomes de la planète (fichiers .biome.json, 8 au plus) : chacun dit où il pousse (zone du relief, altitude,
        // climat), ses forêts et ses espèces d'arbres (.espece.json). Dans l'ordre : chacun prend ce que les précédents
        // laissent là où il convient, les plus particuliers d'abord. Vide : case inutilisée.
        std::string biome1 = "Vegetation/Biomes/Marais.biome.json";
        std::string biome2 = "Vegetation/Biomes/Desert.biome.json";
        std::string biome3 = "Vegetation/Biomes/Montagne.biome.json";
        std::string biome4 = "Vegetation/Biomes/Taiga.biome.json";
        std::string biome5 = "Vegetation/Biomes/Pinede.biome.json";
        std::string biome6 = "Vegetation/Biomes/Plaine.biome.json";
        std::string biome7;
        std::string biome8;
        // Imposteurs tôt : au-delà de 200-300 m, les aiguilles des maillages sont plus fines qu'un pixel et les arbres
        // se dégarnissent (12 % de la silhouette couverte contre 60 % pour l'imposteur, mesuré le 2026-11-16).
        // Simplifié jusqu'à farDistance quand lodDistance est plus petit ; égaux (réglage de Bruno), le détaillé passe
        // directement à l'imposteur, en fondu (VegetationRenderer::ImpostorFadeShare).
        float lodDistance = 200.0f; // m
        float farDistance = 200.0f;
        float range = 5000.0f;    // m : plus aucun arbre au-delà (la couleur des forêts reste sur le sol)
        float understoryRange = 1500.0f; // m : plus de sous-bois au-delà (VegetationBiome::understory), au plus range
        // Éclairage du feuillage (shaders/Mesh.slang, ShadeFoliage) : de combien la lumière du soleil déborde sur les
        // feuilles tournées de l'autre côté (0 : pas du tout), et la part qui traverse une feuille vue à contre-jour.
        float leafWrap = 0.3f;
        float leafTransmission = 0.4f;
        // Herbe (shaders/Grass.slang) : brins générés par le GPU autour de la caméra, là où le sol montre de l'herbe.
        // Densité de près (brins par m², 0 : pas d'herbe), hauteur et largeur moyennes d'un brin, distance où les
        // derniers disparaissent (au-delà, l'image de l'herbe du sol), force du vent (0 : immobile, 1 : couché à moitié).
        float grassDensity = 200.0f;
        float grassHeight = 0.5f;  // m
        float grassWidth = 0.03f;  // m
        float grassRange = 150.0f;  // m
        float grassWind = 0.35f;
        // Part des brins qui portent une fleur, dans une tache fleurie moyenne (0 : aucune) ; plus au chaud.
        float grassFlowers = 0.04f;
    };

    // Nuages d'une planète (sur l'entité de son PlanetComponent) : une couche de `thickness` mètres d'épaisseur à
    // partir de `altitude` mètres au-dessus du niveau zéro, marchée en volume par le GPU (Planetology/CloudRenderer,
    // shaders/Clouds.slang) : vus du sol comme de l'espace, ils font de l'ombre au sol, à l'eau et aux objets. Ils
    // dérivent vers l'est (autour de l'axe y de la planète).
    struct CloudsComponent
    {
        float altitude = 4000.0f;  // m au-dessus du niveau zéro du relief : la base des nuages
        float thickness = 1500.0f; // m, des plus épais
        float coverage = 0.5f;     // part du ciel couverte, de 0 (aucun) à 1 (couvert)
        float opacity = 0.9f;      // des nuages les plus épais
        float size = 8000.0f;      // m, taille des grandes formations
        float speed = 10.0f;       // m/s à l'équateur ; négatif : vers l'ouest
        Math::LinearColor color{1.0f, 1.0f, 1.0f};
        // Vus de haut (Clouds.slang, CloudDensityAbove) : de combien la couche est plus haute que vue du sol, pour que les
        // nuages y aient du relief. Passage progressif en descendant. 0 : la même forme qu'au sol.
        float spaceRelief = 4.0f;
        // Carte météo (Planetology/WeatherMap) : régions couvertes et dégagées à l'échelle de la planète, autour de
        // `coverage` qui reste la moyenne.
        float weatherContrast = 1.0f;  // écart entre les régions (0 : la même couverture partout)
        float weatherScale = 1.0f;     // taille des régions
        float weatherWind = 1.0f;      // de combien les vents les étirent et les enroulent (0 : taches rondes)
        std::int32_t cyclones = 6;     // dépressions en spirale
        std::int32_t weatherSeed = 1;
    };
}
