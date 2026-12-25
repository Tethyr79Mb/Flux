#include "Flux/Assets/LayeredMaterial.hpp"

#include "Flux/Assets/Image.hpp"
#include "Flux/Core/Log.hpp"
#include "Flux/Platform/Filesystem.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <map>
#include <optional>
#include <set>

namespace Flux {
    namespace {
        using Json = nlohmann::json;
        using Result = std::expected<void, std::string>;

        constexpr std::string_view MaterialFormat = "flux.material";
        constexpr std::array<std::string_view, 4> Channels{"r", "g", "b", "a"};
        constexpr std::array<std::string_view, static_cast<std::size_t>(SurfaceKind::Count)> SurfaceIds{
            "", "metal", "rock", "soil", "sand", "ice", "glass", "concrete", "wood", "plastic", "rubber", "grass", "fabric"};

        Result ReadNumber(const Json& object, const char* key, float& value) {
            const auto found = object.find(key);
            if (found == object.end()) {
                return {};
            }
            if (!found->is_number()) {
                return std::unexpected(std::format("« {} » doit être un nombre", key));
            }
            value = found->get<float>();
            return {};
        }

        Result ReadText(const Json& object, const char* key, std::string& value) {
            const auto found = object.find(key);
            if (found == object.end()) {
                return {};
            }
            if (!found->is_string()) {
                return std::unexpected(std::format("« {} » doit être un texte", key));
            }
            value = found->get<std::string>();
            return {};
        }

        Result ReadLayer(const Json& object, LayeredMaterialLayer& layer) {
            if (!object.is_object()) {
                return std::unexpected("chaque couche doit être un objet { ... }");
            }
            ModelMaterialLayer& s = layer.settings;
            for (const auto& [key, text] : {std::pair{"name", &layer.name}, std::pair{"colorImage", &layer.colorImage},
                                            std::pair{"normalImage", &layer.normalImage},
                                            std::pair{"roughnessImage", &layer.roughnessImage},
                                            std::pair{"metallicImage", &layer.metallicImage},
                                            std::pair{"heightImage", &layer.heightImage}}) {
                if (auto read = ReadText(object, key, *text); !read) {
                    return read;
                }
            }
            if (const auto found = object.find("normalDirectX"); found != object.end()) {
                if (!found->is_boolean()) {
                    return std::unexpected("« normalDirectX » doit être true ou false");
                }
                layer.normalDirectX = found->get<bool>();
            }
            if (const auto found = object.find("detail"); found != object.end()) {
                if (!found->is_boolean()) {
                    return std::unexpected("« detail » doit être true ou false");
                }
                s.detail = found->get<bool>();
            }
            // Sans image de métal, une couche est de la matière non métallique tant qu'on ne dit pas le contraire.
            s.metallic = layer.metallicImage.empty() ? 0.0f : 1.0f;
            for (const auto& [key, value] : {std::pair{"metallic", &s.metallic}, std::pair{"roughness", &s.roughness},
                                             std::pair{"tiling", &s.tiling}, std::pair{"normalScale", &s.normalScale},
                                             std::pair{"opacity", &s.opacity}, std::pair{"sharpness", &s.sharpness},
                                             std::pair{"heightInfluence", &s.heightInfluence},
                                             std::pair{"rotation", &s.rotation}}) {
                if (auto read = ReadNumber(object, key, *value); !read) {
                    return read;
                }
            }
            if (const auto tint = object.find("tint"); tint != object.end()) {
                if (!tint->is_array() || tint->size() != 3 || !std::ranges::all_of(*tint, &Json::is_number)) {
                    return std::unexpected("« tint » doit être [rouge, vert, bleu] (linéaire, 1 : inchangé)");
                }
                s.tint = {(*tint)[0].get<float>(), (*tint)[1].get<float>(), (*tint)[2].get<float>(), 1.0f};
            }
            std::string mask = "none";
            if (auto read = ReadText(object, "mask", mask); !read) {
                return read;
            }
            const auto channel = std::ranges::find(Channels, mask);
            if (channel == Channels.end() && mask != "none") {
                return std::unexpected(std::format("couche « {} » : « mask » vaut r, g, b, a ou none", layer.name));
            }
            s.maskChannel = channel == Channels.end() ? -1 : static_cast<int>(channel - Channels.begin());
            // Bornes : une répétition nulle ou un bord infiniment net n'ont pas de sens (division, NaN dans le shader).
            s.tiling = std::max(s.tiling, 1.0e-3f);
            s.sharpness = std::max(s.sharpness, 1.0f);
            s.opacity = std::clamp(s.opacity, 0.0f, 1.0f);
            s.metallic = std::clamp(s.metallic, 0.0f, 1.0f);
            s.roughness = std::clamp(s.roughness, 0.0f, 1.0f);
            s.rotation = std::clamp(s.rotation, 0.0f, 180.0f);
            return {};
        }

        Result ReadColor(const Json& object, const char* key, Math::LinearColor& color) {
            const auto found = object.find(key);
            if (found == object.end()) {
                return {};
            }
            if (!found->is_array() || found->size() != 3 || !std::ranges::all_of(*found, &Json::is_number)) {
                return std::unexpected(std::format("« {} » doit être [rouge, vert, bleu] (linéaire, 0 à 1)", key));
            }
            const std::array<float*, 3> channels{&color.r, &color.g, &color.b};
            for (std::size_t c = 0; c < 3; ++c) {
                *channels[c] = std::clamp((*found)[c].get<float>(), 0.0f, 1.0f);
            }
            return {};
        }

        Result ReadGlass(const Json& object, MaterialGlass& glass) {
            if (!object.is_object()) {
                return std::unexpected("« glass » doit être un objet { ... }");
            }
            for (const auto& [key, value] : {std::pair{"transmission", &glass.transmission}, std::pair{"roughness", &glass.roughness},
                                             std::pair{"ior", &glass.ior}, std::pair{"thickness", &glass.thickness},
                                             std::pair{"absorptionDistance", &glass.absorptionDistance}}) {
                if (auto read = ReadNumber(object, key, *value); !read) {
                    return read;
                }
            }
            for (const auto& [key, color] : {std::pair{"color", &glass.color}, std::pair{"absorptionColor", &glass.absorptionColor}}) {
                if (auto read = ReadColor(object, key, *color); !read) {
                    return read;
                }
            }
            glass.transmission = std::clamp(glass.transmission, 0.0f, 1.0f);
            glass.roughness = std::clamp(glass.roughness, 0.0f, 1.0f);
            glass.ior = std::clamp(glass.ior, 1.0f, 3.0f);
            glass.thickness = std::max(glass.thickness, 0.0f);
            glass.absorptionDistance = std::max(glass.absorptionDistance, 0.0f);
            return {};
        }

        // Images d'un fichier, lues une fois même si plusieurs couches les partagent.
        class ImageReader {
            public:
            ImageReader(const std::filesystem::path& assets, std::vector<std::filesystem::path>& dependencies)
                : m_assets(assets), m_dependencies(dependencies) {}

            // Suivie (le modèle est relu quand elle change), même si elle n'est pas lue.
            std::filesystem::path Track(const std::string& relative) {
                std::filesystem::path path = m_assets / Platform::PathFromUtf8(relative);
                if (m_tracked.insert(relative).second) {
                    m_dependencies.push_back(path);
                }
                return path;
            }

            // Clé d'une image assemblée à partir de ces fichiers : chemins et dates, pour qu'un fichier modifié donne
            // une autre texture. Vide si aucun fichier.
            std::string Key(char kind, std::initializer_list<const std::string*> relatives, bool flipped) {
                std::string key;
                for (const std::string* relative : relatives) {
                    if (relative->empty()) {
                        key += '|';
                        continue;
                    }
                    std::error_code error;
                    const auto time = std::filesystem::last_write_time(Track(*relative), error);
                    key += std::format("|{}@{}", *relative, error ? 0 : time.time_since_epoch().count());
                }
                if (key.find_first_not_of('|') == std::string::npos) {
                    return {};
                }
                return std::format("{}{}{}{}", kind, flipped ? "!" : "", Platform::ToGenericUtf8(m_assets), key);
            }

            const ImageData* Read(const std::string& relative) {
                if (relative.empty()) {
                    return nullptr;
                }
                auto [found, created] = m_images.try_emplace(relative);
                if (created) {
                    const std::filesystem::path path = Track(relative);
                    auto image = LoadImageFile(path);
                    if (image) {
                        found->second = std::move(*image);
                    } else {
                        Log::Warning("matériau multicouche : image {} : {}", relative, image.error());
                    }
                }
                return found->second ? &*found->second : nullptr;
            }

            private:
            const std::filesystem::path& m_assets;
            std::vector<std::filesystem::path>& m_dependencies;
            std::map<std::string, std::optional<ImageData>> m_images;
            std::set<std::string> m_tracked;
        };

        // Canal `channel` du pixel (x, y) d'une image de taille `size`, lu au plus proche dans `image` (tailles
        // différentes : rare, les bibliothèques donnent toutes les images d'une matière à la même taille).
        std::uint8_t Fetch(const ImageData* image, Math::Vector2i size, int x, int y, int channel, std::uint8_t missing) {
            if (!image) {
                return missing;
            }
            const int sx = image->size.x == size.x ? x : x * image->size.x / size.x;
            const int sy = image->size.y == size.y ? y : y * image->size.y / size.y;
            return image->rgba[(static_cast<std::size_t>(sy) * static_cast<std::size_t>(image->size.x) + static_cast<std::size_t>(sx)) * 4
                               + static_cast<std::size_t>(channel)];
        }

        // Assemble les images d'une couche en deux (couleur et hauteur ; normale, rugosité, métal) : deux lectures par
        // pixel au GPU au lieu de cinq.
        // Une image dont le moteur a déjà la clé (isShared) n'est ni lue ni assemblée : une image vide la remplace, et
        // les réglages qui dépendent des images (relief, normales) se décident sur les chemins.
        void PackLayer(const LayeredMaterialLayer& source, ImageReader& reader, ModelData& data, ModelMaterialLayer& layer,
                       const SharedImageQuery& isShared) {
            std::string colorKey = reader.Key('c', {&source.colorImage, &source.heightImage}, false);
            std::string dataKey =
                reader.Key('d', {&source.normalImage, &source.roughnessImage, &source.metallicImage}, source.normalDirectX);
            const bool colorKnown = !colorKey.empty() && isShared && isShared(colorKey);
            const bool dataKnown = !dataKey.empty() && isShared && isShared(dataKey);
            const auto read = [&](bool known, const std::string& relative) { return known ? nullptr : reader.Read(relative); };
            const ImageData* color = read(colorKnown, source.colorImage);
            const ImageData* height = read(colorKnown, source.heightImage);
            const ImageData* normal = read(dataKnown, source.normalImage);
            const ImageData* roughness = read(dataKnown, source.roughnessImage);
            const ImageData* metallic = read(dataKnown, source.metallicImage);
            if (colorKnown ? source.heightImage.empty() : !height) {
                layer.heightInfluence = 0.0f; // pas de relief connu : le bord ne suit que le masque
            }
            const auto build = [&](bool known, std::string& key, const ImageData* first, const ImageData* second, auto texel) -> int {
                const ImageData* reference = first ? first : second;
                if (!known && !reference) {
                    return -1;
                }
                const auto index = static_cast<int>(data.images.size());
                data.sharedImages.push_back({index, std::move(key)});
                if (known) {
                    data.images.emplace_back();
                    return index;
                }
                ImageData packed;
                packed.size = reference->size;
                packed.rgba.resize(static_cast<std::size_t>(packed.size.x) * static_cast<std::size_t>(packed.size.y) * 4);
                std::size_t i = 0;
                for (int y = 0; y < packed.size.y; ++y) {
                    for (int x = 0; x < packed.size.x; ++x, i += 4) {
                        texel(packed.size, x, y, &packed.rgba[i]);
                    }
                }
                data.images.push_back(std::move(packed));
                return index;
            };
            layer.colorImage = build(colorKnown, colorKey, color, height, [&](Math::Vector2i size, int x, int y, std::uint8_t* out) {
                for (int c = 0; c < 3; ++c) {
                    out[c] = Fetch(color, size, x, y, c, 255);
                }
                out[3] = Fetch(height, size, x, y, 0, 128);
            });
            const ImageData* dataReference = normal ? normal : roughness ? roughness : metallic;
            layer.dataImage = build(dataKnown, dataKey, dataReference, nullptr, [&](Math::Vector2i size, int x, int y, std::uint8_t* out) {
                out[0] = Fetch(normal, size, x, y, 0, 128);
                const std::uint8_t green = Fetch(normal, size, x, y, 1, 128);
                out[1] = source.normalDirectX && normal ? static_cast<std::uint8_t>(255 - green) : green;
                out[2] = Fetch(roughness, size, x, y, 0, 255);
                out[3] = Fetch(metallic, size, x, y, 0, 255);
            });
            if (dataKnown ? source.normalImage.empty() : !normal) {
                layer.normalScale = 0.0f; // image de données sans relief (rugosité ou métal seuls) : normale plate
            }
        }

        // Couches de `material` assemblées et posées sur `target` (un matériau de data), avec leur masque.
        void ApplyLayers(ModelData& data, ModelMaterial& target, const LayeredMaterial& material, ImageReader& reader,
                         std::optional<ImageData> mask, const SharedImageQuery& isShared) {
            std::vector<ModelMaterialLayer> layers;
            for (const LayeredMaterialLayer& source : material.layers) {
                ModelMaterialLayer layer = source.settings;
                PackLayer(source, reader, data, layer, isShared);
                layers.push_back(layer);
            }
            // target peut pointer dans data.materials : rien n'y a été ajouté (PackLayer n'ajoute que des images).
            target.layers = std::move(layers);
            if (material.glass) {
                const MaterialGlass& glass = *material.glass;
                target.transmission = glass.transmission;
                target.baseColor = {glass.color.r, glass.color.g, glass.color.b, target.baseColor.a};
                target.metallic = 0.0f;
                target.roughness = glass.roughness;
                target.ior = glass.ior;
                target.thickness = glass.thickness;
                target.attenuationColor = glass.absorptionColor;
                target.attenuationDistance = glass.absorptionDistance;
                // Transmission nulle : un verre opaque n'a pas à passer par la passe triée.
                target.blend = target.blend || glass.transmission > 0.0f;
                target.alphaCutoff = 0.0f;
            }
            target.layerMaskImage = -1;
            if (mask) {
                data.images.push_back(std::move(*mask));
                target.layerMaskImage = static_cast<int>(data.images.size()) - 1;
            }
        }
    }

    MaterialList ParseObjectMaterials(std::string_view text) {
        MaterialList list;
        while (!text.empty()) {
            const std::size_t end = text.find('\n');
            const std::string_view line = text.substr(0, end);
            text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
            // Le nom du matériau du glTF peut contenir « = » : le chemin commence après le dernier.
            const std::size_t equal = line.rfind('=');
            if (equal != std::string_view::npos && equal > 0 && equal + 1 < line.size()) {
                list.emplace_back(std::string(line.substr(0, equal)), std::string(line.substr(equal + 1)));
            }
        }
        return list;
    }

    std::string SerializeObjectMaterials(const MaterialList& list) {
        std::string text;
        for (const auto& [name, file] : list) {
            if (name.empty() || file.empty()) {
                continue;
            }
            if (!text.empty()) {
                text += '\n';
            }
            text += name + '=' + file;
        }
        return text;
    }

    std::string_view GetSurfaceKindId(SurfaceKind kind) {
        const auto index = static_cast<std::size_t>(kind);
        return index < SurfaceIds.size() ? SurfaceIds[index] : std::string_view{};
    }

    std::optional<SurfaceKind> FindSurfaceKind(std::string_view id) {
        const auto found = std::ranges::find(SurfaceIds, id);
        if (found == SurfaceIds.end()) {
            return std::nullopt;
        }
        return static_cast<SurfaceKind>(found - SurfaceIds.begin());
    }

    std::expected<LayeredMaterial, std::string> ParseLayeredMaterial(std::string_view text) {
        const Json document = Json::parse(text.begin(), text.end(), nullptr, false);
        if (document.is_discarded() || !document.is_object()) {
            return std::unexpected("JSON illisible (attendu : un objet { ... })");
        }
        LayeredMaterial material;
        if (auto read = ReadText(document, "mask", material.maskImage); !read) {
            return std::unexpected(read.error());
        }
        // Surface inconnue (fichier d'une version plus récente) : non précisée, le reste du matériau est gardé.
        std::string surface;
        if (auto read = ReadText(document, "surface", surface); read && !surface.empty()) {
            if (const std::optional<SurfaceKind> kind = FindSurfaceKind(surface)) {
                material.surface = *kind;
            } else {
                Log::Warning("matériau multicouche : surface « {} » inconnue, non précisée", surface);
            }
        }
        if (const auto glass = document.find("glass"); glass != document.end()) {
            MaterialGlass settings;
            if (auto read = ReadGlass(*glass, settings); !read) {
                return std::unexpected(read.error());
            }
            material.glass = settings;
        }
        // Sans couches : un verre seul (ou un matériau qui ne change rien).
        const auto layers = document.find("layers");
        if (layers == document.end()) {
            return material;
        }
        if (!layers->is_array()) {
            return std::unexpected("« layers » doit être une liste de couches [ { ... } ]");
        }
        if (layers->size() > MaxMaterialLayers) {
            return std::unexpected(std::format("{} couches, au plus {}", layers->size(), MaxMaterialLayers));
        }
        for (const Json& object : *layers) {
            LayeredMaterialLayer layer;
            if (auto read = ReadLayer(object, layer); !read) {
                return std::unexpected(read.error());
            }
            material.layers.push_back(std::move(layer));
        }
        return material;
    }

    std::string SerializeLayeredMaterial(const LayeredMaterial& material) {
        Json document{{"format", std::string(MaterialFormat)}, {"version", 1}};
        if (material.surface != SurfaceKind::Unspecified) {
            document["surface"] = std::string(GetSurfaceKindId(material.surface));
        }
        if (!material.maskImage.empty()) {
            document["mask"] = material.maskImage;
        }
        if (material.glass) {
            const MaterialGlass& g = *material.glass;
            Json glass{{"transmission", g.transmission}, {"color", {g.color.r, g.color.g, g.color.b}}, {"roughness", g.roughness},
                       {"ior", g.ior}, {"thickness", g.thickness}};
            if (g.absorptionDistance > 0.0f) {
                glass["absorptionColor"] = {g.absorptionColor.r, g.absorptionColor.g, g.absorptionColor.b};
                glass["absorptionDistance"] = g.absorptionDistance;
            }
            document["glass"] = std::move(glass);
        }
        Json layers = Json::array();
        for (const LayeredMaterialLayer& layer : material.layers) {
            const ModelMaterialLayer& s = layer.settings;
            Json object{{"name", layer.name}};
            for (const auto& [key, text] : {std::pair{"colorImage", &layer.colorImage}, std::pair{"normalImage", &layer.normalImage},
                                            std::pair{"roughnessImage", &layer.roughnessImage},
                                            std::pair{"metallicImage", &layer.metallicImage},
                                            std::pair{"heightImage", &layer.heightImage}}) {
                if (!text->empty()) {
                    object[key] = *text;
                }
            }
            if (layer.normalDirectX) {
                object["normalDirectX"] = true;
            }
            if (s.detail) {
                object["detail"] = true;
            }
            object["mask"] = std::string(s.maskChannel >= 0 && s.maskChannel < 4 ? Channels[static_cast<std::size_t>(s.maskChannel)] : "none");
            object["tint"] = {s.tint.r, s.tint.g, s.tint.b};
            object["metallic"] = s.metallic;
            object["roughness"] = s.roughness;
            object["tiling"] = s.tiling;
            object["normalScale"] = s.normalScale;
            object["opacity"] = s.opacity;
            object["sharpness"] = s.sharpness;
            object["heightInfluence"] = s.heightInfluence;
            if (s.rotation > 0.0f) {
                object["rotation"] = s.rotation;
            }
            layers.push_back(std::move(object));
        }
        document["layers"] = std::move(layers);
        return document.dump(2) + "\n";
    }

    std::filesystem::path GetMaterialListPath(const std::filesystem::path& model) {
        std::filesystem::path path = model;
        path.replace_extension(".materiaux.json");
        return path;
    }

    std::string MaterialPreviewKey(const std::filesystem::path& path) {
        return Platform::ToGenericUtf8(path.lexically_normal());
    }

    std::string SerializeMaterialList(const MaterialList& list) {
        Json materials = Json::object();
        for (const auto& [name, file] : list) {
            materials[name] = file;
        }
        const Json document{{"format", "flux.materials"}, {"version", 1}, {"materials", std::move(materials)}};
        return document.dump(2) + "\n";
    }

    std::expected<MaterialList, std::string> ParseMaterialList(std::string_view text) {
        const Json document = Json::parse(text.begin(), text.end(), nullptr, false);
        if (document.is_discarded() || !document.is_object()) {
            return std::unexpected("JSON illisible (attendu : un objet { ... })");
        }
        const auto materials = document.find("materials");
        if (materials == document.end() || !materials->is_object()) {
            return std::unexpected("« materials » doit être { \"matériau du glTF\": \"Materiaux/fichier.fluxmat\", ... }");
        }
        MaterialList list;
        for (const auto& [name, file] : materials->items()) {
            if (!file.is_string()) {
                return std::unexpected(std::format("matériau « {} » : le fichier doit être un texte", name));
            }
            list.emplace_back(name, file.get<std::string>());
        }
        return list;
    }

    void ApplyLayeredMaterials(ModelData& data, const std::filesystem::path& modelPath, const std::filesystem::path& assetsDirectory,
                               std::vector<std::filesystem::path>& dependencies, const MaterialPreviews* previews,
                               const SharedImageQuery& isShared, const MaterialList& overrides) {
        // Texte de l'aperçu de l'éditeur s'il y en a un, sinon le fichier ; false : ni l'un ni l'autre.
        std::string text;
        const auto read = [&](const std::filesystem::path& path) {
            if (previews) {
                if (const auto found = previews->find(MaterialPreviewKey(path)); found != previews->end()) {
                    text = found->second;
                    return true;
                }
            }
            std::vector<std::uint8_t> bytes;
            std::error_code missing;
            if (!std::filesystem::exists(path, missing) || !Platform::ReadFileBytes(path, bytes)) {
                return false;
            }
            text.assign(bytes.begin(), bytes.end());
            return true;
        };
        const std::filesystem::path listPath = GetMaterialListPath(modelPath);
        dependencies.push_back(listPath); // suivie même absente : le moteur voit apparaître le fichier
        // Sans dossier des assets (pas de projet), les chemins de la liste ne mènent nulle part.
        if (assetsDirectory.empty()) {
            return;
        }
        const std::string listName = Platform::ToGenericUtf8(listPath.filename());
        MaterialList list;
        if (read(listPath)) {
            if (auto parsed = ParseMaterialList(text)) {
                list = std::move(*parsed);
            } else {
                Log::Warning("{} : {}", listName, parsed.error());
            }
        }
        // Matériaux de l'objet : par-dessus ceux du modèle, partie par partie.
        for (const auto& [name, file] : overrides) {
            const auto entry = std::ranges::find(list, name, &std::pair<std::string, std::string>::first);
            if (entry != list.end()) {
                entry->second = file;
            } else {
                list.emplace_back(name, file);
            }
        }
        ImageReader reader(assetsDirectory, dependencies);
        for (const auto& [name, file] : list) {
            const auto target = std::ranges::find(data.materials, name, &ModelMaterial::name);
            if (target == data.materials.end()) {
                Log::Warning("{} : le modèle n'a pas de matériau « {} »", listName, name);
                continue;
            }
            const std::filesystem::path path = assetsDirectory / Platform::PathFromUtf8(file);
            dependencies.push_back(path);
            if (!read(path)) {
                Log::Warning("{} : matériau « {} » : fichier {} illisible", listName, name, file);
                continue;
            }
            auto material = ParseLayeredMaterial(text);
            if (!material) {
                Log::Warning("{} : {}", file, material.error());
                continue;
            }
            const ImageData* mask = reader.Read(material->maskImage);
            ApplyLayers(data, *target, *material, reader, mask ? std::optional<ImageData>(*mask) : std::nullopt, isShared);
            if (!mask && std::ranges::any_of(target->layers, [](const ModelMaterialLayer& l) { return l.maskChannel >= 0; })) {
                Log::Warning("{} : couches masquées sans masque lisible : posées partout", file);
            }
        }
    }

    void ApplyLayeredMaterial(ModelData& data, std::size_t materialIndex, const LayeredMaterial& material,
                              const std::filesystem::path& assetsDirectory, std::optional<ImageData> mask) {
        std::vector<std::filesystem::path> dependencies;
        ImageReader reader(assetsDirectory, dependencies);
        ApplyLayers(data, data.materials[materialIndex], material, reader, std::move(mask), {});
    }
}
