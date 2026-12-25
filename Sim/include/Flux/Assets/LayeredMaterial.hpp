#pragma once

#include "Flux/SimExport.hpp"
#include "Flux/Assets/Image.hpp"
#include "Flux/Assets/Model.hpp"

#include <expected>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Flux {
    // Matériau multicouche (fichier .fluxmat, JSON) : jusqu'à MaxMaterialLayers matières répétées (peinture, métal nu,
    // saleté) posées dans l'ordre sur un matériau du glTF, chacune là où le dit un canal du masque. Le détail vient
    // des couches répétées, le masque (cuit dans Blender : usure des arêtes, saleté des creux) peut rester petit.
    // Chemins relatifs au dossier des assets.
    struct LayeredMaterialLayer
    {
        std::string name;
        // Images de la matière, telles que les donnent les bibliothèques (Poly Haven, ambientCG) ; assemblées en deux
        // au chargement (ModelMaterialLayer). Vide : aucune (couleur blanche, plat, rugosité et métal pleins).
        std::string colorImage;
        std::string normalImage;    // repère tangent, vert vers le haut (OpenGL) sauf normalDirectX
        std::string roughnessImage; // canal rouge
        std::string metallicImage;  // canal rouge
        std::string heightImage;    // canal rouge ; clair : en relief
        bool normalDirectX = false; // vert vers le bas : retourné à l'assemblage
        // Réglages ; images ignorées. metallic vaut 0 par défaut sans image de métal, 1 avec.
        ModelMaterialLayer settings;
    };

    // Sorte de surface d'un matériau : choisira les sons de pas, les effets d'impact et le frottement au contact (pas
    // encore lue par le jeu). Gardée dans le fichier par son identifiant (GetSurfaceKindId), pas par son numéro.
    enum class SurfaceKind : std::uint8_t {
        Unspecified,
        Metal,
        Rock,
        Soil,
        Sand,
        Ice,
        Glass,
        Concrete,
        Wood,
        Plastic,
        Rubber,
        Grass,
        Fabric,
        Count
    };
    // « metal », « rock »... ; vide pour Unspecified.
    FLUX_SIM_API std::string_view GetSurfaceKindId(SurfaceKind kind);
    // Identifiant inconnu : nullopt.
    FLUX_SIM_API std::optional<SurfaceKind> FindSurfaceKind(std::string_view id);

    // Verre posé par un .fluxmat (partie « glass ») à la place des réglages du glTF : verrière, hublot, vitre.
    struct MaterialGlass
    {
        float transmission = 1.0f; // part de la lumière qui traverse (0 à 1)
        Math::LinearColor color{1.0f, 1.0f, 1.0f, 1.0f}; // teinte de la lumière qui traverse (couleur de base)
        float roughness = 0.05f;
        float ior = 1.5f;
        float thickness = 0.01f; // m
        // Couleur après absorptionDistance mètres de verre ; distance 0 : pas d'absorption.
        Math::LinearColor absorptionColor{1.0f, 1.0f, 1.0f, 1.0f};
        float absorptionDistance = 0.0f;

        bool operator==(const MaterialGlass&) const = default;
    };

    struct LayeredMaterial
    {
        SurfaceKind surface = SurfaceKind::Unspecified;
        std::optional<MaterialGlass> glass; // aucun : le matériau du glTF reste ce qu'il est (verre ou non)
        std::string maskImage; // rouge, vert, bleu, alpha : un masque par couche, dans les UV du modèle
        std::vector<LayeredMaterialLayer> layers;
    };

    FLUX_SIM_API std::expected<LayeredMaterial, std::string> ParseLayeredMaterial(std::string_view text);
    FLUX_SIM_API std::string SerializeLayeredMaterial(const LayeredMaterial& material);

    // Matériaux multicouches d'un modèle, dans un fichier voisin (Raie.glb : Raie.materiaux.json) : nom du matériau du
    // glTF, fichier .fluxmat. Le modèle reste tel qu'exporté de Blender ; un même .fluxmat sert à plusieurs modèles.
    FLUX_SIM_API std::filesystem::path GetMaterialListPath(const std::filesystem::path& model);
    using MaterialList = std::vector<std::pair<std::string, std::string>>;
    FLUX_SIM_API std::expected<MaterialList, std::string> ParseMaterialList(std::string_view text);
    FLUX_SIM_API std::string SerializeMaterialList(const MaterialList& list);
    // Matériaux propres à un objet (ModelComponent::materials), par-dessus la liste du modèle : une ligne
    // « matériau du glTF=Materiaux/fichier.fluxmat » par partie. Lignes illisibles ignorées.
    FLUX_SIM_API MaterialList ParseObjectMaterials(std::string_view text);
    FLUX_SIM_API std::string SerializeObjectMaterials(const MaterialList& list);

    // Textes lus à la place des fichiers (aperçu de l'éditeur, pas encore enregistré), par chemin complet
    // (MaterialPreviewKey).
    using MaterialPreviews = std::unordered_map<std::string, std::string>;
    FLUX_SIM_API std::string MaterialPreviewKey(const std::filesystem::path& path);

    // Dit si le moteur a déjà l'image de cette clé (ModelData::sharedImages) : elle n'est alors ni lue ni assemblée.
    // Appelée depuis le fil de lecture des modèles.
    using SharedImageQuery = std::function<bool(std::string_view key)>;

    // Pose sur `data` les matériaux multicouches de sa liste : images lues et assemblées (ajoutées à data.images,
    // chaque image de couche avec sa clé dans data.sharedImages : chemins et dates des fichiers lus, une même matière
    // n'a qu'une texture pour tous les modèles), couches et masque dans ModelMaterial. Fichier absent ou illisible : message dans la console, matériau laissé
    // tel quel. `dependencies` reçoit les fichiers lus (et la liste, même absente) : le moteur relit le modèle quand
    // l'un d'eux change. Lent (décodage d'images) : sur le fil de lecture des modèles. previews : liste ou
    // .fluxmat montrés tels que l'éditeur les règle (nullptr : aucun). isShared : vide, tout est lu. overrides : matériaux de l'objet
    // (ParseObjectMaterials), posés à la place de ceux de la liste pour les mêmes parties.
    FLUX_SIM_API void ApplyLayeredMaterials(ModelData& data, const std::filesystem::path& modelPath,
                                            const std::filesystem::path& assetsDirectory,
                                            std::vector<std::filesystem::path>& dependencies,
                                            const MaterialPreviews* previews = nullptr,
                                            const SharedImageQuery& isShared = {}, const MaterialList& overrides = {});
    // Même chose pour un matériau décrit dans le code (banc d'essai de l'érosion), posé sur data.materials[materialIndex]
    // avec un masque déjà calculé (dans les UV du modèle) à la place de son image de masque.
    FLUX_SIM_API void ApplyLayeredMaterial(ModelData& data, std::size_t materialIndex, const LayeredMaterial& material,
                                           const std::filesystem::path& assetsDirectory,
                                           std::optional<ImageData> mask = std::nullopt);
}
