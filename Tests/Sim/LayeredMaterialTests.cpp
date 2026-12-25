// Matériaux multicouches (.fluxmat) : lecture, écriture, et images assemblées au chargement d'un modèle.
#include "Check.hpp"

#include "Flux/Assets/Image.hpp"
#include "Flux/Assets/LayeredMaterial.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace Flux;

namespace {
    void WriteText(const std::filesystem::path& path, std::string_view text) {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream(path, std::ios::binary) << text;
    }

    // Image 2 x 2 d'une seule couleur, écrite en PNG.
    void WriteImage(const std::filesystem::path& path, std::uint8_t r, std::uint8_t g, std::uint8_t b) {
        ImageData image;
        image.size = {2, 2};
        for (int i = 0; i < 4; ++i) {
            image.rgba.insert(image.rgba.end(), {r, g, b, 255});
        }
        const std::vector<std::uint8_t> png = EncodePng(image);
        std::filesystem::create_directories(path.parent_path());
        std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    }
}

bool RunLayeredMaterialTests() {
    // Lecture : valeurs par défaut, canal du masque, métal nul sans image de métal.
    constexpr std::string_view Text = R"({
        "format": "flux.material", "version": 1, "mask": "Modeles/Test/usure.png",
        "layers": [
            { "name": "Peinture", "colorImage": "Couches/peinture.png", "tint": [0.5, 0.25, 1.0], "tiling": 8, "detail": true },
            { "name": "Métal nu", "mask": "g", "normalImage": "Couches/metal-normales.png", "metallicImage": "Couches/metal.png",
              "normalDirectX": true, "sharpness": 8, "heightInfluence": 0.75, "rotation": 90 }
        ]
    })";
    const auto material = ParseLayeredMaterial(Text);
    CHECK(material.has_value());
    CHECK(material->maskImage == "Modeles/Test/usure.png");
    CHECK(material->layers.size() == 2);
    const LayeredMaterialLayer& paint = material->layers[0];
    CHECK(paint.settings.maskChannel == -1);
    CHECK(paint.settings.metallic == 0.0f);
    CHECK(paint.settings.tiling == 8.0f);
    CHECK(paint.settings.detail && !material->layers[1].settings.detail);
    CHECK(paint.settings.tint.g == 0.25f);
    const LayeredMaterialLayer& metal = material->layers[1];
    CHECK(metal.settings.maskChannel == 1);
    CHECK(metal.settings.metallic == 1.0f);
    CHECK(metal.normalDirectX);
    CHECK(metal.settings.sharpness == 8.0f);

    // Écrit puis relu : le même matériau.
    const auto again = ParseLayeredMaterial(SerializeLayeredMaterial(*material));
    CHECK(again.has_value());
    CHECK(again->maskImage == material->maskImage);
    CHECK(again->layers.size() == 2);
    CHECK(again->layers[1].normalImage == metal.normalImage);
    CHECK(again->layers[1].normalDirectX);
    CHECK(again->layers[0].settings.detail && !again->layers[1].settings.detail);
    CHECK(again->layers[1].settings.maskChannel == 1);
    CHECK(again->layers[1].settings.heightInfluence == 0.75f);
    CHECK(again->layers[1].settings.rotation == 90.0f);
    CHECK(again->layers[0].settings.rotation == 0.0f);
    CHECK(again->layers[0].settings.metallic == 0.0f);
    CHECK(again->layers[0].settings.tint.r == 0.5f);

    // Surface : lue, réécrite, non précisée si absente ou inconnue (le matériau reste lisible).
    CHECK(material->surface == SurfaceKind::Unspecified);
    const auto copper = ParseLayeredMaterial(R"({"surface": "metal", "layers": []})");
    CHECK(copper.has_value() && copper->surface == SurfaceKind::Metal);
    CHECK(ParseLayeredMaterial(SerializeLayeredMaterial(*copper))->surface == SurfaceKind::Metal);
    CHECK(SerializeLayeredMaterial(*material).find("surface") == std::string::npos);
    const auto future = ParseLayeredMaterial(R"({"surface": "lave", "layers": []})");
    CHECK(future.has_value() && future->surface == SurfaceKind::Unspecified);
    for (std::size_t i = 1; i < static_cast<std::size_t>(SurfaceKind::Count); ++i) {
        CHECK(FindSurfaceKind(GetSurfaceKindId(static_cast<SurfaceKind>(i))) == static_cast<SurfaceKind>(i));
    }

    // Verre : partie « glass » lue, bornée, réécrite ; sans couches, le fichier reste lisible.
    const auto glass = ParseLayeredMaterial(R"({"glass": {"transmission": 2, "color": [1, 0.5, 0.25], "ior": 1.33,
                                                          "absorptionColor": [0.5, 0.5, 1], "absorptionDistance": 0.1}})");
    CHECK(glass.has_value() && glass->glass && glass->layers.empty());
    CHECK(glass->glass->transmission == 1.0f && glass->glass->color.g == 0.5f && std::abs(glass->glass->ior - 1.33f) < 1.0e-6f);
    CHECK(glass->glass->roughness == MaterialGlass{}.roughness && glass->glass->absorptionColor.r == 0.5f);
    const auto glassAgain = ParseLayeredMaterial(SerializeLayeredMaterial(*glass));
    CHECK(glassAgain.has_value() && glassAgain->glass == glass->glass);
    CHECK(!material->glass && SerializeLayeredMaterial(*material).find("glass") == std::string::npos);
    CHECK(!ParseLayeredMaterial(R"({"glass": 1})").has_value());
    CHECK(!ParseLayeredMaterial(R"({"glass": {"color": [1, 1]}})").has_value());

    // Refusés : trop de couches, canal inconnu, répétition nulle bornée.
    CHECK(!ParseLayeredMaterial(R"({"layers": [{}, {}, {}, {}, {}]})").has_value());
    CHECK(!ParseLayeredMaterial(R"({"layers": [{"mask": "x"}]})").has_value());
    CHECK(!ParseLayeredMaterial(R"({"layers": 3})").has_value());
    CHECK(ParseLayeredMaterial(R"({"layers": [{"tiling": 0}]})")->layers[0].settings.tiling > 0.0f);

    // Liste d'un modèle : Raie.glb -> Raie.materiaux.json.
    CHECK(GetMaterialListPath("Modeles/Raie/Raie.glb").filename() == "Raie.materiaux.json");
    const auto list = ParseMaterialList(R"({"materials": {"Coque": "Materiaux/Coque.fluxmat"}})");
    CHECK(list.has_value() && list->size() == 1 && (*list)[0].first == "Coque");
    CHECK(!ParseMaterialList(R"({"materials": {"Coque": 3}})").has_value());

    // Chargement : couches posées sur le matériau nommé, images assemblées en deux par couche.
    const std::filesystem::path assets = std::filesystem::temp_directory_path() / "FluxLayeredMaterialTests";
    std::filesystem::remove_all(assets);
    WriteText(assets / "Modeles/Test/Test.materiaux.json", R"({"materials": {"Coque": "Materiaux/Coque.fluxmat", "Absent": "x.fluxmat"}})");
    WriteText(assets / "Materiaux/Coque.fluxmat", Text);
    WriteImage(assets / "Modeles/Test/usure.png", 0, 200, 0);
    WriteImage(assets / "Couches/peinture.png", 10, 20, 30);
    WriteImage(assets / "Couches/metal-normales.png", 128, 40, 255);
    WriteImage(assets / "Couches/metal.png", 220, 0, 0);

    ModelData data;
    data.materials.resize(2);
    data.materials[0].name = "Verre";
    data.materials[1].name = "Coque";
    std::vector<std::filesystem::path> dependencies;
    ApplyLayeredMaterials(data, assets / "Modeles/Test/Test.glb", assets, dependencies);
    CHECK(data.materials[0].layers.empty());
    const ModelMaterial& hull = data.materials[1];
    CHECK(hull.layers.size() == 2);
    CHECK(hull.layerMaskImage >= 0);
    CHECK(data.images[static_cast<std::size_t>(hull.layerMaskImage)].rgba[1] == 200);
    // Peinture : couleur sans hauteur (alpha neutre, bord qui ne suit que le masque), pas d'image de données.
    const ModelMaterialLayer& paintLayer = hull.layers[0];
    CHECK(paintLayer.colorImage >= 0 && paintLayer.dataImage == -1);
    const std::vector<std::uint8_t>& color = data.images[static_cast<std::size_t>(paintLayer.colorImage)].rgba;
    CHECK(color[0] == 10 && color[2] == 30 && color[3] == 128);
    CHECK(paintLayer.heightInfluence == 0.0f);
    // Métal : normale DirectX retournée (vert 40 -> 215), rugosité pleine sans image, métal du canal rouge.
    const ModelMaterialLayer& metalLayer = hull.layers[1];
    CHECK(metalLayer.colorImage == -1 && metalLayer.dataImage >= 0);
    const std::vector<std::uint8_t>& packed = data.images[static_cast<std::size_t>(metalLayer.dataImage)].rgba;
    CHECK(packed[0] == 128 && packed[1] == 215 && packed[2] == 255 && packed[3] == 220);
    CHECK(metalLayer.normalScale == 1.0f);
    // Suivis : la liste, le matériau, ses images (relu si l'un change).
    const auto follows = [&](const std::filesystem::path& path) { return std::ranges::find(dependencies, path) != dependencies.end(); };
    CHECK(follows(assets / "Modeles/Test/Test.materiaux.json"));
    CHECK(follows(assets / "Materiaux/Coque.fluxmat"));
    CHECK(follows(assets / "Couches/metal.png"));

    // Sans liste : rien de changé, la liste suivie quand même (son apparition relit le modèle).
    ModelData plain;
    plain.materials.resize(1);
    dependencies.clear();
    ApplyLayeredMaterials(plain, assets / "Modeles/Test/Autre.glb", assets, dependencies);
    CHECK(plain.materials[0].layers.empty() && plain.images.empty());
    CHECK(dependencies.size() == 1);
    // Liste écrite puis relue (inspecteur d'un modèle).
    const auto written = ParseMaterialList(SerializeMaterialList({{"Coque", "Materiaux/Aluminium.fluxmat"}}));
    CHECK(written.has_value() && written->size() == 1 && (*written)[0].second == "Materiaux/Aluminium.fluxmat");

    // Aperçu de l'éditeur : le texte réglé remplace le fichier, sans l'écrire.
    MaterialPreviews previews;
    previews[MaterialPreviewKey(assets / "Materiaux/Coque.fluxmat")] = R"({"layers": [{"name": "Seule", "tiling": 3}]})";
    ModelData previewed;
    previewed.materials.resize(1);
    previewed.materials[0].name = "Coque";
    dependencies.clear();
    ApplyLayeredMaterials(previewed, assets / "Modeles/Test/Test.glb", assets, dependencies, &previews);
    CHECK(previewed.materials[0].layers.size() == 1 && previewed.materials[0].layers[0].tiling == 3.0f);
    // Verre posé par le .fluxmat : remplace couleur, métal et rugosité, passe dans la passe triée.
    previews[MaterialPreviewKey(assets / "Materiaux/Coque.fluxmat")] = R"({"glass": {"color": [0.2, 0.4, 0.6], "roughness": 0.1}})";
    ModelData glazed;
    glazed.materials.resize(1);
    glazed.materials[0].name = "Coque";
    dependencies.clear();
    ApplyLayeredMaterials(glazed, assets / "Modeles/Test/Test.glb", assets, dependencies, &previews);
    const ModelMaterial& pane = glazed.materials[0];
    CHECK(pane.blend && pane.transmission == 1.0f && pane.metallic == 0.0f && pane.roughness == 0.1f);
    CHECK(pane.baseColor.b == 0.6f && pane.baseColor.a == 1.0f && pane.layers.empty());

    // Bibliothèque : chaque image de couche porte sa clé, la même pour un autre modèle qui lit le même matériau.
    CHECK(data.sharedImages.size() == 2);
    ModelData second;
    second.materials.resize(1);
    second.materials[0].name = "Coque";
    dependencies.clear();
    std::vector<std::string> asked;
    ApplyLayeredMaterials(second, assets / "Modeles/Test/Test.glb", assets, dependencies, nullptr, [&](std::string_view key) {
        asked.emplace_back(key);
        return true;
    });
    CHECK(second.sharedImages.size() == 2);
    for (const ModelData::SharedImage& shared : second.sharedImages) {
        CHECK(std::ranges::find(asked, shared.key) != asked.end());
        CHECK(std::ranges::any_of(data.sharedImages, [&](const ModelData::SharedImage& s) { return s.key == shared.key; }));
        // Déjà sur le GPU : ni lue ni assemblée.
        CHECK(second.images[static_cast<std::size_t>(shared.image)].rgba.empty());
    }
    // Réglages décidés sur les chemins : peinture sans hauteur, métal avec normales ; images toujours suivies.
    CHECK(second.materials[0].layers[0].heightInfluence == 0.0f);
    CHECK(second.materials[0].layers[1].normalScale == 1.0f);
    CHECK(std::ranges::find(dependencies, assets / "Couches/metal.png") != dependencies.end());
    // Le masque reste propre au modèle.
    CHECK(second.materials[0].layerMaskImage >= 0 && !second.images[static_cast<std::size_t>(second.materials[0].layerMaskImage)].rgba.empty());
    // Fichier modifié : autre clé (autre texture), l'ancienne n'est plus lue.
    std::filesystem::last_write_time(assets / "Couches/metal.png",
                                     std::filesystem::last_write_time(assets / "Couches/metal.png") + std::chrono::seconds(10));
    ModelData third;
    third.materials.resize(1);
    third.materials[0].name = "Coque";
    ApplyLayeredMaterials(third, assets / "Modeles/Test/Test.glb", assets, dependencies);
    CHECK(third.sharedImages.size() == 2 && third.sharedImages[0].key == data.sharedImages[0].key
          && third.sharedImages[1].key != data.sharedImages[1].key);

    // Matériaux de l'objet : texte du composant relu à l'identique, posés par-dessus la liste du modèle.
    const MaterialList objectList = ParseObjectMaterials("Coque=Materiaux/Cuivre.fluxmat\nmauvaise ligne\nVerre=Materiaux/Verre.fluxmat");
    CHECK(objectList.size() == 2 && objectList[0].first == "Coque" && objectList[1].second == "Materiaux/Verre.fluxmat");
    CHECK(ParseObjectMaterials(SerializeObjectMaterials(objectList)) == objectList);
    CHECK(SerializeObjectMaterials({}).empty() && ParseObjectMaterials("").empty());
    WriteText(assets / "Materiaux/Cuivre.fluxmat", R"({"layers": [{"name": "Cuivre", "colorImage": "Couches/peinture.png", "tiling": 5}]})");
    ModelData coppered;
    coppered.materials.resize(2);
    coppered.materials[0].name = "Verre";
    coppered.materials[1].name = "Coque";
    dependencies.clear();
    ApplyLayeredMaterials(coppered, assets / "Modeles/Test/Test.glb", assets, dependencies, nullptr, {},
                          ParseObjectMaterials("Coque=Materiaux/Cuivre.fluxmat"));
    CHECK(coppered.materials[1].layers.size() == 1 && coppered.materials[1].layers[0].tiling == 5.0f);
    CHECK(std::ranges::find(dependencies, assets / "Materiaux/Cuivre.fluxmat") != dependencies.end());
    // Sans liste du modèle, ceux de l'objet seuls.
    ModelData alone;
    alone.materials.resize(1);
    alone.materials[0].name = "Coque";
    ApplyLayeredMaterials(alone, assets / "Modeles/Test/Autre.glb", assets, dependencies, nullptr, {},
                          ParseObjectMaterials("Coque=Materiaux/Cuivre.fluxmat"));
    CHECK(alone.materials[0].layers.size() == 1);
    std::filesystem::remove_all(assets);
    return true;
}
