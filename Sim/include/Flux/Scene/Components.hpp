#pragma once

#include "Flux/Core/Uuid.hpp"
#include "Flux/Math/Color.hpp"
#include "Flux/Math/Quaternion.hpp"
#include "Flux/Math/Vector3.hpp"
#include "Flux/Math/WorldPosition.hpp"
#include "Flux/Planetology/TileErosion.hpp"

#include <entt/entity/entity.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Flux {
    using Entity = entt::entity;
    inline constexpr Entity NullEntity = entt::null;

    // Identifiant stable, sauvegardé : sert aux références entre entités (parent, cibles, undo).
    struct IdComponent
    {
        Uuid id;
    };

    struct NameComponent
    {
        std::string name;
    };

    // Transformation locale : relative au parent, ou au secteur pour une racine.
    // La position est en double pour rester précise jusqu'aux bords d'un secteur (1 million de km).
    struct TransformComponent
    {
        Math::Vector3d position;
        Math::Quaternionf rotation;
        Math::Vector3f scale{1.0f, 1.0f, 1.0f};
    };

    // Secteur d'une entité racine (absent : secteur 0). Voir Math::WorldPosition.
    struct SectorComponent
    {
        Math::Vector3i64 sector;
    };

    // Liens de la hiérarchie, en liste chaînée : aucune allocation par enfant. Les racines sont aussi chaînées entre elles.
    // Géré par Scene uniquement (CreateEntity, SetParent, DestroyEntity).
    struct HierarchyComponent
    {
        Entity parent = NullEntity;
        Entity firstChild = NullEntity;
        Entity lastChild = NullEntity; // ajout en fin de liste sans la parcourir
        Entity nextSibling = NullEntity;
        Entity previousSibling = NullEntity;
    };

    enum class MeshType : std::uint8_t {
        Cube,   // cube unité centré
        Sphere, // sphère de diamètre 1, centrée (scène des matériaux : reflets sur toutes les orientations)
    };

    struct MeshRendererComponent
    {
        MeshType mesh = MeshType::Cube;
        Math::LinearColor color{1.0f, 1.0f, 1.0f};
        // Lumière propre de la surface (écran, voyant, néon), ajoutée à l'éclairage : couleur x luminance, en cd/m²
        // (un écran 200 à 1000, un néon 5000 à 20 000). 0 : aucune. N'éclaire pas les objets voisins (il faut une
        // lumière pour cela).
        float luminance = 0.0f;
        // Surface : 0 plastique, peinture, bois ; 1 métal nu (sa couleur teinte ses reflets).
        float metallic = 0.0f;
        // 0 : lisse, reflets nets comme un miroir ; 1 : mate, reflets étalés.
        float roughness = 0.5f;
    };

    // Modèle 3D importé (glTF : .gltf ou .glb), placé par la transformation de l'entité. 1 unité du fichier = 1 mètre.
    struct ModelComponent
    {
        std::string model; // relatif au dossier des assets du projet, avec des « / » (models/Personnage.glb)
        Math::LinearColor tint{1.0f, 1.0f, 1.0f}; // multiplie les couleurs du modèle (blanc : inchangées)
        // Matériaux propres à cet objet (un Manta en cuivre, un autre en aluminium), par-dessus la liste du modèle :
        // « matériau du glTF=Materiaux/fichier.fluxmat » par ligne (ParseObjectMaterials). Chaque combinaison est un
        // modèle à part sur le GPU (géométrie copiée, images des couches partagées). Vide : ceux du modèle.
        std::string materials;
        // Coché : métal et rugosité ci-dessous pour tout le modèle, à la place de ceux de ses matériaux (couleur,
        // relief et occlusion du fichier gardés).
        bool overrideMaterial = false;
        float metallic = 1.0f;
        float roughness = 0.3f;
        // Version allégée (facultative), affichée quand la caméra est à plus de farDistance mètres de la sphère
        // englobant le modèle : une station de 850 000 triangles n'en garde que 110 000 vue de loin. Les deux
        // sont chargées ; tant que le modèle complet ne l'est pas, la version lointaine le remplace même de près.
        std::string farModel;
        float farDistance = 2000.0f;
        // Niveaux simplifiés faits au chargement (ModelData::lods), choisis selon la taille du modèle à l'écran.
        // lodBias : plus de 1 garde le détail plus loin (vaisseau du joueur, objet regardé de près), moins de 1 le
        // simplifie plus tôt (décor).
        bool automaticLod = true;
        float lodBias = 1.0f;
        // Éditeur (visualiseur de modèles) : niveau imposé, 0 le modèle complet ; -1 selon la distance. Pas enregistré.
        std::int32_t forcedLod = -1;
        // Décoché : pas dessiné (arme rangée) ; son squelette et ses animations suivent toujours.
        bool visible = true;
        // Coché (vêtement, armure) : le modèle, animé, prend la pose du modèle animé de l'entité parente, os appariés
        // par leur nom ; un os absent du parent garde sa place de repos sous son propre parent. L'entité est
        // ramenée sur son parent (Attachments::Update) : les os des deux modèles sont alors dans le même repère.
        bool followParent = false;
        // Poids des formes du modèle (morph targets : visage, silhouette), « nom=poids » par ligne
        // (ParseMorphWeights) ; une forme absente garde le poids du fichier. Un vêtement qui suit son parent prend
        // d'abord ceux du parent (formes de même nom), puis les siens.
        std::string morphs;
    };

    // Lumière de contour (« rim light ») : les bords de l'objet vus de profil s'éclairent de cette couleur, comme en
    // contre-jour, ce qui détache sa silhouette du fond (un vaisseau sur le noir de l'espace). Agit sur l'entité et
    // sur tous ses enfants (sur la racine d'un vaisseau : tout le vaisseau). Un effet de rendu, pas une lumière :
    // n'éclaire rien autour, ne fait pas d'ombre et n'est pas arrêtée par elles.
    struct RimLightComponent
    {
        Math::LinearColor color{0.45f, 0.7f, 1.0f};
        float intensity = 1.0f;
        float sharpness = 4.0f; // 1 : large dégradé vers le centre ; 8 et plus : fin liseré sur les bords
    };

    enum class LightType : std::uint8_t {
        Point, // dans toutes les directions (ampoule)
        Spot,  // dans un cône, vers le -z de l'entité (projecteur, lampe de plafond)
    };

    // Lumière placée dans la scène : éclaire les maillages à moins de `range` mètres, en s'affaiblissant comme le carré
    // de la distance, puis en s'éteignant en douceur à `range`. Ne fait pas d'ombre : elle traverse les murs (réglez
    // la portée).
    struct LightComponent
    {
        LightType type = LightType::Point;
        Math::LinearColor color{1.0f, 1.0f, 1.0f};
        // Flux lumineux, en lumens : ampoule de 100 W 1600, néon de bureau 3000, projecteur de hangar 100 000 et plus.
        // Éclairement face à elle : lumens / (4π d²) lux à d mètres (1600 lm : 127 lux à 1 m, 32 à 2 m). Un spot
        // garde l'éclat de la même ampoule nue, quelle que soit son ouverture.
        float lumens = 1600.0f;
        float range = 10.0f;     // mètres
        float angle = 60.0f;     // spot : ouverture totale du cône, en degrés
        float softness = 0.25f;  // spot : part du bord du cône qui s'estompe (0 : bord net, 1 : fondu depuis l'axe)
    };

    // Son joué pendant le jeu (muet dans l'éditeur à l'arrêt) : bruit, ambiance ou musique. Fichier WAV, OGG, MP3 ou
    // FLAC. En 3D, il vient de l'entité : plein volume jusqu'à minDistance, puis de plus en plus faible jusqu'au silence
    // à maxDistance, à gauche ou à droite selon la caméra. Sinon, même volume partout (musique, ambiance d'une scène).
    // Le code du jeu peut aussi le lancer et l'arrêter : voir AudioSystem.
    struct SoundComponent
    {
        std::string file;          // relatif aux assets
        float volume = 1.0f;       // 1 : celui du fichier
        float pitch = 1.0f;        // vitesse de lecture : 2 joue une octave plus haut et deux fois plus vite
        bool loop = false;
        bool playOnStart = true;   // dès le lancement du jeu ; sinon, quand le code du jeu le demande
        bool spatial = true;       // son 3D, placé sur l'entité
        float minDistance = 2.0f;  // mètres
        float maxDistance = 60.0f; // mètres : silence au-delà
        // Sur un vaisseau (ou un de ses enfants) : volume et hauteur montent avec sa vitesse (bruit des moteurs) ;
        // il se tait à l'arrêt.
        bool followShipSpeed = false;
    };

    // Ciel de la scène, autour de tout et à l'infini : un fond, la lumière ambiante et ce que reflètent les surfaces
    // lisses, plus le soleil (lumière principale et ses ombres) s'il n'y a pas de SunComponent. Généré (nébuleuse, bande galactique, étoiles) ou
    // tiré d'une image panoramique. Un seul ciel compte ; sans ciel, pas de fond (couleur unie), une lumière ambiante
    // grise et le soleil par défaut.
    struct SkyComponent
    {
        // Panorama (image 2:1, projection équirectangulaire) relatif aux assets ; vide : ciel généré.
        std::string image;
        // Luminance du fond (le blanc du panorama, ou la nébuleuse générée), en cd/m², comme celle de la lumière qu'il
        // donne. Le vrai ciel de nuit est bien plus sombre (0,001) : 20, avec l'exposition qui s'arrête à EV100 3, le
        // montre comme avant les unités physiques dans le noir de l'espace, et une planète éclairée en vue l'efface.
        float luminance = 20.0f;
        // Lumière ambiante et reflets : multiplie ce que le ciel éclaire (un ciel sombre éclaire peu).
        float ambient = 3.0f;
        // Ciel généré : le même pour une même graine.
        std::int32_t seed = 1;
        Math::LinearColor nebulaColor{0.30f, 0.10f, 0.45f};
        Math::LinearColor nebulaColor2{0.05f, 0.25f, 0.45f};
        float nebula = 0.6f;   // 0 : aucune nébuleuse, 1 : très dense
        float galaxy = 0.5f;   // bande de la galaxie (une traînée laiteuse sur un grand cercle)
        float stars = 0.5f;    // 0 : aucune étoile, 1 : beaucoup
        float starBrightness = 1.0f;
        // Soleil : d'où vient sa lumière, en degrés (hauteur au-dessus de l'horizon, direction autour de la verticale).
        float sunElevation = 63.0f;
        float sunAzimuth = 53.0f;
        Math::LinearColor sunColor{1.0f, 0.96f, 0.9f};
        float sunIlluminance = 116000.0f; // lux, sur une surface face au soleil (le Soleil vu de la Terre : 100 000 à 120 000)
        float sunSize = 1.5f;       // diamètre apparent du disque, en degrés
        // Exposition. Automatique : l'image s'éclaircit dans le noir et s'assombrit face au soleil, comme l'œil, entre
        // ses bornes en EV100 (plein soleil 15, ciel couvert 12, intérieur éclairé 7, pleine lune -2).
        bool autoExposure = true;
        float exposure = 0.0f;  // décalage de l'exposition automatique, en stops ; sans elle, réglage fixe : EV100 = 14,4 - exposure
        // Scène la plus sombre suivie (au-delà, l'image s'assombrit). Plus bas, dans le noir de l'espace, l'exposition
        // s'ouvrait tant que le reflet d'une verrière voilait tout l'écran.
        float minEv100 = 3.0f;
        float maxEv100 = 17.0f; // scène la plus claire suivie (au-delà, l'image se brûle)
        float adaptationSpeed = 3.0f; // par seconde, vers plus clair (3 : presque fini en une seconde) ; 3 fois moins vite vers plus sombre
        // Dans l'espace (hors de l'air d'une planète et d'un Intérieur), l'œil ne s'habitue pas au noir plus de ce nombre
        // de stops sous le gris moyen au soleil : le côté nuit d'une planète reste sombre.
        float spaceAdaptation = 3.0f;
        // Occlusion ambiante (GTAO, si les réglages graphiques l'activent) : la lumière ambiante assombrie dans les coins,
        // sous et entre les objets. Portée des obstacles (m), force (0 : aucune, 1 : normale), part de la fin de la
        // portée où un obstacle compte de moins en moins.
        float occlusionRadius = 2.0f;
        float occlusionIntensity = 1.0f;
        float occlusionFalloff = 0.6f;
        // Ombres de contact du soleil (si les réglages graphiques les activent, sans ray tracing) : distance cherchée vers
        // le soleil (m) et épaisseur supposée des objets vus (m), derrière laquelle la lumière passe.
        float contactShadowLength = 0.3f;
        float contactShadowThickness = 0.05f;
    };

    // Réglages du monde de la scène (comme les World Settings d'Unreal) : la gravité et l'air hors des planètes et des
    // vaisseaux, qui ont les leurs. Un seul compte ; sans lui, comme ses valeurs par défaut.
    struct WorldComponent
    {
        float gravity = 9.81f; // m/s², vers le -y du monde ; 0 : apesanteur (l'espace)
        float air = 0.0f;      // densité de l'air : 0 aucun, 1 comme au sol sur Terre (le vaisseau y est porté)
        // Freinage par l'air, ici comme dans l'atmosphère des planètes : la vitesse de chute qu'un objet simulé ou un
        // personnage ne dépasse pas dans un air comme sur Terre, sous 9,81 m/s². Plus d'air ou moins de gravité :
        // il tombe moins vite.
        float terminalSpeed = 55.0f; // m/s (un parachutiste à plat)
    };

    // Soleil : l'étoile de la scène, un objet posé dans l'espace (loin : la Terre est à 150 millions de km du sien). Sa
    // lumière, ses ombres et son disque dans le ciel viennent de sa position : sur une planète, il est haut à midi d'un
    // côté, se lève ou se couche sur le bord, et il fait nuit de l'autre côté. Il remplace le soleil du Ciel (hauteur
    // et direction) ; un seul compte. Ni lui ni la planète ne bougent pendant le jeu : pas de cycle jour / nuit.
    // Reflets du soleil dans l'objectif de la caméra.
    enum class SunRays : std::uint8_t {
        Star,   // branches d'étoile fines autour du disque
        Streak, // long trait horizontal de la couleur du disque, comme dans EVE Online
        None,
    };

    struct SunComponent
    {
        Math::LinearColor color{1.0f, 0.96f, 0.9f};    // couleur du disque vu dans le ciel
        Math::LinearColor lightColor{1.0f, 1.0f, 1.0f}; // couleur de la lumière (blanche, comme celle du Soleil)
        float illuminance = 116000.0f; // lux, sur une surface face à lui (le Soleil vu de la Terre : 100 000 à 120 000)
        float size = 0.53f;      // diamètre apparent du disque, en degrés (le Soleil vu de la Terre)
        SunRays rays = SunRays::Star;
    };

    // Orbite autour du Soleil de la scène (SunComponent), pour ranger un système autour de son étoile comme dans EVE
    // Online : l'objet (une planète, en général) est à `distance` millions de km du soleil, à `angle` degrés autour de
    // lui dans le plan horizontal (0 : vers +x) et `inclination` degrés au-dessus. Rien ne tourne pendant le jeu.
    // Distance nulle : prise de la position actuelle (Orbits::Update). Un enfant (une lune, enfant de sa planète) tourne
    // autour de son parent, dans le plan de son équateur. Ce qui est posé près d'une planète sans en être l'enfant ne
    // la suit pas quand l'orbite change.
    struct OrbitComponent
    {
        double distance = 0.0;
        double angle = 0.0;
        double inclination = 0.0;
    };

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
        // Sol, choisi au pixel (shaders/Mesh.slang, fragmentPlanet) : roche dans les pentes (color, roughness), plage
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
    };

    // Volume intérieur (cabine, couloir, station) : une boîte centrée sur l'entité, qui tourne et se déplace avec
    // elle. Dedans, la lumière ambiante et les reflets ne viennent plus du ciel (qui n'y entre pas) mais de `ambient`,
    // avec un fondu de `fade` mètres hors de ses bords (la boîte se pose sur le sol et les murs de la pièce). Le soleil, lui, est arrêté par les ombres.
    struct InteriorComponent
    {
        Math::Vector3f size{2.0f, 2.5f, 4.0f}; // mètres, multipliés par l'échelle de l'entité
        Math::LinearColor ambient{1.0f, 1.0f, 1.05f};
        float luminance = 30.0f; // cd/m², des murs autour (éclairés à 300 lux, comme un bureau : 50 ; un couloir : 10 à 20)
        float fade = 0.5f;
        // Décalage de l'exposition automatique quand la caméra est dedans, en stops (fondu avec `fade`) : négatif, la
        // pièce reste sombre et contrastée au lieu d'être remontée au gris moyen.
        float exposure = -1.0f;
        // Bornes de l'œil quand la caméra est dedans (EV100, fondues avec `fade`) : dans une pièce, l'image bouge peu
        // en regardant ses lampes ou une porte ouverte au soleil (triche voulue, choix de Bruno).
        float minEv100 = 3.0f;
        float maxEv100 = 7.0f;
    };

    // Sonde de reflets fixe : la scène photographiée depuis le centre de l'entité (six faces, objets et ciel), puis
    // floutée par rugosité comme le ciel (EnvironmentRenderer). Les surfaces dans sa boîte y lisent leurs reflets et leur
    // lumière diffuse, recalés sur les murs de la boîte (parallaxe) : le métal reflète la pièce et les objets voisins, plus
    // seulement le ciel. Refaite quand elle bouge, quand le ciel ou le soleil change et quand des modèles finissent de
    // charger ; sinon gardée (le sol des planètes, les arbres et l'eau n'y sont pas).
    struct ReflectionProbeComponent
    {
        Math::Vector3f size{10.0f, 5.0f, 10.0f}; // boîte d'influence et de parallaxe (m), multipliée par l'échelle de l'entité
        // Centre de la boîte depuis celui de l'entité (m, dans son repère) : la capture se fait à hauteur des objets
        // pendant que le bas de la boîte reste au sol, ses côtés sur les murs.
        Math::Vector3f boxOffset{};
        float fade = 1.0f;      // fondu vers le ciel, en dedans des bords (m)
        float intensity = 1.0f; // multiplie ce qu'elle renvoie
        float refresh = 0.0f;   // secondes entre deux captures ; 0 : seulement quand quelque chose change (voir plus haut)
    };

    // Décalcomanie : image projetée sur ce qui traverse sa boîte (numéro, logo, bande peinte, plaque en relief sur la
    // coque d'un vaisseau), posée dans le G-buffer après les modèles (DecalRenderer) ; enfant du vaisseau, elle le suit.
    // La boîte va de -size / 2 à size / 2 (m, multipliée par l'échelle de l'entité) ; l'image en couvre x et y (son haut
    // vers +y) et se pose le long de z sur les surfaces tournées vers +z, effacée sur celles vues trop de biais (flancs).
    // Elle peint tout objet opaque dans sa boîte, pas seulement son vaisseau : une boîte fine collée à la coque.
    struct DecalComponent
    {
        std::string image;       // couleur (sRGB), alpha : où elle se pose ; vide : toute la boîte (relief seul)
        std::string normalImage; // normales (convention OpenGL, celle de Blender) ; vide : pas de relief
        Math::Vector3f size{1.0f, 1.0f, 0.2f};
        Math::LinearColor tint{1.0f, 1.0f, 1.0f};
        float opacity = 1.0f;         // part de la couleur posée (0 : relief et matière seuls)
        float normalStrength = 1.0f;  // relief de normalImage
        float materialOpacity = 1.0f; // part de metallic et roughness qui remplace ceux de la surface (0 : gardés)
        float metallic = 0.0f;
        float roughness = 0.5f;
        bool visible = true;
    };

    // Réacteur : la flamme qui brûle dans la tuyère et en sort vers le +z de l'entité (l'arrière d'un vaisseau qui
    // regarde vers son -z), plus la lueur qu'elle jette autour. Son origine est au centre de la sortie de la tuyère ;
    // width et height donnent la taille de la sortie (une tuyère rectangulaire fait une flamme plate). Sur un vaisseau
    // (ShipComponent parent), elle suit la poussée de ses moteurs (ShipComponent::throttle) : au ralenti, retirée au
    // fond ; à fond (boost, mode voyage), des langues dépassent. Un effet de rendu, sans collision.
    struct ThrusterComponent
    {
        Math::LinearColor color{0.25f, 0.5f, 1.0f};
        Math::LinearColor warpColor{1.0f, 0.13f, 0.05f}; // en warp (ShipComponent::warpLevel)
        float width = 2.3f;      // m, sortie de la tuyère
        float height = 0.8f;     // m
        // En diamètres de la tuyère (la racine de width x height), pour aller à tous les vaisseaux : ce qui dépasse à
        // pleine poussée (0 : flamme cloisonnée) et la profondeur de la tuyère où elle brûle.
        float reach = 1.1f;
        float depth = 1.1f;
        float intensity = 1.0f;  // éclat de la flamme
        // Poussée montrée en vol quand les moteurs ne poussent pas (en freinant) ; à l'arrêt, la flamme est éteinte.
        float idle = 0.15f;
        float lightLumens = 8.0e6f; // flux de la lumière jetée autour à pleine poussée, en lumens (0 : aucune)
    };

    enum class ColliderShape : std::uint8_t {
        Box,     // size
        Sphere,  // radius
        Capsule, // radius et height, debout selon y
        Mesh,    // triangles d'un modèle glTF (mesh, sinon le modèle de l'entité) : décor ou coque, jamais simulé
    };

    // Collision et physique (Jolt) d'une entité, pendant le jeu seulement. La forme est dans le repère de l'entité :
    // elle suit sa transformation, échelle comprise. Comme « Simulate Physics » d'Unreal : sans simulation, l'entité
    // est un décor immobile (sol, mur) ; avec, elle tombe et se cogne. Un objet simulé doit être une racine de la
    // hiérarchie (sans parent) ou un enfant direct d'un vaisseau (ShipComponent) : la physique réécrit sa position et
    // sa rotation.
    struct ColliderComponent
    {
        ColliderShape shape = ColliderShape::Box;
        Math::Vector3f size{1.0f, 1.0f, 1.0f}; // boîte : le cube unité par défaut, comme le maillage Cube
        float radius = 0.5f;
        float height = 2.0f; // capsule : hauteur totale, extrémités arrondies comprises
        Math::Vector3f center; // décalage du centre de la forme
        // Maillage : fichier .glb/.gltf relatif aux assets du projet, souvent une version simplifiée du modèle
        // (sols, parois, marches). Vide : le modèle affiché (ModelComponent) de l'entité.
        std::string mesh;

        bool simulatePhysics = false;
        // N'arrête que la caméra qui suit le joueur (verrière d'un cockpit) : personnages et objets la traversent.
        bool cameraOnly = false;
        // Décor que le jeu déplace (plateforme d'ascenseur, porte) : il emporte les personnages posés dessus et pousse
        // les objets. Dans un vaisseau, il ne compte pas dans l'enveloppe qui le fait buter sur le sol.
        bool movable = false;
        float mass = 0.0f;          // kg, objet simulé ; 0 : d'après le volume (densité de 1000 kg/m³, celle de l'eau)
        float friction = 0.5f;
        float restitution = 0.0f;   // rebond : 0 aucun, 1 parfait
        float gravityFactor = 1.0f; // 0 : flotte (dans l'espace)
        // Pendant le jeu (non enregistré) : false, comme sans collision (roue d'un train rentré) ; réglages gardés.
        bool enabled = true;
    };

    // Étape d'un personnage qui s'assoit (SeatComponent) : les animations « s'asseoir » et « se lever » se jouent
    // en entier avant qu'il soit assis ou debout.
    enum class SeatState : std::uint8_t {
        Standing,
        SittingDown,
        Seated,
        StandingUp,
    };

    // Personnage qui marche (Jolt CharacterVirtual) : une capsule debout dont le bas est l'origine de l'entité,
    // comme les pieds d'un modèle glTF. Doit être une racine ou un enfant direct d'un vaisseau (ShipComponent).
    // Le joueur le dirige au clavier pendant le jeu
    // (ZQSD, Maj pour courir, Espace pour sauter, F pour s'asseoir) et la caméra le suit.
    struct CharacterComponent
    {
        float radius = 0.3f;
        float height = 1.8f;     // taille totale
        float walkSpeed = 2.0f;  // m/s
        float runSpeed = 5.0f;
        float jumpSpeed = 4.5f;  // m/s vers le haut au départ du saut (environ 1 m de haut)
        // m/s², pour démarrer et s'arrêter : sans elle, un appui bref le déplace à pleine vitesse pendant que
        // l'animation n'a pas eu le temps de passer à la marche (il glisse).
        float acceleration = 10.0f;
        bool player = true;      // dirigé par le joueur ; sinon, immobile (soumis à la gravité seulement)
        float groundSpeed = 0.0f; // vitesse horizontale mesurée pendant le jeu, m/s ; 0 en l'air (non enregistrée)
        float airTime = 0.0f;     // secondes passées en l'air (saut, chute) pendant le jeu ; 0 au sol (non enregistrée)
        // Posés par le jeu à chaque pas (non enregistrés) : ils multiplient les vitesses réglées, sans les changer.
        float runFactor = 1.0f;
        float jumpFactor = 1.0f;
        float accelerationFactor = 1.0f;
        bool canRun = true; // faux : il marche même si on lui demande de courir
        // Siège occupé pendant le jeu (non enregistrés) : tant qu'il en a un, le personnage y est posé, sans physique.
        Entity seat = NullEntity;
        SeatState seatState = SeatState::Standing;
        float seatTime = 0.0f; // secondes depuis le début de l'étape en cours
    };

    // Siège : le joueur s'y assoit (touche F, à moins de `reach` mètres de lui) et s'en relève (F). Son origine est
    // au sol, là où se posent les pieds du personnage, et il regarde vers son -z : le personnage assis aussi. Debout,
    // on en sort à un demi-mètre devant. Un siège d'un autre vaisseau que celui du joueur (ou du dehors) le fait
    // monter à bord : avec une grande portée, F près du vaisseau met directement au poste de pilotage. Le poste de pilotage dirige le vaisseau au-dessus de lui (ShipComponent) :
    // souris pour virer et cabrer, Z/S pour pousser en avant ou en arrière, Q/D pour glisser sur les côtés, Maj/Ctrl
    // pour monter et descendre, A/E pour rouler, Espace pour s'arrêter ; vue depuis l'œil du pilote (V : vue extérieure).
    struct SeatComponent
    {
        bool pilot = false;
        Math::Vector3f eye{0.0f, 1.3f, -0.35f}; // œil du personnage assis dans le repère du siège (vue cockpit)
        // Où le personnage se retrouve debout en se relevant, dans le repère du siège : un demi-mètre devant par
        // défaut (là où finit l'animation « se lever »), derrière dans un cockpit trop étroit pour passer devant.
        Math::Vector3f exit{0.0f, 0.0f, -0.5f};
        float reach = 1.5f; // m, distance du personnage au siège pour s'y asseoir
    };


    // Vaisseau ou station : un repère physique à lui. Ses descendants (sol, murs, caisses, personnages) sont simulés
    // dans son repère, avec une gravité artificielle vers son -y (le sol du pont) : on y marche pendant qu'il vole ou
    // tourne, sans glisser. Sa propre collision, s'il en a une, reste dans le repère de son parent (sa coque).
    // Pendant le jeu, il avance et tourne selon sa vitesse, que le pilote change depuis un poste de pilotage
    // (SeatComponent::pilot) ; la vitesse enregistrée est celle du départ.
    struct ShipComponent
    {
        float gravity = 9.81f;         // m/s², gravité artificielle ; 0 : apesanteur à bord
        Math::Vector3f velocity;       // m/s, dans les axes du vaisseau (-z : vers l'avant)
        Math::Vector3f angularVelocity; // °/s autour de ses axes (y : virer, x : tangage, z : roulis)
        float maxSpeed = 100.0f;       // m/s, en marche avant (le quart en arrière)
        float acceleration = 10.0f;    // m/s², moteurs à fond
        // Rotation commandée par le pilote, par axe (x : tangage, y : lacet, z : roulis) : vitesse au plus (°/s), et
        // accélération (°/s²) avec laquelle les propulseurs la prennent ou l'arrêtent. Une accélération faible donne
        // un vaisseau lourd, qui met du temps à entrer dans un virage et à en sortir.
        Math::Vector3f turnRate{30.0f, 25.0f, 50.0f};
        Math::Vector3f turnAcceleration{60.0f, 50.0f, 100.0f};
        float strafeSpeed = 10.0f;     // m/s, glissement sur les côtés, montée et descente (décoller, se poser)
        // Aide au pilotage là où il y a une gravité (planète, sol) : sans roulis commandé, les ailes reviennent à plat
        // (ShipComponent::levelRate), et le lacet tourne autour de la verticale du lieu. Éteinte par défaut (le vaisseau
        // garde l'assiette qu'on lui donne) ; touche H en vol. Allumée, elle s'efface en orbite (ShipInput::level).
        bool levelAssist = false;
        float levelRate = 1.5f;        // 1/s : vitesse de retour à plat (1,5 : l'inclinaison fond de 78 % par seconde)
        // Dans l'atmosphère d'une planète : vitesse à laquelle l'air range sa vitesse derrière son nez (1/s, au sol,
        // moins haut où l'air est moins dense ; comme un avion porté par ses ailes). Dans l'espace, rien : il garde
        // son inertie.
        float airGrip = 2.0f;
        // Boost (Maj tenue) : vitesse max et accélération multipliées d'autant, le vaisseau fonce vers l'avant ;
        // relâché, il revient à sa vitesse max.
        float boost = 2.0f;
        // Mode voyage (Tab : allumer, éteindre) : monte en régime en travelSpoolTime secondes jusqu'à travelFactor fois
        // sa vitesse max et son accélération ; il vire alors plus lentement (le tiers) et sa vitesse suit son nez.
        // Dans l'espace et la haute atmosphère, de plus en plus bridé à mesure que l'air s'épaissit ; l'air épais (vers
        // 6 km d'altitude sur Terre), le frein ou un atterrissage le coupent.
        float travelFactor = 10.0f;
        float travelSpoolTime = 3.0f;
        // Sans pilote, il tombe avec la gravité du lieu (planète, monde) jusqu'à se poser ; décoché : il reste où il
        // est (station, vaisseau amiral en orbite). Seulement à la racine de la scène et avec une collision.
        bool fallsWithoutPilot = true;
        // Pendant le jeu (non enregistrés) : posé sur le décor (ni rotation ni déplacement à plat), et vitesse de
        // croisière vers l'avant que le pilote a choisie (m/s ; négative : en arrière).
        bool grounded = false;
        float cruiseSpeed = 0.0f;
        bool travel = false;     // mode voyage demandé
        float travelLevel = 0.0f; // régime du mode voyage, de 0 (éteint) à 1
        // Poussée des moteurs vers l'avant, de 0 (coupés) à 1 (boost, mode voyage) : flammes des réacteurs
        // (ThrusterComponent). Retombe à 0 sans pilote.
        float throttle = 0.0f;
        // Régime du warp, de 0 (éteint) à 1 (chargé), tenu par le jeu : couleur des flammes (ThrusterComponent).
        float warpLevel = 0.0f;
        // Mené par un système du jeu (pilote automatique, warp) : le pilote ne le commande pas (Ships::Update), il ne
        // tombe pas et la physique ne le laisse pas au repos.
        bool autopilot = false;
        // Sans collision ni sol cherché sous lui (warp lancé : des milliers de km par image).
        bool passThrough = false;
    };

    // Un fondu en cours dans une couche d'un animateur : un état de son graphe, son cycle et sa part dans la pose.
    struct AnimatorFade
    {
        std::int16_t state = -1; // dans la couche du graphe ; -1 : l'animation de l'animateur (sans graphe)
        float phase = 0.0f;      // avancée de son cycle, de 0 à 1 (au-delà pour une animation bouclée)
        float rate = 0.0f;       // cycles par seconde au dernier pas : gardée pendant qu'elle s'efface
        float blend = 0.0f;      // valeur du paramètre de mélange au dernier pas, gardée de même
        float fade = 1.0f;       // fondu d'entrée, de 0 à 1 : part prise sur les fondus d'avant
        float fadeRate = 0.0f;   // avancée du fondu par seconde (1 / durée de la transition)
    };

    // Lecture d'une couche du graphe (corps entier, haut du corps…) : ses fondus en cours, du plus ancien au plus
    // récent, et sa part sur les couches d'avant.
    struct AnimatorLayer
    {
        static constexpr std::size_t MaxFades = 4; // au-delà, le plus ancien est lâché

        std::array<AnimatorFade, MaxFades> fades{};
        std::uint8_t fadeCount = 0;
        float weight = 1.0f;         // part atteinte, de 0 à 1, en route vers celle du graphe
        std::int16_t maskNode = -1;  // os de son masque dans ModelSkeleton::nodes ; -1 : tout le corps
        bool modelSpace = false;     // Graph::Layer::modelSpace
    };

    // Animation d'un modèle et sa part dans sa couche, calculée par la simulation (Animator::Update) et appliquée au
    // rendu.
    struct AnimationClipWeight
    {
        std::int16_t animation = -1; // indice dans ModelSkeleton::animations
        std::uint8_t layer = 0;      // couche de l'animateur
        bool loop = true;
        float time = 0.0f; // secondes
        float weight = 0.0f;
    };

    // Joue les animations du modèle de l'entité (ModelComponent) pendant le jeu ; dans l'éditeur, le modèle montre
    // la première image de son animation. Avec un graphe (.fluxanim), l'animation suit les états et les transitions
    // du graphe, selon ses paramètres : ceux d'un personnage (vitesse, allure, temps en l'air, siège :
    // AnimationParameters) sont posés par le moteur, les autres par le jeu. Sans graphe, l'animation choisie tourne.
    // Graphe du personnage du jeu, donné aux animateurs des anciennes scènes (sept animations nommées, avant les graphes).
    inline constexpr std::string_view DefaultCharacterGraph = "Animations/Personnage.fluxanim";

    struct AnimatorComponent
    {
        static constexpr std::size_t MaxLayers = 4;  // AnimationGraph::MaxLayers
        static constexpr std::size_t MaxClips = 32;  // deux animations mélangées par fondu

        std::string graph{};     // fichier .fluxanim ; vide : seulement animation
        std::string animation{}; // sans graphe : nom dans le fichier du modèle (vide : la première)
        float speed = 1.0f;      // vitesse de lecture (2 : deux fois plus vite)
        bool loop = true;        // sans graphe : sinon, s'arrête sur sa dernière image

        // Pendant le jeu (non enregistré), sans graphe : de 0 (début) à 1 (fin), l'animation montre ce moment au lieu
        // d'avancer seule (pièce menée par le jeu : train, volets). Négatif : elle avance.
        float position = -1.0f;

        // Lecture en cours (non enregistrée), couche par couche.
        std::array<AnimatorLayer, MaxLayers> layers{};
        std::uint8_t layerCount = 0;
        std::array<float, 16> parameters{}; // valeurs des paramètres du graphe (AnimationGraph::MaxParameters)
        bool started = false;               // paramètres et premiers états posés
        // Sortie pour le rendu : animations pondérées, de somme 1 dans chaque couche, vide avant le premier pas.
        std::array<AnimationClipWeight, MaxClips> clips{};
        std::uint8_t clipCount = 0;
    };

    // Accroche l'entité à un os du modèle animé de son parent (arme dans la main, casque sur la tête) : à chaque pas
    // du jeu, et dans l'éditeur sur la première image de l'animation, sa position et sa rotation suivent l'os, décalées
    // de position et rotation dans le repère de l'os. Son échelle reste la sienne.
    struct BoneAttachmentComponent
    {
        std::string bone{}; // nom du nœud dans le fichier du modèle du parent
        Math::Vector3f position;
        Math::Quaternionf rotation;
    };

    // Point de l'écran (ou de la vue de l'éditeur) auquel un élément d'interface est accroché.
    enum class ScreenAnchor : std::uint8_t {
        TopLeft,
        Top,
        TopRight,
        Left,
        Center,
        Right,
        BottomLeft,
        Bottom,
        BottomRight,
    };

    // Texte collé à l'écran (titre, menu), dessiné par-dessus la 3D. La transformation de l'entité est ignorée.
    // Taille et décalage sont en pixels d'un écran de 1080 lignes (ScreenUi::ReferenceHeight) : le texte garde
    // la même place dans toutes les résolutions, et dans la vue de l'éditeur.
    struct ScreenTextComponent
    {
        std::string text = "Texte";
        // Police du projet (.ttf, .otf), chemin relatif au dossier des assets (« Polices/Orbitron.ttf ») ; vide, ou
        // fichier illisible : Arimo, la police de l'interface.
        std::string font;
        float size = 64.0f;
        Math::LinearColor color{1.0f, 1.0f, 1.0f};
        ScreenAnchor anchor = ScreenAnchor::Center; // aussi le point du texte placé sur l'ancre (centre sur centre...)
        float offsetX = 0.0f; // vers la droite
        float offsetY = 0.0f; // vers le bas
    };

    // Manière dont une image à l'écran occupe la vue.
    enum class ScreenImageFit : std::uint8_t {
        Size,    // largeur et hauteur données (ou celles du fichier), placée par l'ancre et le décalage
        Stretch, // étirée sur toute la vue, proportions perdues
        Cover,   // couvre toute la vue en gardant ses proportions, le surplus est rogné (fond d'écran)
    };

    // Image collée à l'écran (logo, fond d'écran), dessinée par-dessus la 3D comme ScreenTextComponent, avec les
    // mêmes unités (pixels d'un écran de 1080 lignes).
    struct ScreenImageComponent
    {
        std::string image; // chemin relatif au dossier des assets du projet, avec des « / » (textures/logo.png)
        Math::LinearColor tint{1.0f, 1.0f, 1.0f}; // multiplie les couleurs de l'image (blanc : inchangées)
        float opacity = 1.0f;
        ScreenImageFit fit = ScreenImageFit::Size;
        // 0 : taille du fichier (1 pixel de l'image = 1 pixel de référence) ; une seule à 0 : proportions gardées.
        float width = 0.0f;
        float height = 0.0f;
        ScreenAnchor anchor = ScreenAnchor::Center;
        float offsetX = 0.0f;
        float offsetY = 0.0f;
    };

    // Interface construite dans l'éditeur d'interface (fichier .fluxui : fenêtres, boutons, cases...), affichée à
    // l'écran par-dessus la 3D comme les textes et les images. Pendant le jeu, elle réagit à la souris.
    struct InterfaceComponent
    {
        std::string file; // chemin relatif au dossier des assets, avec des « / » (interfaces/Menu.fluxui)
    };

    // Écran posé dans la scène (tableau de bord d'un cockpit, borne) : rectangle de width x height m centré sur l'entité,
    // face visible vers +z (l'avant d'un vaisseau est vers -z : un écran devant le pilote le regarde sans rotation).
    // L'interface `file` y est dessinée à chaque image où il est vu, dans une texture de `resolution` lignes (colonnes
    // selon ses proportions), lue comme sa lumière propre : lisible quelle que soit l'exposition, comme un vrai écran.
    struct WorldScreenComponent
    {
        std::string file; // interface (.fluxui), relative au dossier des assets
        float width = 0.4f;
        float height = 0.3f;
        std::int32_t resolution = 512;
        float luminance = 250.0f; // cd/m² du blanc (un écran de bureau : 250 ; en plein soleil : 1000)
        float roughness = 0.15f;  // vitre de l'écran : 0 miroir, 1 mate
    };

    // Étiquette flottante : un texte accroché à un point de la scène (le nom d'un matériau au-dessus de sa sphère),
    // dessiné à plat face à l'écran et toujours de la même taille, par-dessus la 3D (les objets devant ne le cachent
    // pas). Taille en pixels d'un écran de 1080 lignes, comme ScreenTextComponent.
    struct WorldLabelComponent
    {
        std::string text = "Étiquette";
        float size = 24.0f;
        Math::LinearColor color{1.0f, 1.0f, 1.0f};
        float height = 0.0f;      // m, le long du haut de l'entité (son +y tourné) : au-dessus de l'objet
        float maxDistance = 0.0f; // m ; au-delà, cachée ; 0 : visible de partout
        bool background = true;   // fond sombre derrière le texte, lisible sur un ciel clair
    };

    // Passe à une autre scène après un délai ou sur confirmation du joueur (écran de démarrage) : voir SceneChange.
    // Seulement pendant le jeu (Ars Solaris.exe, ou le mode Jouer de l'éditeur).
    struct SceneChangeComponent
    {
        std::string scene;     // scène à charger, relative au dossier des assets (scenes/Demo.scene.json)
        float delay = 3.0f;    // secondes ; 0 : pas de délai
        bool onConfirm = true; // aussi au clic gauche, sur Entrée ou Espace
        float elapsed = 0.0f;  // temps écoulé depuis le chargement de la scène (non enregistré)
    };

    // Exemplaire d'un prefab (fichier .prefab.json des assets : un objet tout monté, un vaisseau avec ses pièces), sur
    // sa racine. Ses pièces (PrefabLinkComponent) viennent du fichier à chaque chargement de la scène : modifier le
    // prefab modifie tous ses exemplaires. La scène n'enregistre que ce qui diffère du prefab (position, réglages
    // changés sur cet exemplaire, entités et composants ajoutés).
    struct PrefabInstanceComponent
    {
        std::string prefab; // relatif aux assets
    };

    // Exemplaire dont le prefab était introuvable ou illisible au chargement de la scène : gardé vide, avec son
    // PrefabInstanceComponent. Ses différences avec le prefab (texte JSON, vide s'il n'y en a pas) sont réécrites
    // telles quelles à l'enregistrement : il revient en entier quand le fichier du prefab revient.
    struct MissingPrefabComponent
    {
        std::string overrides;
    };

    // Pièce d'un exemplaire de prefab (sa racine comprise) : l'entité du prefab dont elle vient. Son identifiant dans
    // la scène est tiré de celui de l'exemplaire et de `source` : le même à chaque chargement.
    struct PrefabLinkComponent
    {
        Entity instance = NullEntity; // racine de l'exemplaire (PrefabInstanceComponent)
        Uuid source;                  // identifiant de l'entité dans le fichier du prefab
    };

    // Composants d'un fichier de scène dont le type n'est pas enregistré (module de jeu absent ou ancien) :
    // gardés tels quels (clé, texte JSON) et réécrits à la sauvegarde, pour ne jamais perdre de données.
    // `fields` : champs inconnus d'un composant connu (scène enregistrée sur une autre branche ou un moteur plus
    // récent) ; le composant est chargé sans eux, ils sont remis à la sauvegarde (clé du composant, objet JSON).
    struct UnknownComponentsComponent
    {
        std::vector<std::pair<std::string, std::string>> components;
        std::vector<std::pair<std::string, std::string>> fields;
    };
}
