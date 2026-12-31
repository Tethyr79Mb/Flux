// Composants : ce qui se voit : maillages, modèles, lumières, décalcomanies, zones d'éclairage.
#pragma once

#include "Flux/Math/Color.hpp"
#include "Flux/Math/Vector3.hpp"

#include <cstdint>
#include <string>

namespace Flux {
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
        // Vêtement (followParent) : zones du corps qu'il cache, par leur nom (BodyZones : « Buste Ventre BrasG… »).
        // La peau n'y est plus dessinée, pour qu'elle ne traverse pas le tissu quand le personnage bouge.
        std::string covers;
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
}
