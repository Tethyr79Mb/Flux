#include "Flux/Assets/Model.hpp"

#include "Flux/Animation/Animation.hpp"
#include "Flux/Platform/Filesystem.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>

// Implémentation de cgltf compilée ici seulement. Code C tiers : ses avertissements MSVC (fopen, strncpy...) ne
// nous concernent pas.
#define CGLTF_IMPLEMENTATION
#if defined(_MSC_VER)
#pragma warning(push, 0)
#pragma warning(disable : 4996)
#endif
#include <cgltf.h>
#include <meshoptimizer.h>
#include <nlohmann/json.hpp>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace Flux {
    namespace {
        using Math::Vector3f;

        // Matrice 4x4 de cgltf : 16 floats par colonnes.
        using Matrix = std::array<float, 16>;

        constexpr Matrix IdentityMatrix{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

        // Os d'un modèle au plus : indices de sommet sur 16 bits.
        constexpr std::size_t MaxJoints = 65535;

        Vector3f TransformPoint(const Matrix& m, const Vector3f& p) {
            return {m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12],
                    m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
                    m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14]};
        }

        // Matrice des normales : la transposée de l'inverse de la partie 3x3, c'est-à-dire la comatrice divisée par
        // le déterminant. La normale est renormalisée ensuite : seul le signe du déterminant compte (symétrie).
        // Rangée par lignes.
        std::array<float, 9> NormalMatrix(const Matrix& m) {
            const float a = m[0], b = m[4], c = m[8];
            const float d = m[1], e = m[5], f = m[9];
            const float g = m[2], h = m[6], i = m[10];
            std::array<float, 9> cofactors{
                e * i - f * h, f * g - d * i, d * h - e * g,
                c * h - b * i, a * i - c * g, b * g - a * h,
                b * f - c * e, c * d - a * f, a * e - b * d,
            };
            const float determinant = a * cofactors[0] + b * cofactors[1] + c * cofactors[2];
            if (determinant < 0.0f) {
                for (float& value : cofactors) {
                    value = -value;
                }
            }
            return cofactors;
        }

        Vector3f TransformNormal(const std::array<float, 9>& n, const Vector3f& v) {
            const Vector3f result{n[0] * v.x + n[1] * v.y + n[2] * v.z,
                                  n[3] * v.x + n[4] * v.y + n[5] * v.z,
                                  n[6] * v.x + n[7] * v.y + n[8] * v.z};
            const float length = std::sqrt(Math::Dot(result, result));
            return length > 0.0f ? result / length : Vector3f{0.0f, 1.0f, 0.0f};
        }

        Math::Matrix4f ToMatrix4(const Matrix& m) {
            Math::Matrix4f result;
            for (int c = 0; c < 4; ++c) {
                for (int r = 0; r < 4; ++r) {
                    result.columns[c][r] = m[c * 4 + r];
                }
            }
            return result;
        }

        float Determinant3(const Matrix& m) {
            return m[0] * (m[5] * m[10] - m[9] * m[6]) - m[4] * (m[1] * m[10] - m[9] * m[2])
                 + m[8] * (m[1] * m[6] - m[5] * m[2]);
        }

        // Pose de repos d'un nœud : ses translation, rotation et échelle, ou sa matrice décomposée (sans
        // cisaillement, que glTF interdit de toute façon pour un nœud animé).
        SkeletonNode RestPose(const cgltf_node& node) {
            SkeletonNode rest;
            if (node.has_matrix) {
                const float* m = node.matrix;
                Vector3f x{m[0], m[1], m[2]};
                Vector3f y{m[4], m[5], m[6]};
                Vector3f z{m[8], m[9], m[10]};
                rest.translation = {m[12], m[13], m[14]};
                rest.scale = {std::sqrt(Math::Dot(x, x)), std::sqrt(Math::Dot(y, y)), std::sqrt(Math::Dot(z, z))};
                Matrix full;
                std::copy_n(m, 16, full.begin());
                if (Determinant3(full) < 0.0f) {
                    rest.scale.x = -rest.scale.x; // symétrie : portée par l'échelle, la rotation reste propre
                }
                if (rest.scale.x != 0.0f && rest.scale.y != 0.0f && rest.scale.z != 0.0f) {
                    rest.rotation = Math::RotationFromAxes(x / rest.scale.x, y / rest.scale.y, z / rest.scale.z);
                }
                return rest;
            }
            if (node.has_translation) {
                rest.translation = {node.translation[0], node.translation[1], node.translation[2]};
            }
            if (node.has_rotation) {
                rest.rotation = Math::Normalize(Math::Quaternionf{node.rotation[0], node.rotation[1], node.rotation[2],
                                                                  node.rotation[3]});
            }
            if (node.has_scale) {
                rest.scale = {node.scale[0], node.scale[1], node.scale[2]};
            }
            return rest;
        }

        // Fichiers annexes (.bin) lus par nous plutôt que par fopen : chemins Unicode sous Windows.
        cgltf_result ReadFile(const cgltf_memory_options*, const cgltf_file_options*, const char* path,
                              cgltf_size* size, void** data) {
            std::ifstream file(Platform::PathFromUtf8(path), std::ios::binary | std::ios::ate);
            if (!file) {
                return cgltf_result_file_not_found;
            }
            const std::streamoff length = file.tellg();
            if (length < 0) {
                return cgltf_result_io_error;
            }
            file.seekg(0);
            void* bytes = std::malloc(length > 0 ? static_cast<std::size_t>(length) : 1);
            if (!bytes) {
                return cgltf_result_out_of_memory;
            }
            if (!file.read(static_cast<char*>(bytes), length)) {
                std::free(bytes);
                return cgltf_result_io_error;
            }
            *size = static_cast<cgltf_size>(length);
            *data = bytes;
            return cgltf_result_success;
        }

        void ReleaseFile(const cgltf_memory_options*, const cgltf_file_options*, void* data) {
            std::free(data);
        }

        const char* Describe(cgltf_result result) {
            switch (result) {
                case cgltf_result_success: return "succès";
                case cgltf_result_data_too_short: return "fichier tronqué";
                case cgltf_result_unknown_format: return "format inconnu (ni glTF ni GLB)";
                case cgltf_result_invalid_json: return "JSON invalide";
                case cgltf_result_invalid_gltf: return "glTF invalide";
                case cgltf_result_invalid_options: return "options invalides";
                case cgltf_result_file_not_found: return "fichier annexe introuvable (.bin)";
                case cgltf_result_io_error: return "erreur de lecture";
                case cgltf_result_out_of_memory: return "mémoire insuffisante";
                case cgltf_result_legacy_gltf: return "glTF 1.0, non géré (glTF 2.0 seulement)";
                default: return "erreur inconnue";
            }
        }

        std::string Name(const char* name, std::string_view fallback, std::size_t index) {
            if (name && *name) {
                return name;
            }
            return std::string(fallback) + " " + std::to_string(index);
        }

        // Chemin d'un fichier annexe, relatif au modèle ; nullopt pour les données intégrées (data:, .glb).
        std::optional<std::string> ExternalUri(const char* uri) {
            if (!uri || std::string_view(uri).starts_with("data:")) {
                return std::nullopt;
            }
            std::string relative(uri);
            relative.resize(cgltf_decode_uri(relative.data())); // « %20 » -> espace
            return relative;
        }

        struct Loader {
            const cgltf_data& gltf;
            std::filesystem::path directory; // pour les images à côté du fichier
            bool images = true;              // false : images ignorées (triangles seulement)
            ModelData model{};
            // Image du fichier -> indice dans model.images (-1 : pas encore lue, -2 : illisible).
            std::vector<int> imageSlots{};
            // Modèle animé (squelette ou animation dans le fichier) : sommets laissés dans le repère de leur maillage.
            bool animated = false;
            std::vector<int> nodeSlots{};             // nœud du fichier -> indice dans model.skeleton.nodes
            std::vector<std::int64_t> skinBases{};    // peau du fichier -> son premier os ; -1 : trop d'os, ignorée
            std::vector<int> rigidSlots{};            // nœud du fichier -> son os de pièce rigide (-1 : pas encore créé)
            // Écarts des formes lus maillage par maillage, rangés par sommet à la fin (FinishMorphs).
            struct MorphEntry
            {
                std::uint32_t vertex = 0;
                ModelMorphDelta delta;
            };
            std::vector<MorphEntry> morphEntries{};
            bool ignoredMorphs = false; // formes d'un modèle statique : pas gérées

            int LoadImage(const cgltf_image* image) {
                const std::size_t index = static_cast<std::size_t>(image - gltf.images);
                if (imageSlots[index] != -1) {
                    return imageSlots[index] < 0 ? -1 : imageSlots[index];
                }
                const std::string name = Name(image->name ? image->name : image->uri, "image", index);
                std::expected<ImageData, std::string> pixels = std::unexpected("image sans données");
                if (image->buffer_view) {
                    const std::uint8_t* bytes = cgltf_buffer_view_data(image->buffer_view);
                    if (bytes) {
                        pixels = LoadImageMemory({bytes, image->buffer_view->size});
                    }
                } else if (image->uri) {
                    const std::string_view uri = image->uri;
                    if (uri.starts_with("data:")) {
                        const std::size_t comma = uri.find(";base64,");
                        if (comma == std::string_view::npos) {
                            pixels = std::unexpected("URI data: sans base64");
                        } else {
                            const std::string_view base64 = uri.substr(comma + 8);
                            std::size_t padding = 0;
                            while (padding < 2 && padding < base64.size() && base64[base64.size() - 1 - padding] == '=') {
                                ++padding;
                            }
                            const std::size_t size = base64.size() / 4 * 3 - padding;
                            cgltf_options options{};
                            void* decoded = nullptr;
                            if (cgltf_load_buffer_base64(&options, size, base64.data(), &decoded) == cgltf_result_success) {
                                const std::unique_ptr<void, decltype(&std::free)> owner(decoded, &std::free);
                                pixels = LoadImageMemory({static_cast<const std::uint8_t*>(decoded), size});
                            } else {
                                pixels = std::unexpected("base64 invalide");
                            }
                        }
                    } else {
                        pixels = LoadImageFile(directory / Platform::PathFromUtf8(*ExternalUri(image->uri)));
                    }
                }
                if (!pixels) {
                    model.warnings.push_back("image « " + name + " » ignorée : " + pixels.error());
                    imageSlots[index] = -2;
                    return -1;
                }
                imageSlots[index] = static_cast<int>(model.images.size());
                model.images.push_back(std::move(*pixels));
                return imageSlots[index];
            }

            // Profondeur du relief creusé (ModelMaterial::parallaxDepth) : « parallaxDepth » des extras, bornée ; 0 sans.
            static float ParallaxDepth(const cgltf_extras& extras) {
                if (extras.data == nullptr) {
                    return 0.0f;
                }
                const nlohmann::json json = nlohmann::json::parse(extras.data, nullptr, false);
                const auto found = json.is_object() ? json.find("parallaxDepth") : json.end();
                if (found == json.end() || !found->is_number()) {
                    return 0.0f;
                }
                return std::clamp(found->get<float>(), 0.0f, 0.25f);
            }

            // Zones cachées par un vêtement (ModelData::covers) : « fluxCovers » des extras du premier nœud qui en a.
            void LoadCovers() {
                for (std::size_t n = 0; n < gltf.nodes_count; ++n) {
                    if (gltf.nodes[n].extras.data == nullptr) {
                        continue;
                    }
                    const nlohmann::json json = nlohmann::json::parse(gltf.nodes[n].extras.data, nullptr, false);
                    const auto found = json.is_object() ? json.find("fluxCovers") : json.end();
                    if (found != json.end() && found->is_string()) {
                        model.covers = found->get<std::string>();
                        return;
                    }
                }
            }

            void LoadMaterials() {
                for (std::size_t i = 0; i < gltf.materials_count; ++i) {
                    const cgltf_material& source = gltf.materials[i];
                    ModelMaterial material;
                    material.name = Name(source.name, "matériau", i);
                    const cgltf_texture* texture = nullptr;
                    if (source.has_pbr_metallic_roughness) {
                        const float* factor = source.pbr_metallic_roughness.base_color_factor;
                        material.baseColor = {factor[0], factor[1], factor[2], factor[3]};
                        texture = source.pbr_metallic_roughness.base_color_texture.texture;
                        material.metallic = std::clamp(source.pbr_metallic_roughness.metallic_factor, 0.0f, 1.0f);
                        material.roughness = std::clamp(source.pbr_metallic_roughness.roughness_factor, 0.0f, 1.0f);
                    } else if (source.has_pbr_specular_glossiness) {
                        // Ancienne extension (exports de 2018-2020) : la couleur diffuse tient lieu de couleur de base,
                        // la brillance donne la rugosité (son image n'est pas lue).
                        const float* factor = source.pbr_specular_glossiness.diffuse_factor;
                        material.baseColor = {factor[0], factor[1], factor[2], factor[3]};
                        texture = source.pbr_specular_glossiness.diffuse_texture.texture;
                        material.metallic = 0.0f;
                        material.roughness = std::clamp(1.0f - source.pbr_specular_glossiness.glossiness_factor, 0.0f, 1.0f);
                    }
                    if (!images) {
                        // Triangles seulement : ni image, ni avertissement.
                    } else if (texture && texture->image) {
                        material.baseColorImage = LoadImage(texture->image);
                    } else if (texture) {
                        model.warnings.push_back("matériau « " + material.name + " » : image dans un format non géré (KTX2, WebP)");
                    }
                    const float strength = source.has_emissive_strength ? source.emissive_strength.emissive_strength : 1.0f;
                    material.emissive = {source.emissive_factor[0] * strength, source.emissive_factor[1] * strength,
                                         source.emissive_factor[2] * strength, 1.0f};
                    const cgltf_texture* emissive = source.emissive_texture.texture;
                    if (images && emissive && emissive->image) {
                        material.emissiveImage = LoadImage(emissive->image);
                    }
                    if (images) {
                        // Images de données (pas des couleurs) : lues telles quelles, sans conversion sRGB.
                        const auto load = [&](const cgltf_texture* data) {
                            return data && data->image ? LoadImage(data->image) : -1;
                        };
                        if (source.has_pbr_metallic_roughness) {
                            material.metallicRoughnessImage = load(source.pbr_metallic_roughness.metallic_roughness_texture.texture);
                        }
                        material.normalImage = load(source.normal_texture.texture);
                        material.normalScale = source.normal_texture.scale;
                        if (material.normalImage >= 0) {
                            material.parallaxDepth = ParallaxDepth(source.extras);
                        }
                        material.occlusionImage = load(source.occlusion_texture.texture);
                        material.occlusionStrength = std::clamp(source.occlusion_texture.scale, 0.0f, 1.0f);
                    }
                    if (source.alpha_mode == cgltf_alpha_mode_mask) {
                        material.alphaCutoff = std::max(source.alpha_cutoff, 1.0e-4f);
                    } else if (source.alpha_mode == cgltf_alpha_mode_blend) {
                        material.blend = true;
                    }
                    // Verre : Transmission du Principled BSDF de Blender (son image n'est pas lue : le facteur seul).
                    if (source.has_transmission && source.transmission.transmission_factor > 0.0f) {
                        material.transmission = std::clamp(source.transmission.transmission_factor, 0.0f, 1.0f);
                        material.blend = true;
                        material.alphaCutoff = 0.0f;
                        if (source.has_ior) {
                            material.ior = std::clamp(source.ior.ior, 1.0f, 3.0f);
                        }
                        if (source.has_volume) {
                            const cgltf_volume& volume = source.volume;
                            material.thickness = std::max(volume.thickness_factor, 0.0f);
                            // Distance infinie (valeur par défaut de cgltf) : pas d'absorption.
                            if (volume.attenuation_distance > 0.0f && volume.attenuation_distance < 1.0e30f) {
                                material.attenuationDistance = volume.attenuation_distance;
                                material.attenuationColor = {volume.attenuation_color[0], volume.attenuation_color[1],
                                                             volume.attenuation_color[2], 1.0f};
                            }
                        }
                    }
                    material.doubleSided = source.double_sided;
                    model.materials.push_back(std::move(material));
                }
            }

            // Matériau des primitives qui n'en ont pas : blanc, créé au premier besoin.
            std::uint32_t DefaultMaterial() {
                if (defaultMaterial < 0) {
                    defaultMaterial = static_cast<int>(model.materials.size());
                    ModelMaterial material;
                    material.name = "défaut";
                    model.materials.push_back(std::move(material));
                }
                return static_cast<std::uint32_t>(defaultMaterial);
            }
            int defaultMaterial = -1;

            // Modèle statique : sommets placés dans le repère du modèle par la transformation de leur nœud.
            void AddStaticVertices(const Matrix& world, const cgltf_accessor* positions, const cgltf_accessor* normals,
                                   const cgltf_accessor* uvs) {
                const std::array<float, 9> normalMatrix = NormalMatrix(world);
                for (std::size_t v = 0; v < positions->count; ++v) {
                    ModelVertex vertex{};
                    float p[3] = {};
                    cgltf_accessor_read_float(positions, v, p, 3);
                    float n[3] = {0.0f, 0.0f, 0.0f};
                    if (normals) {
                        cgltf_accessor_read_float(normals, v, n, 3);
                    }
                    float t[2] = {};
                    if (uvs) {
                        cgltf_accessor_read_float(uvs, v, t, 2);
                    }
                    vertex.position = TransformPoint(world, {p[0], p[1], p[2]});
                    vertex.normal = TransformNormal(normalMatrix, {n[0], n[1], n[2]});
                    vertex.uv = {t[0], t[1]};
                    model.vertices.push_back(vertex);
                }
            }

            // Modèle animé : sommets dans le repère de leur maillage, et les os qui les déplacent. Comme le veut glTF,
            // la transformation du nœud d'un maillage à squelette est ignorée : ses os le placent.
            void AddAnimatedVertices(const cgltf_node& node, const cgltf_accessor* positions, const cgltf_accessor* normals,
                                     const cgltf_accessor* uvs, const cgltf_accessor* joints, const cgltf_accessor* weights) {
                const cgltf_skin* skin = node.skin;
                const std::int64_t skinBase = skin && joints && weights ? skinBases[static_cast<std::size_t>(skin - gltf.skins)] : -1;
                const std::uint16_t rigid = skinBase < 0 ? RigidSlot(node) : 0;
                for (std::size_t v = 0; v < positions->count; ++v) {
                    ModelVertex vertex{};
                    float p[3] = {};
                    cgltf_accessor_read_float(positions, v, p, 3);
                    float n[3] = {0.0f, 0.0f, 0.0f};
                    if (normals) {
                        cgltf_accessor_read_float(normals, v, n, 3);
                    }
                    float t[2] = {};
                    if (uvs) {
                        cgltf_accessor_read_float(uvs, v, t, 2);
                    }
                    vertex.position = {p[0], p[1], p[2]};
                    const Vector3f normal{n[0], n[1], n[2]};
                    const float length = std::sqrt(Math::Dot(normal, normal));
                    vertex.normal = length > 0.0f ? normal / length : Vector3f{0.0f, 1.0f, 0.0f};
                    vertex.uv = {t[0], t[1]};
                    model.vertices.push_back(vertex);

                    ModelSkinVertex bones{{rigid, 0, 0, 0}, {1.0f, 0.0f, 0.0f, 0.0f}};
                    if (skinBase >= 0) {
                        float jointIndices[4] = {};
                        float jointWeights[4] = {};
                        cgltf_accessor_read_float(joints, v, jointIndices, 4);
                        cgltf_accessor_read_float(weights, v, jointWeights, 4);
                        float total = 0.0f;
                        for (int k = 0; k < 4; ++k) {
                            const auto joint = static_cast<std::size_t>(jointIndices[k]);
                            if (jointWeights[k] > 0.0f && joint < skin->joints_count) {
                                bones.joints[k] = static_cast<std::uint16_t>(skinBase + static_cast<std::int64_t>(joint));
                                bones.weights[k] = jointWeights[k];
                                total += jointWeights[k];
                            } else {
                                bones.joints[k] = 0;
                                bones.weights[k] = 0.0f;
                            }
                        }
                        if (total > 0.0f) {
                            for (float& weight : bones.weights) {
                                weight /= total;
                            }
                        } else {
                            bones = {{RigidSlot(node), 0, 0, 0}, {1.0f, 0.0f, 0.0f, 0.0f}}; // sommet sans os
                        }
                    }
                    model.skinVertices.push_back(bones);
                }
            }

            // Os de poids 1 d'une pièce rigide : elle suit son nœud, animé ou non.
            std::uint16_t RigidSlot(const cgltf_node& node) {
                const std::size_t index = static_cast<std::size_t>(&node - gltf.nodes);
                if (rigidSlots[index] < 0) {
                    rigidSlots[index] = static_cast<int>(model.skeleton.joints.size());
                    model.skeleton.joints.push_back({static_cast<std::uint32_t>(nodeSlots[index]), Math::Matrix4f::Identity()});
                }
                return static_cast<std::uint16_t>(rigidSlots[index]);
            }

            void AddPrimitive(const cgltf_primitive& primitive, const cgltf_node& node, const Matrix& world,
                              const std::string& meshName) {
                if (primitive.type != cgltf_primitive_type_triangles && primitive.type != cgltf_primitive_type_triangle_strip
                    && primitive.type != cgltf_primitive_type_triangle_fan) {
                    model.warnings.push_back("maillage « " + meshName + " » : primitive en points ou en lignes ignorée");
                    return;
                }
                const cgltf_accessor* positions = nullptr;
                const cgltf_accessor* normals = nullptr;
                const cgltf_accessor* uvs = nullptr;
                const cgltf_accessor* joints = nullptr;
                const cgltf_accessor* weights = nullptr;
                for (std::size_t a = 0; a < primitive.attributes_count; ++a) {
                    const cgltf_attribute& attribute = primitive.attributes[a];
                    switch (attribute.type) {
                        case cgltf_attribute_type_position: positions = attribute.data; break;
                        case cgltf_attribute_type_normal: normals = attribute.data; break;
                        case cgltf_attribute_type_texcoord:
                            if (attribute.index == 0) {
                                uvs = attribute.data;
                            }
                            break;
                        case cgltf_attribute_type_joints:
                            if (attribute.index == 0) {
                                joints = attribute.data;
                            }
                            break;
                        case cgltf_attribute_type_weights:
                            if (attribute.index == 0) {
                                weights = attribute.data;
                            }
                            break;
                        default: break;
                    }
                }
                if (!positions || positions->count == 0) {
                    return;
                }
                const std::size_t count = positions->count;
                if (model.vertices.size() + count > std::numeric_limits<std::uint32_t>::max()) {
                    model.warnings.push_back("maillage « " + meshName + " » : trop de sommets, ignoré");
                    return;
                }
                if (animated && model.skeleton.joints.size() >= MaxJoints) {
                    model.warnings.push_back("maillage « " + meshName + " » : trop d'os dans le modèle, ignoré");
                    return;
                }
                const auto base = static_cast<std::uint32_t>(model.vertices.size());
                const auto undo = [&] {
                    model.vertices.resize(base);
                    if (animated) {
                        model.skinVertices.resize(base);
                    }
                };
                if (animated) {
                    AddAnimatedVertices(node, positions, normals, uvs, joints, weights);
                } else {
                    AddStaticVertices(world, positions, normals, uvs);
                }

                // Indices : ceux du fichier, ou 0, 1, 2... sans eux ; bandes et éventails remis en triangles.
                std::vector<std::uint32_t> local;
                const std::size_t indexCount = primitive.indices ? primitive.indices->count : count;
                local.reserve(indexCount);
                for (std::size_t i = 0; i < indexCount; ++i) {
                    const std::size_t index = primitive.indices ? cgltf_accessor_read_index(primitive.indices, i) : i;
                    if (index >= count) {
                        model.warnings.push_back("maillage « " + meshName + " » : indice hors limites, primitive ignorée");
                        undo();
                        return;
                    }
                    local.push_back(static_cast<std::uint32_t>(index));
                }
                std::vector<std::uint32_t> triangles;
                if (primitive.type == cgltf_primitive_type_triangles) {
                    triangles = std::move(local);
                    triangles.resize(triangles.size() / 3 * 3);
                } else {
                    for (std::size_t i = 2; i < local.size(); ++i) {
                        if (primitive.type == cgltf_primitive_type_triangle_fan) {
                            triangles.insert(triangles.end(), {local[0], local[i - 1], local[i]});
                        } else if (i % 2 == 0) {
                            triangles.insert(triangles.end(), {local[i - 2], local[i - 1], local[i]});
                        } else {
                            triangles.insert(triangles.end(), {local[i - 1], local[i - 2], local[i]}); // sens gardé
                        }
                    }
                }
                if (triangles.empty()) {
                    undo();
                    return;
                }

                // Symétrie (échelle négative) : les triangles changent de sens, on les retourne pour le culling.
                // Maillage à squelette : ses os le placent, rien à retourner ici.
                const bool flip = !(animated && node.skin && joints && weights) && Determinant3(world) < 0.0f;
                for (std::size_t i = 0; i + 2 < triangles.size(); i += 3) {
                    if (flip) {
                        std::swap(triangles[i + 1], triangles[i + 2]);
                    }
                }

                // Sans normales dans le fichier : normales de face (aspect facetté), sommets dupliqués au besoin.
                if (!normals) {
                    std::vector<ModelVertex> flat;
                    std::vector<ModelSkinVertex> flatSkin;
                    flat.reserve(triangles.size());
                    for (std::size_t i = 0; i + 2 < triangles.size(); i += 3) {
                        if (animated) {
                            for (std::size_t k = 0; k < 3; ++k) {
                                flatSkin.push_back(model.skinVertices[base + triangles[i + k]]);
                            }
                        }
                        ModelVertex a = model.vertices[base + triangles[i]];
                        ModelVertex b = model.vertices[base + triangles[i + 1]];
                        ModelVertex c = model.vertices[base + triangles[i + 2]];
                        Vector3f normal = Math::Cross(b.position - a.position, c.position - a.position);
                        const float length = std::sqrt(Math::Dot(normal, normal));
                        normal = length > 0.0f ? normal / length : Vector3f{0.0f, 1.0f, 0.0f};
                        a.normal = b.normal = c.normal = normal;
                        flat.insert(flat.end(), {a, b, c});
                    }
                    undo();
                    model.vertices.insert(model.vertices.end(), flat.begin(), flat.end());
                    model.skinVertices.insert(model.skinVertices.end(), flatSkin.begin(), flatSkin.end());
                    for (std::size_t i = 0; i < triangles.size(); ++i) {
                        triangles[i] = static_cast<std::uint32_t>(i);
                    }
                }

                if (primitive.targets_count > 0) {
                    if (!animated) {
                        ignoredMorphs = true;
                    } else if (!normals) {
                        model.warnings.push_back("maillage « " + meshName + " » : formes ignorées (pas de normales)");
                    } else {
                        AddMorphs(primitive, *node.mesh, base, count, meshName);
                    }
                }

                ModelPrimitive result;
                result.firstIndex = static_cast<std::uint32_t>(model.indices.size());
                result.indexCount = static_cast<std::uint32_t>(triangles.size());
                result.material = primitive.material ? static_cast<std::uint32_t>(primitive.material - gltf.materials)
                                                     : DefaultMaterial();
                for (const std::uint32_t index : triangles) {
                    model.indices.push_back(base + index);
                }
                model.primitives.push_back(result);
            }

            // Forme de ce nom (une seule par nom dans le modèle), créée au besoin.
            std::uint32_t MorphSlot(const std::string& name, float defaultWeight) {
                ModelMorphs& morphs = model.morphs;
                const auto found = std::ranges::find(morphs.names, name);
                if (found != morphs.names.end()) {
                    return static_cast<std::uint32_t>(found - morphs.names.begin());
                }
                morphs.names.push_back(name);
                morphs.defaults.push_back(defaultWeight);
                return static_cast<std::uint32_t>(morphs.names.size() - 1);
            }

            // Écarts non nuls des formes d'une primitive, dont les sommets commencent à `base` dans le modèle.
            void AddMorphs(const cgltf_primitive& primitive, const cgltf_mesh& mesh, std::uint32_t base, std::size_t count,
                           const std::string& meshName) {
                for (std::size_t t = 0; t < primitive.targets_count; ++t) {
                    const cgltf_morph_target& target = primitive.targets[t];
                    const cgltf_accessor* positions = nullptr;
                    const cgltf_accessor* normals = nullptr;
                    for (std::size_t a = 0; a < target.attributes_count; ++a) {
                        const cgltf_attribute& attribute = target.attributes[a];
                        if (attribute.type == cgltf_attribute_type_position) {
                            positions = attribute.data;
                        } else if (attribute.type == cgltf_attribute_type_normal) {
                            normals = attribute.data;
                        }
                    }
                    if ((positions && positions->count != count) || (normals && normals->count != count)) {
                        model.warnings.push_back("maillage « " + meshName + " » : forme de taille fausse ignorée");
                        continue;
                    }
                    if (!positions && !normals) {
                        continue;
                    }
                    const std::string name = t < mesh.target_names_count && mesh.target_names[t] && *mesh.target_names[t]
                                                 ? std::string(mesh.target_names[t])
                                                 : "forme " + std::to_string(t);
                    const float defaultWeight = t < mesh.weights_count ? mesh.weights[t] : 0.0f;
                    const std::uint32_t slot = MorphSlot(name, defaultWeight);
                    for (std::size_t v = 0; v < count; ++v) {
                        float p[3] = {};
                        float n[3] = {};
                        if (positions) {
                            cgltf_accessor_read_float(positions, v, p, 3);
                        }
                        if (normals) {
                            cgltf_accessor_read_float(normals, v, n, 3);
                        }
                        // Sous le centième de millimètre : bruit d'export, pas une déformation (un sommet de moins à lire).
                        constexpr float Negligible = 1.0e-5f;
                        const bool moves = std::abs(p[0]) > Negligible || std::abs(p[1]) > Negligible || std::abs(p[2]) > Negligible;
                        const bool turns = std::abs(n[0]) > Negligible || std::abs(n[1]) > Negligible || std::abs(n[2]) > Negligible;
                        if (moves || turns) {
                            morphEntries.push_back({base + static_cast<std::uint32_t>(v),
                                                    {{p[0], p[1], p[2]}, slot, {n[0], n[1], n[2]}, 0.0f}});
                        }
                    }
                }
            }

            // Écarts rangés par sommet (ModelMorphs::offsets).
            void FinishMorphs() {
                if (ignoredMorphs) {
                    model.warnings.push_back("formes (morph targets) ignorées : modèle sans squelette");
                }
                ModelMorphs& morphs = model.morphs;
                if (morphs.names.empty() || !model.IsAnimated()) {
                    morphs = {};
                    return;
                }
                std::ranges::stable_sort(morphEntries, {}, &MorphEntry::vertex);
                morphs.offsets.assign(model.vertices.size() + 1, 0);
                morphs.deltas.reserve(morphEntries.size());
                for (const MorphEntry& entry : morphEntries) {
                    ++morphs.offsets[entry.vertex + 1];
                    morphs.deltas.push_back(entry.delta);
                }
                for (std::size_t v = 1; v < morphs.offsets.size(); ++v) {
                    morphs.offsets[v] += morphs.offsets[v - 1];
                }
                morphEntries = {};
            }

            void AddNode(const cgltf_node& node, int depth) {
                if (depth > 256) {
                    return; // hiérarchie cyclique (fichier corrompu) : cgltf_validate l'a normalement refusée
                }
                if (node.mesh) {
                    Matrix world;
                    cgltf_node_transform_world(&node, world.data());
                    const std::string meshName = Name(node.mesh->name, "maillage", static_cast<std::size_t>(node.mesh - gltf.meshes));
                    for (std::size_t p = 0; p < node.mesh->primitives_count; ++p) {
                        AddPrimitive(node.mesh->primitives[p], node, world, meshName);
                    }
                }
                for (std::size_t c = 0; c < node.children_count; ++c) {
                    AddNode(*node.children[c], depth + 1);
                }
            }

            // Tous les nœuds du fichier, parents avant enfants : ceux de la scène d'abord, puis les autres racines
            // (un os peut, en théorie, vivre hors de la scène affichée).
            void AddSkeletonNode(const cgltf_node& node, int parent, int depth) {
                const std::size_t index = static_cast<std::size_t>(&node - gltf.nodes);
                if (nodeSlots[index] >= 0 || depth > 256) {
                    return;
                }
                const int slot = static_cast<int>(model.skeleton.nodes.size());
                nodeSlots[index] = slot;
                SkeletonNode skeletonNode = RestPose(node);
                skeletonNode.name = Name(node.name, "nœud", index);
                skeletonNode.parent = parent;
                model.skeleton.nodes.push_back(std::move(skeletonNode));
                for (std::size_t c = 0; c < node.children_count; ++c) {
                    AddSkeletonNode(*node.children[c], slot, depth + 1);
                }
            }

            void LoadSkeleton(const cgltf_scene* scene) {
                nodeSlots.assign(gltf.nodes_count, -1);
                rigidSlots.assign(gltf.nodes_count, -1);
                if (scene) {
                    for (std::size_t n = 0; n < scene->nodes_count; ++n) {
                        AddSkeletonNode(*scene->nodes[n], -1, 0);
                    }
                }
                for (std::size_t n = 0; n < gltf.nodes_count; ++n) {
                    if (!gltf.nodes[n].parent) {
                        AddSkeletonNode(gltf.nodes[n], -1, 0);
                    }
                }
                skinBases.assign(gltf.skins_count, -1);
                for (std::size_t s = 0; s < gltf.skins_count; ++s) {
                    const cgltf_skin& skin = gltf.skins[s];
                    if (model.skeleton.joints.size() + skin.joints_count > MaxJoints) {
                        model.warnings.push_back("squelette « " + Name(skin.name, "peau", s) + " » : trop d'os, ignoré");
                        continue;
                    }
                    skinBases[s] = static_cast<std::int64_t>(model.skeleton.joints.size());
                    for (std::size_t j = 0; j < skin.joints_count; ++j) {
                        Matrix inverseBind = IdentityMatrix;
                        if (skin.inverse_bind_matrices) {
                            cgltf_accessor_read_float(skin.inverse_bind_matrices, j, inverseBind.data(), 16);
                        }
                        const int node = nodeSlots[static_cast<std::size_t>(skin.joints[j] - gltf.nodes)];
                        model.skeleton.joints.push_back({static_cast<std::uint32_t>(std::max(node, 0)), ToMatrix4(inverseBind)});
                    }
                }
            }

            void LoadAnimations() {
                for (std::size_t a = 0; a < gltf.animations_count; ++a) {
                    const cgltf_animation& source = gltf.animations[a];
                    ModelAnimation animation;
                    animation.name = Name(source.name, "animation", a);
                    for (std::size_t c = 0; c < source.channels_count; ++c) {
                        const cgltf_animation_channel& from = source.channels[c];
                        if (!from.target_node || !from.sampler || !from.sampler->input || !from.sampler->output) {
                            continue;
                        }
                        AnimationChannel channel;
                        int components = 3;
                        switch (from.target_path) {
                            case cgltf_animation_path_type_translation: channel.path = AnimationPath::Translation; break;
                            case cgltf_animation_path_type_rotation:
                                channel.path = AnimationPath::Rotation;
                                components = 4;
                                break;
                            case cgltf_animation_path_type_scale: channel.path = AnimationPath::Scale; break;
                            default: continue; // poids des morph targets : pas gérés
                        }
                        switch (from.sampler->interpolation) {
                            case cgltf_interpolation_type_step: channel.interpolation = AnimationInterpolation::Step; break;
                            case cgltf_interpolation_type_cubic_spline:
                                channel.interpolation = AnimationInterpolation::CubicSpline;
                                break;
                            default: channel.interpolation = AnimationInterpolation::Linear; break;
                        }
                        const int node = nodeSlots[static_cast<std::size_t>(from.target_node - gltf.nodes)];
                        const cgltf_accessor& input = *from.sampler->input;
                        const cgltf_accessor& output = *from.sampler->output;
                        const std::size_t perKey = channel.interpolation == AnimationInterpolation::CubicSpline ? 3 : 1;
                        if (node < 0 || input.count == 0 || output.count != input.count * perKey
                            || cgltf_num_components(output.type) != static_cast<cgltf_size>(components)) {
                            model.warnings.push_back("animation « " + animation.name + " » : courbe invalide ignorée");
                            continue;
                        }
                        channel.node = static_cast<std::uint32_t>(node);
                        channel.times.resize(input.count);
                        cgltf_accessor_unpack_floats(&input, channel.times.data(), channel.times.size());
                        channel.values.resize(output.count * static_cast<std::size_t>(components));
                        cgltf_accessor_unpack_floats(&output, channel.values.data(), channel.values.size());
                        // Instants croissants exigés par glTF : un fichier fautif ne doit pas égarer la recherche des clés.
                        if (!std::ranges::is_sorted(channel.times)
                            || !std::ranges::all_of(channel.times, [](float t) { return std::isfinite(t); })) {
                            model.warnings.push_back("animation « " + animation.name + " » : instants dans le désordre, courbe ignorée");
                            continue;
                        }
                        animation.duration = std::max(animation.duration, channel.times.back());
                        animation.channels.push_back(std::move(channel));
                    }
                    model.skeleton.animations.push_back(std::move(animation));
                }
            }

            void Load() {
                imageSlots.assign(gltf.images_count, -1);
                LoadMaterials();
                LoadCovers();
                // La scène par défaut, sinon la première, sinon tous les nœuds racines.
                const cgltf_scene* scene = gltf.scene ? gltf.scene : (gltf.scenes_count > 0 ? gltf.scenes : nullptr);
                animated = gltf.skins_count > 0 || gltf.animations_count > 0;
                if (animated) {
                    LoadSkeleton(scene);
                }
                if (scene) {
                    for (std::size_t n = 0; n < scene->nodes_count; ++n) {
                        AddNode(*scene->nodes[n], 0);
                    }
                } else {
                    for (std::size_t n = 0; n < gltf.nodes_count; ++n) {
                        if (!gltf.nodes[n].parent) {
                            AddNode(gltf.nodes[n], 0);
                        }
                    }
                }
                if (model.materials.empty()) {
                    DefaultMaterial();
                }
                if (animated) {
                    LoadAnimations();
                    // Aucun maillage animé (tous ignorés) : le modèle reste statique ; sans aucun maillage, c'est un
                    // fichier d'animations seules (export Mixamo « Without Skin ») : son squelette sert.
                    if (model.skinVertices.empty() && !model.vertices.empty()) {
                        model.skeleton = {};
                    }
                }
                FinishMorphs();
                // Boîte de la pose de repos ; un modèle animé est d'abord mis dans cette pose.
                if (model.vertices.empty()) {
                    return;
                }
                PoseEvaluator pose;
                if (model.IsAnimated()) {
                    pose.Evaluate(model.skeleton, {});
                }
                Math::Box3f& bounds = model.bounds;
                for (std::size_t v = 0; v < model.vertices.size(); ++v) {
                    const Vector3f p = model.IsAnimated()
                                     ? SkinPosition(pose.GetJointMatrices(), model.skinVertices[v], model.vertices[v].position)
                                     : model.vertices[v].position;
                    if (v == 0) {
                        bounds.min = bounds.max = p;
                    }
                    bounds.min = {std::min(bounds.min.x, p.x), std::min(bounds.min.y, p.y), std::min(bounds.min.z, p.z)};
                    bounds.max = {std::max(bounds.max.x, p.x), std::max(bounds.max.y, p.y), std::max(bounds.max.z, p.z)};
                }
            }
        };
    }

    namespace {
        // Fichier analysé. Pour un .glb, cgltf pointe dans bytes (le bloc binaire) : bytes doit lui survivre,
        // d'où l'ordre des membres (détruits à l'envers).
        struct Parsed
        {
            std::vector<std::uint8_t> bytes;
            std::unique_ptr<cgltf_data, decltype(&cgltf_free)> gltf{nullptr, &cgltf_free};
        };

        // Lit et analyse le fichier (sans charger les .bin).
        std::expected<Parsed, std::string> Parse(const std::filesystem::path& path, const cgltf_options& options) {
            const std::string fileName = Platform::ToUtf8(path.filename());
            Parsed parsed;
            if (!Platform::ReadFileBytes(path, parsed.bytes)) {
                return std::unexpected("impossible de lire « " + fileName + " »");
            }
            cgltf_data* data = nullptr;
            const cgltf_result result = cgltf_parse(&options, parsed.bytes.data(), parsed.bytes.size(), &data);
            parsed.gltf.reset(data);
            if (result != cgltf_result_success) {
                return std::unexpected("« " + fileName + " » : " + Describe(result));
            }
            return parsed;
        }

        // EXT_meshopt_compression (fichiers passés par gltfpack -c, 6 fois plus petits) : chaque vue compressée est
        // décodée une fois dans sa propre mémoire (cgltf_buffer_view::data), que cgltf lit ensuite à la place du
        // buffer et libère dans cgltf_free (d'où malloc, son allocateur par défaut).
        std::expected<void, std::string> DecodeMeshopt(cgltf_data& gltf) {
            for (cgltf_size i = 0; i < gltf.buffer_views_count; ++i) {
                cgltf_buffer_view& view = gltf.buffer_views[i];
                if (!view.has_meshopt_compression) {
                    continue;
                }
                const cgltf_meshopt_compression& compression = view.meshopt_compression;
                if (!compression.buffer || !compression.buffer->data || compression.stride == 0
                    || compression.offset + compression.size > compression.buffer->size) {
                    return std::unexpected("données compressées absentes");
                }
                const auto* source = static_cast<const unsigned char*>(compression.buffer->data) + compression.offset;
                void* decoded = std::malloc(compression.count * compression.stride);
                if (!decoded) {
                    return std::unexpected("mémoire insuffisante");
                }
                view.data = decoded;
                int result = -1;
                switch (compression.mode) {
                case cgltf_meshopt_compression_mode_attributes:
                    result = meshopt_decodeVertexBuffer(decoded, compression.count, compression.stride, source, compression.size);
                    break;
                case cgltf_meshopt_compression_mode_triangles:
                    result = meshopt_decodeIndexBuffer(decoded, compression.count, compression.stride, source, compression.size);
                    break;
                case cgltf_meshopt_compression_mode_indices:
                    result = meshopt_decodeIndexSequence(decoded, compression.count, compression.stride, source, compression.size);
                    break;
                default:
                    break;
                }
                if (result != 0) {
                    return std::unexpected("données compressées illisibles");
                }
                // Filtres : normales en octaèdre, rotations en quaternion, positions en exposant partagé.
                switch (compression.filter) {
                case cgltf_meshopt_compression_filter_octahedral:
                    meshopt_decodeFilterOct(decoded, compression.count, compression.stride);
                    break;
                case cgltf_meshopt_compression_filter_quaternion:
                    meshopt_decodeFilterQuat(decoded, compression.count, compression.stride);
                    break;
                case cgltf_meshopt_compression_filter_exponential:
                    meshopt_decodeFilterExp(decoded, compression.count, compression.stride);
                    break;
                default:
                    break;
                }
            }
            return {};
        }

        cgltf_options FileOptions() {
            cgltf_options options{};
            options.file.read = &ReadFile;
            options.file.release = &ReleaseFile;
            return options;
        }
    }

    std::expected<ModelData, std::string> LoadModelFile(const std::filesystem::path& path, bool images, bool prepare) {
        const std::string fileName = Platform::ToUtf8(path.filename());
        const cgltf_options options = FileOptions();
        auto parsed = Parse(path, options);
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        cgltf_data* gltf = parsed->gltf.get();
        for (std::size_t i = 0; i < gltf->extensions_required_count; ++i) {
            const std::string_view extension = gltf->extensions_required[i];
            // Extensions sans effet sur ce qu'on lit, ou lues directement par cgltf (entiers normalisés).
            if (extension != "KHR_mesh_quantization" && extension != "KHR_texture_transform"
                && extension != "KHR_materials_unlit" && extension != "KHR_materials_emissive_strength"
                && extension != "KHR_materials_transmission" && extension != "KHR_materials_ior"
                && extension != "KHR_materials_volume"
                && extension != "EXT_meshopt_compression") {
                return std::unexpected("« " + fileName + " » : extension " + std::string(extension)
                                       + " non gérée (réexporter sans elle)");
            }
        }
        // Chemin UTF-8 : cgltf y colle le nom des .bin, puis nous le rend dans ReadFile.
        cgltf_result result = cgltf_load_buffers(&options, gltf, Platform::ToUtf8(path).c_str());
        if (result != cgltf_result_success) {
            return std::unexpected("« " + fileName + " » : " + Describe(result));
        }
        result = cgltf_validate(gltf);
        if (result != cgltf_result_success) {
            return std::unexpected("« " + fileName + " » : " + Describe(result));
        }
        // Après la validation : elle vérifie le pas des sommets compressés, que meshoptimizer exige.
        if (auto decoded = DecodeMeshopt(*gltf); !decoded) {
            return std::unexpected("« " + fileName + " » : " + decoded.error());
        }

        Loader loader{.gltf = *gltf, .directory = path.parent_path(), .images = images};
        loader.Load();
        if (loader.model.indices.empty()) {
            // Fichier d'animations seules (export Mixamo « Without Skin ») : son squelette et ses courbes servent
            // (AnimationGraph::files) ; rien à préparer pour le rendu.
            if (!loader.model.skeleton.animations.empty()) {
                return std::move(loader.model);
            }
            return std::unexpected("« " + fileName + " » : aucun triangle");
        }
        if (prepare) {
            PrepareModel(loader.model, images);
        }
        return std::move(loader.model);
    }

    namespace {
        // Tout sauf le nom : deux matériaux égaux se dessinent pareil.
        auto MaterialKey(const ModelMaterial& m) {
            return std::tie(m.baseColor, m.baseColorImage, m.emissive, m.emissiveImage, m.metallic, m.roughness,
                            m.metallicRoughnessImage, m.normalImage, m.normalScale, m.parallaxDepth, m.occlusionImage, m.occlusionStrength,
                            m.alphaCutoff, m.doubleSided, m.blend, m.transmission, m.ior, m.attenuationColor,
                            m.attenuationDistance, m.thickness, m.layers, m.layerMaskImage);
        }

        // Ordre des triangles dans un bloc : opaques à une face, opaques à deux faces (ces deux sortes font chacune une
        // seule primitive d'ombre), à seuil d'alpha (une ombre par matériau), transparents (pas d'ombre).
        enum class ShadowKind : std::uint32_t { SingleSided, DoubleSided, Masked, None };
        ShadowKind GetShadowKind(const ModelMaterial& material) {
            if (material.blend) {
                return ShadowKind::None;
            }
            if (material.alphaCutoff > 0.0f) {
                return ShadowKind::Masked;
            }
            return material.doubleSided ? ShadowKind::DoubleSided : ShadowKind::SingleSided;
        }

        // Découpe chaque primitive en paquets (meshoptimizer) et range ses indices paquet par paquet : les plages des
        // primitives et des ombres ne changent pas. Chaque primitive est d'abord ramenée à ses seuls sommets, sinon
        // meshoptimizer parcourt tous les sommets du modèle pour chacune (quadratique sur une station à blocs).
        void BuildMeshlets(ModelData& model) {
            model.meshlets.clear();
            model.meshletVertices.clear();
            model.meshletTriangles.clear();
            std::vector<std::uint32_t> indices;
            indices.reserve(model.indices.size());
            std::vector<std::uint32_t> local(model.vertices.size(), std::numeric_limits<std::uint32_t>::max());
            std::vector<std::uint32_t> globals;
            std::vector<Math::Vector3f> positions;
            std::vector<std::uint32_t> localIndices;
            std::vector<meshopt_Meshlet> meshlets;
            std::vector<std::uint32_t> meshletVertices;
            std::vector<std::uint8_t> meshletTriangles;
            // Modèle complet puis chaque niveau : leurs indices se suivent dans cet ordre, les plages restent les mêmes.
            std::vector<std::vector<ModelPrimitive>*> lists{&model.primitives};
            for (ModelLod& lod : model.lods) {
                lists.push_back(&lod.primitives);
            }
            for (std::vector<ModelPrimitive>* list : lists) {
                for (std::uint32_t p = 0; p < list->size(); ++p) {
                    ModelPrimitive& primitive = (*list)[p];
                    const std::span<const std::uint32_t> source(model.indices.data() + primitive.firstIndex, primitive.indexCount);
                    globals.clear();
                    positions.clear();
                    localIndices.clear();
                    for (const std::uint32_t index : source) {
                        if (local[index] == std::numeric_limits<std::uint32_t>::max()) {
                            local[index] = static_cast<std::uint32_t>(globals.size());
                            globals.push_back(index);
                            positions.push_back(model.vertices[index].position);
                        }
                        localIndices.push_back(local[index]);
                    }
                    for (const std::uint32_t index : globals) {
                        local[index] = std::numeric_limits<std::uint32_t>::max();
                    }

                    if (localIndices.empty()) { // pièce effacée par un niveau simplifié
                        primitive.firstMeshlet = static_cast<std::uint32_t>(model.meshlets.size());
                        primitive.meshletCount = 0;
                        primitive.firstIndex = static_cast<std::uint32_t>(indices.size());
                        continue;
                    }
                    // Poids du cône 0,25 (conseil de meshoptimizer) : paquets un peu plus plats, plus souvent écartés de dos.
                    meshlets.resize(meshopt_buildMeshletsBound(localIndices.size(), ModelMeshletMaxVertices, ModelMeshletMaxTriangles));
                    meshletVertices.resize(localIndices.size());
                    meshletTriangles.resize(localIndices.size());
                    meshlets.resize(meshopt_buildMeshlets(meshlets.data(), meshletVertices.data(), meshletTriangles.data(),
                                                          localIndices.data(), localIndices.size(), &positions[0].x, positions.size(),
                                                          sizeof(Math::Vector3f), ModelMeshletMaxVertices, ModelMeshletMaxTriangles, 0.25f));
                    const bool doubleSided = model.materials[primitive.material].doubleSided;
                    primitive.firstMeshlet = static_cast<std::uint32_t>(model.meshlets.size());
                    primitive.meshletCount = static_cast<std::uint32_t>(meshlets.size());
                    primitive.firstIndex = static_cast<std::uint32_t>(indices.size());
                    for (const meshopt_Meshlet& meshlet : meshlets) {
                        std::uint32_t* vertices = meshletVertices.data() + meshlet.vertex_offset;
                        std::uint8_t* triangles = meshletTriangles.data() + meshlet.triangle_offset;
                        meshopt_optimizeMeshlet(vertices, triangles, meshlet.triangle_count, meshlet.vertex_count);
                        const meshopt_Bounds bounds = meshopt_computeMeshletBounds(vertices, triangles, meshlet.triangle_count, &positions[0].x,
                                                                                   positions.size(), sizeof(Math::Vector3f));
                        ModelMeshlet& out = model.meshlets.emplace_back();
                        out.center = {bounds.center[0], bounds.center[1], bounds.center[2]};
                        out.radius = bounds.radius;
                        out.coneAxis = {bounds.cone_axis[0], bounds.cone_axis[1], bounds.cone_axis[2]};
                        out.coneCutoff = doubleSided ? 2.0f : bounds.cone_cutoff;
                        out.firstIndex = static_cast<std::uint32_t>(indices.size());
                        out.firstVertex = static_cast<std::uint32_t>(model.meshletVertices.size());
                        out.firstTriangle = static_cast<std::uint32_t>(model.meshletTriangles.size());
                        out.vertexCount = static_cast<std::uint16_t>(meshlet.vertex_count);
                        out.triangleCount = static_cast<std::uint16_t>(meshlet.triangle_count);
                        out.primitive = p;
                        for (std::uint32_t v = 0; v < meshlet.vertex_count; ++v) {
                            model.meshletVertices.push_back(globals[vertices[v]]);
                        }
                        for (std::uint32_t i = 0; i < meshlet.triangle_count * 3; ++i) {
                            model.meshletTriangles.push_back(triangles[i]);
                            indices.push_back(globals[vertices[triangles[i]]]);
                        }
                        model.meshletTriangles.resize((model.meshletTriangles.size() + 3) & ~std::size_t{3}, 0);
                    }
                }
            }
            model.indices = std::move(indices);
        }
    }

    namespace {
        // Niveaux simplifiés : chaque primitive à part (les plages d'un même bloc et matériau restent ensemble), bords
        // ouverts gardés (entre deux blocs, deux matériaux ou deux pièces : pas de fente). Les coutures d'UV et de
        // normales ne sont pas des bords : meshoptimizer réunit les sommets de même position. Chaque niveau repart du
        // modèle complet, pour un écart exact (partir du précédent irait deux fois plus vite, mais en additionnant les
        // écarts on les double à peu près : le niveau servirait deux fois moins loin). Il vise 1/2^niveau des
        // triangles sans dépasser un écart de LodErrorStep x 2^niveau de la taille du modèle (une petite pièce s'arrête
        // avant, plutôt que de déformer tout le niveau). meshopt_SimplifySparse : coût selon les indices de la
        // primitive, pas les sommets du modèle (sinon quadratique sur une station à blocs).
        constexpr float LodErrorStep = 0.0025f;
        // Un niveau qui garde plus que cette part des triangles du précédent ne vaut pas sa mémoire : on s'arrête.
        constexpr float LodMinGain = 0.8f;
        constexpr std::size_t LodMinTriangles = 256; // en dessous, le modèle complet coûte déjà peu

        void BuildLods(ModelData& model) {
            model.lods.clear();
            if (model.IsAnimated() || model.indices.size() < 3 * LodMinTriangles) {
                return;
            }
            const Math::Vector3f size = model.bounds.GetSize();
            const float extent = std::max({size.x, size.y, size.z});
            const std::size_t fullCount = model.indices.size();
            std::vector<std::uint32_t> simplified;
            std::size_t previousCount = fullCount;
            model.indices.reserve(2 * fullCount);
            for (std::uint32_t level = 1; level <= ModelMaxLods; ++level) {
                const auto ratio = std::ldexp(1.0, -static_cast<int>(level));
                const float maxError = LodErrorStep * extent * std::ldexp(1.0f, static_cast<int>(level) - 1);
                ModelLod lod;
                const std::size_t first = model.indices.size();
                for (const ModelPrimitive& primitive : model.primitives) {
                    const std::uint32_t* source = model.indices.data() + primitive.firstIndex;
                    simplified.resize(primitive.indexCount);
                    const auto target = static_cast<std::size_t>(static_cast<double>(primitive.indexCount / 3) * ratio) * 3;
                    float error = 0.0f;
                    const std::size_t count = meshopt_simplify(
                        simplified.data(), source, primitive.indexCount, &model.vertices[0].position.x, model.vertices.size(),
                        sizeof(ModelVertex), target, maxError,
                        meshopt_SimplifyLockBorder | meshopt_SimplifySparse | meshopt_SimplifyErrorAbsolute, &error);
                    lod.error = std::max(lod.error, error);
                    ModelPrimitive& out = lod.primitives.emplace_back(primitive);
                    out.firstIndex = static_cast<std::uint32_t>(model.indices.size());
                    out.indexCount = static_cast<std::uint32_t>(count);
                    out.firstMeshlet = 0;
                    out.meshletCount = 0;
                    model.indices.insert(model.indices.end(), simplified.begin(), simplified.begin() + static_cast<std::ptrdiff_t>(count));
                }
                const std::size_t count = model.indices.size() - first;
                if (static_cast<float>(count) > LodMinGain * static_cast<float>(previousCount)) {
                    model.indices.resize(first);
                    break;
                }
                // Ombres : chaque primitive d'ombre du modèle complet réunit des primitives qui se suivent ; celle du
                // niveau réunit les mêmes, rangées à la suite elles aussi.
                std::size_t p = 0;
                for (const ModelPrimitive& shadow : model.shadowPrimitives) {
                    while (p < model.primitives.size() && model.primitives[p].firstIndex < shadow.firstIndex) {
                        ++p;
                    }
                    ModelPrimitive& out = lod.shadowPrimitives.emplace_back(shadow);
                    out.firstIndex = p < lod.primitives.size() ? lod.primitives[p].firstIndex : static_cast<std::uint32_t>(model.indices.size());
                    out.indexCount = 0;
                    const std::uint32_t end = shadow.firstIndex + shadow.indexCount;
                    for (; p < model.primitives.size() && model.primitives[p].firstIndex < end; ++p) {
                        out.indexCount += lod.primitives[p].indexCount;
                    }
                }
                previousCount = count;
                model.lods.push_back(std::move(lod));
            }
        }
    }

    void PrepareModel(ModelData& model, bool meshlets) {
        if (model.materials.empty() || model.indices.size() < 3) {
            return;
        }
        // Matériaux identiques réunis : le premier reste, les suivants pointent vers lui.
        std::vector<std::uint32_t> remap(model.materials.size());
        std::vector<ModelMaterial> materials;
        for (std::size_t m = 0; m < model.materials.size(); ++m) {
            const auto same = std::ranges::find_if(materials, [&](const ModelMaterial& kept) {
                return MaterialKey(kept) == MaterialKey(model.materials[m]);
            });
            remap[m] = static_cast<std::uint32_t>(same - materials.begin());
            if (same == materials.end()) {
                materials.push_back(std::move(model.materials[m]));
            }
        }
        model.materials = std::move(materials);

        // Bloc de chaque triangle (selon son centre) pour un grand modèle fixe. Un modèle animé reste d'un bloc : ses
        // sommets bougent.
        const Math::Vector3f size = model.bounds.GetSize();
        const bool split = !model.IsAnimated() && std::max({size.x, size.y, size.z}) > 2.0f * ModelClusterSize;
        const auto cellOf = [&](std::uint32_t first) -> std::uint64_t {
            if (!split) {
                return 0;
            }
            const Math::Vector3f center = (model.vertices[model.indices[first]].position + model.vertices[model.indices[first + 1]].position
                                           + model.vertices[model.indices[first + 2]].position) / 3.0f;
            const auto cell = [&](float value, float min) {
                return static_cast<std::uint64_t>(std::clamp((value - min) / ModelClusterSize, 0.0f, 2097151.0f));
            };
            return cell(center.x, model.bounds.min.x) << 42 | cell(center.y, model.bounds.min.y) << 21
                 | cell(center.z, model.bounds.min.z);
        };

        // Triangles rangés par bloc, sorte d'ombre, puis matériau (dans l'ordre du fichier pour un même matériau).
        struct Triangle
        {
            std::uint64_t cell;
            std::uint32_t kind;
            std::uint32_t material;
            std::uint32_t first; // dans model.indices
        };
        std::vector<Triangle> triangles;
        triangles.reserve(model.indices.size() / 3);
        for (const ModelPrimitive& primitive : model.primitives) {
            const std::uint32_t material = remap[std::min<std::size_t>(primitive.material, remap.size() - 1)];
            const auto kind = static_cast<std::uint32_t>(GetShadowKind(model.materials[material]));
            for (std::uint32_t i = 0; i + 3 <= primitive.indexCount; i += 3) {
                triangles.push_back({cellOf(primitive.firstIndex + i), kind, material, primitive.firstIndex + i});
            }
        }
        std::ranges::stable_sort(triangles, [](const Triangle& a, const Triangle& b) {
            return std::tie(a.cell, a.kind, a.material) < std::tie(b.cell, b.kind, b.material);
        });

        std::vector<std::uint32_t> indices;
        indices.reserve(triangles.size() * 3);
        model.primitives.clear();
        model.shadowPrimitives.clear();
        model.clusters.clear();
        for (std::size_t t = 0; t < triangles.size(); ++t) {
            const Triangle& triangle = triangles[t];
            const bool newCell = t == 0 || triangle.cell != triangles[t - 1].cell;
            if (newCell && split) {
                const Math::Vector3f p = model.vertices[model.indices[triangle.first]].position;
                model.clusters.push_back({p, p});
            }
            const auto cluster = split ? static_cast<std::uint32_t>(model.clusters.size() - 1) : 0u;
            const auto first = static_cast<std::uint32_t>(indices.size());
            if (newCell || triangle.material != triangles[t - 1].material) {
                model.primitives.push_back({first, 0, triangle.material, cluster});
            }
            model.primitives.back().indexCount += 3;
            const auto kind = static_cast<ShadowKind>(triangle.kind);
            if (kind != ShadowKind::None) {
                const bool joined = !newCell && triangle.kind == triangles[t - 1].kind
                                 && (kind != ShadowKind::Masked || triangle.material == triangles[t - 1].material);
                if (!joined) {
                    model.shadowPrimitives.push_back({first, 0, triangle.material, cluster});
                }
                model.shadowPrimitives.back().indexCount += 3;
            }
            for (std::uint32_t corner = 0; corner < 3; ++corner) {
                const std::uint32_t index = model.indices[triangle.first + corner];
                indices.push_back(index);
                if (split) {
                    Math::Box3f& box = model.clusters.back();
                    const Math::Vector3f p = model.vertices[index].position;
                    box.min = {std::min(box.min.x, p.x), std::min(box.min.y, p.y), std::min(box.min.z, p.z)};
                    box.max = {std::max(box.max.x, p.x), std::max(box.max.y, p.y), std::max(box.max.z, p.z)};
                }
            }
        }
        model.indices = std::move(indices);
        if (meshlets && !model.IsAnimated()) {
            BuildLods(model);
            BuildMeshlets(model);
        }
    }

    std::expected<std::vector<std::string>, std::string> ListModelFiles(const std::filesystem::path& path) {
        auto parsed = Parse(path, FileOptions());
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        const cgltf_data* gltf = parsed->gltf.get();
        std::vector<std::string> files;
        const auto add = [&files](const char* uri) {
            if (std::optional<std::string> relative = ExternalUri(uri);
                relative && std::ranges::find(files, *relative) == files.end()) {
                files.push_back(std::move(*relative));
            }
        };
        for (std::size_t i = 0; i < gltf->buffers_count; ++i) {
            add(gltf->buffers[i].uri);
        }
        for (std::size_t i = 0; i < gltf->images_count; ++i) {
            add(gltf->images[i].uri);
        }
        return files;
    }

    MorphWeights ParseMorphWeights(std::string_view text) {
        MorphWeights weights;
        while (!text.empty()) {
            const std::size_t end = text.find('\n');
            std::string_view line = text.substr(0, end);
            text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
            if (!line.empty() && line.back() == '\r') {
                line.remove_suffix(1);
            }
            // Le nom de la forme peut contenir « = » : le poids est après le dernier. from_chars : point décimal quelle
            // que soit la langue du système.
            const std::size_t equal = line.rfind('=');
            if (equal == std::string_view::npos || equal == 0) {
                continue;
            }
            const std::string_view number = line.substr(equal + 1);
            float weight = 0.0f;
            const auto [last, error] = std::from_chars(number.data(), number.data() + number.size(), weight);
            if (error == std::errc{} && std::isfinite(weight)) {
                weights.emplace_back(std::string(line.substr(0, equal)), weight);
            }
        }
        return weights;
    }

    std::string SerializeMorphWeights(const MorphWeights& weights) {
        std::string text;
        for (const auto& [name, weight] : weights) {
            if (name.empty() || !std::isfinite(weight)) {
                continue;
            }
            if (!text.empty()) {
                text += '\n';
            }
            text += std::format("{}={}", name, weight); // le plus court qui relit la même valeur
        }
        return text;
    }
}
