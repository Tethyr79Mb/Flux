#include "Renderer/ModelCache.hpp"

#include "Flux/Assets/Image.hpp"
#include "Flux/Core/Log.hpp"
#include "Flux/Platform/Filesystem.hpp"
#include "Scene/Photometry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <ranges>

namespace Flux {
    namespace {
        // Cases des tables partagées par tous les modèles chargés : images (la 0 est l'image blanche) et matériaux (le
        // 0 est le matériau blanc sans image).
        constexpr std::uint32_t MaxImages = 4096;
        constexpr std::uint32_t MaxMaterials = 4096;
        constexpr std::uint32_t MaxLayers = 4096;
        // Modèles fixes dans le ray tracing, et leurs pièces (géométries de la structure et primitives) : 16 par modèle
        // en moyenne. Au-delà, un modèle reste dans les ombres mais ses reflets sont gris. 65 536 pièces ne suffisaient
        // plus à la station (message « tables des reflets en rayons pleines ») : 4 Mo pour les pièces, 0,5 Mo pour les
        // modèles, sans coût par image.
        constexpr std::uint32_t MaxRayModels = 16384;
        constexpr std::uint32_t MaxRayParts = 262144;

        // Doivent correspondre à RayModelData et RayPart dans shaders/Mesh.slang.
        struct RayModelData
        {
            std::array<std::uint32_t, 2> vertices; // adresse du premier sommet du modèle (ModelVertex), basse puis haute
            std::array<std::uint32_t, 2> indices;  // adresse des indices de sa page
            std::uint32_t firstGeometry;           // dans la table des pièces : une par géométrie de sa structure
            std::uint32_t firstPrimitive;          // puis une par primitive, dans l'ordre des indices
            std::uint32_t primitiveCount;
            std::uint32_t unused;
        };
        static_assert(sizeof(RayModelData) == 32);
        // Géométrie : x, premier indice dans la page ; y, 1 si ses matériaux n'ont qu'une face. Primitive : x, premier
        // indice ; y, nombre d'indices ; z, case du matériau.
        using RayPart = std::array<std::uint32_t, 4>;
        // Pages de géométrie : de quoi tenir la station et quelques vaisseaux dans une seule (32 + 16 Mo) ; les
        // modèles animés à part (os et poids à côté de chaque sommet). Un modèle plus grand a sa propre page.
        constexpr std::uint32_t PageVertices = 1u << 20;
        constexpr std::uint32_t PageIndices = 4u << 20;
        constexpr std::uint32_t AnimatedPageVertices = 1u << 18;
        constexpr std::uint32_t AnimatedPageIndices = 1u << 20;
        // Paquets d'une page fixe : un pour 32 triangles en moyenne (les paquets du Chasseur en ont 77), et leurs mots
        // (sommets et triangles) : au plus un sommet par indice et un mot pour quatre indices, soit 5/4 des indices.
        constexpr std::uint32_t PageMeshlets = PageIndices / 3 / 32;
        constexpr std::uint32_t PageMeshletWords = PageIndices + PageIndices / 4;

        // Doit correspondre à Meshlet dans shaders/ModelMesh.slang : un paquet d'une page.
        struct GpuMeshlet
        {
            std::array<float, 4> sphere; // centre dans le repère du modèle ; rayon
            std::array<float, 4> cone;   // axe ; coupure (ModelMeshlet::coneCutoff)
            std::uint32_t firstVertex;   // dans GeometryPage::meshletData : ses sommets, indices dans la page
            std::uint32_t firstTriangle; // dans GeometryPage::meshletData : ses triangles, 4 octets par mot
            std::uint32_t vertexCount;
            std::uint32_t triangleCount;
        };
        static_assert(sizeof(GpuMeshlet) == 48);

        // Paquets du modèle tels que le GPU les lit : sommets en indices de la page (premier sommet du modèle ajouté),
        // décalés de firstWord (sa place dans meshletData).
        void BuildGpuMeshlets(const ModelData& data, std::uint32_t firstVertex, std::uint32_t firstWord,
                              std::vector<GpuMeshlet>& meshlets, std::vector<std::uint32_t>& words) {
            meshlets.clear();
            words.clear();
            for (const ModelMeshlet& meshlet : data.meshlets) {
                GpuMeshlet& out = meshlets.emplace_back();
                out.sphere = {meshlet.center.x, meshlet.center.y, meshlet.center.z, meshlet.radius};
                out.cone = {meshlet.coneAxis.x, meshlet.coneAxis.y, meshlet.coneAxis.z, meshlet.coneCutoff};
                out.vertexCount = meshlet.vertexCount;
                out.triangleCount = meshlet.triangleCount;
                out.firstVertex = firstWord + static_cast<std::uint32_t>(words.size());
                for (std::uint32_t v = 0; v < meshlet.vertexCount; ++v) {
                    words.push_back(firstVertex + data.meshletVertices[meshlet.firstVertex + v]);
                }
                out.firstTriangle = firstWord + static_cast<std::uint32_t>(words.size());
                // ModelData::meshletTriangles complète chaque paquet à 4 octets : des mots entiers.
                const std::uint32_t wordCount = (meshlet.triangleCount * 3u + 3u) / 4u;
                for (std::uint32_t w = 0; w < wordCount; ++w) {
                    const std::uint8_t* bytes = data.meshletTriangles.data() + meshlet.firstTriangle + 4 * w;
                    words.push_back(std::uint32_t{bytes[0]} | std::uint32_t{bytes[1]} << 8 | std::uint32_t{bytes[2]} << 16
                                    | std::uint32_t{bytes[3]} << 24);
                }
            }
        }
        // Intervalle entre deux vérifications de la date d'un fichier (relu s'il a changé) : assez court pour voir
        // une retouche aussitôt, assez long pour ne pas interroger le disque à chaque image.
        constexpr std::chrono::milliseconds CheckInterval{1000};

        // Doit correspondre à MaterialData dans shaders/Mesh.slang : une case de la table des matériaux.
        struct MaterialData
        {
            Math::LinearColor color;    // linéaire : couleur de base
            Math::LinearColor emissive; // linéaire : lumière propre (rgb), multipliée par l'image émissive
            float metallic;             // x canal bleu de l'image métal-rugosité
            float roughness;            // x canal vert
            float normalScale;          // 0 : pas de carte de normales
            float occlusionStrength;    // 0 : pas d'occlusion
            float alphaCutoff;          // 0 : pas de seuil
            // Cases de la table des images (0 : blanche) : couleur de base, émissive, métal-rugosité, normales,
            // occlusion.
            std::array<std::uint32_t, 5> images;
            // Couches (MaterialLayerData) : cases [firstLayer, firstLayer + layerCount), masque dans la table des
            // images (0 : blanc, couches partout).
            std::uint32_t firstLayer;
            std::uint32_t layerCount;
            std::uint32_t maskImage;
            float parallaxDepth; // 0 : pas de relief creusé (hauteur dans l'alpha de la carte de normales)
            // Verre (GpuMaterial::glass) : part transmise (0 : verre d'un ancien modèle, son alpha la donne) et indice de
            // réfraction ; absorption : rgb, coefficient par mètre (loi de Beer), a, épaisseur de face (m).
            float transmission;
            float ior;
            std::array<float, 4> absorption;
        };
        static_assert(sizeof(MaterialData) == 112);

        // Coefficient d'absorption par mètre (rgb) d'où sort attenuationColor après attenuationDistance, et épaisseur.
        std::array<float, 4> GlassAbsorption(const ModelMaterial& m) {
            std::array<float, 4> absorption{0.0f, 0.0f, 0.0f, m.thickness};
            if (m.attenuationDistance > 0.0f) {
                const auto coefficient = [&](float color) { return -std::log(std::max(color, 1.0e-4f)) / m.attenuationDistance; };
                absorption = {coefficient(m.attenuationColor.r), coefficient(m.attenuationColor.g),
                              coefficient(m.attenuationColor.b), m.thickness};
            }
            return absorption;
        }

        // Doit correspondre à MaterialLayerData dans shaders/Mesh.slang : une couche d'un matériau multicouche
        // (ModelMaterialLayer).
        struct MaterialLayerData
        {
            Math::LinearColor tint; // rgb ; a : opacité de la couche
            float metallic;
            float roughness;
            float tiling;
            float normalScale; // 0 : pas de relief
            float sharpness;
            float heightInfluence;
            std::uint32_t colorImage; // cases de la table des images (0 : blanche)
            std::uint32_t dataImage;
            std::uint32_t maskChannel; // 0 à 3 ; 4 : partout
            float rotation;            // radians, 0 : image répétée telle quelle
            std::uint32_t detail; // 1 : nuance ce qui est dessous ; 0 : le remplace
            std::uint32_t padding;
        };
        static_assert(sizeof(MaterialLayerData) == 64);

        // Date la plus récente du fichier et de ceux lus avec lui ; un fichier absent compte pour rien (son apparition
        // change la date).
        std::filesystem::file_time_type LatestWriteTime(const std::filesystem::path& path,
                                                        const std::vector<std::filesystem::path>& dependencies,
                                                        std::error_code& error) {
            std::filesystem::file_time_type latest = std::filesystem::last_write_time(path, error);
            for (const std::filesystem::path& dependency : dependencies) {
                std::error_code missing;
                const std::filesystem::file_time_type time = std::filesystem::last_write_time(dependency, missing);
                if (!missing) {
                    latest = std::max(latest, time);
                }
            }
            return latest;
        }

        // Indices des images d'un matériau dans MaterialData::images.
        constexpr std::size_t BaseColorImage = 0;
        constexpr std::size_t NormalImage = 3;
        constexpr std::size_t OcclusionImage = 4;

        // Cube unité centré ; chaque face a ses 4 sommets (normale propre, image entière).
        ModelData BuildCube() {
            struct Face
            {
                Math::Vector3f normal;
                Math::Vector3f tangent;
            };
            constexpr std::array<Face, 6> faces{{
                {{1, 0, 0}, {0, 0, -1}},
                {{-1, 0, 0}, {0, 0, 1}},
                {{0, 1, 0}, {1, 0, 0}},
                {{0, -1, 0}, {1, 0, 0}},
                {{0, 0, 1}, {1, 0, 0}},
                {{0, 0, -1}, {-1, 0, 0}},
            }};
            ModelData mesh;
            for (const Face& face : faces) {
                // bitangent = normal x tangent, donc tangent x bitangent = normal : sens antihoraire vu de l'extérieur.
                const Math::Vector3f bitangent = Math::Cross(face.normal, face.tangent);
                const Math::Vector3f center = face.normal * 0.5f;
                const Math::Vector3f u = face.tangent * 0.5f;
                const Math::Vector3f v = bitangent * 0.5f;
                const auto base = static_cast<uint32_t>(mesh.vertices.size());
                mesh.vertices.push_back({center - u - v, face.normal, {0.0f, 1.0f}});
                mesh.vertices.push_back({center + u - v, face.normal, {1.0f, 1.0f}});
                mesh.vertices.push_back({center + u + v, face.normal, {1.0f, 0.0f}});
                mesh.vertices.push_back({center - u + v, face.normal, {0.0f, 0.0f}});
                for (const uint32_t corner : {0u, 1u, 2u, 0u, 2u, 3u}) {
                    mesh.indices.push_back(base + corner);
                }
            }
            mesh.primitives.push_back({0, static_cast<uint32_t>(mesh.indices.size()), 0});
            mesh.materials.emplace_back();
            PrepareModel(mesh);
            return mesh;
        }

        // Sphère de diamètre 1 en méridiens et parallèles : 64 x 32 cases, assez pour un reflet net sans facettes
        // visibles à quelques mètres (4 000 triangles). Image enroulée une fois autour, comme dans Blender.
        ModelData BuildSphere() {
            constexpr std::uint32_t Segments = 64;
            constexpr std::uint32_t Rings = 32;
            constexpr float Pi = 3.14159265358979f;
            ModelData mesh;
            mesh.vertices.reserve((Segments + 1) * (Rings + 1));
            for (std::uint32_t ring = 0; ring <= Rings; ++ring) {
                const float v = static_cast<float>(ring) / Rings;
                const float polar = v * Pi; // 0 en haut
                for (std::uint32_t segment = 0; segment <= Segments; ++segment) {
                    const float u = static_cast<float>(segment) / Segments;
                    const float azimuth = u * 2.0f * Pi;
                    const Math::Vector3f normal{std::sin(polar) * std::cos(azimuth), std::cos(polar),
                                                -std::sin(polar) * std::sin(azimuth)};
                    mesh.vertices.push_back({normal * 0.5f, normal, {u, v}});
                }
            }
            for (std::uint32_t ring = 0; ring < Rings; ++ring) {
                for (std::uint32_t segment = 0; segment < Segments; ++segment) {
                    const std::uint32_t a = ring * (Segments + 1) + segment; // en haut à gauche
                    const std::uint32_t b = a + Segments + 1;                // en dessous
                    // Antihoraire vu de l'extérieur ; pas de triangle aplati aux pôles.
                    if (ring != 0) {
                        mesh.indices.insert(mesh.indices.end(), {a, b, a + 1});
                    }
                    if (ring != Rings - 1) {
                        mesh.indices.insert(mesh.indices.end(), {a + 1, b, b + 1});
                    }
                }
            }
            mesh.primitives.push_back({0, static_cast<uint32_t>(mesh.indices.size()), 0});
            mesh.materials.emplace_back();
            PrepareModel(mesh);
            return mesh;
        }
    }

    GpuModelResources& GpuModelResources::operator=(GpuModelResources&& other) noexcept {
        if (this != &other) {
            Release();
            m_owner = std::exchange(other.m_owner, nullptr);
            page = other.page;
            firstVertex = other.firstVertex;
            vertexCount = std::exchange(other.vertexCount, 0);
            firstIndex = other.firstIndex;
            indexCount = std::exchange(other.indexCount, 0);
            firstImage = other.firstImage;
            imageCount = std::exchange(other.imageCount, 0);
            firstMaterial = other.firstMaterial;
            materialCount = std::exchange(other.materialCount, 0);
            firstLayer = other.firstLayer;
            layerCount = std::exchange(other.layerCount, 0);
            firstMeshlet = other.firstMeshlet;
            meshletCount = std::exchange(other.meshletCount, 0);
            firstMeshletWord = other.firstMeshletWord;
            meshletWordCount = std::exchange(other.meshletWordCount, 0);
            rayModel = std::exchange(other.rayModel, NoRayModel);
            firstRayPart = other.firstRayPart;
            rayPartCount = std::exchange(other.rayPartCount, 0);
            images = std::move(other.images);
            sharedImages = std::move(other.sharedImages);
            other.sharedImages.clear();
        }
        return *this;
    }

    void GpuModelResources::Release() {
        if (m_owner) {
            m_owner->Release(*this);
            m_owner = nullptr;
        }
    }

    ModelCache::~ModelCache() {
        // Les modèles retirés (Retire) rendent leurs places à ce cache : avant qu'il disparaisse.
        m_device.WaitIdle();
    }

    void ModelCache::Retire(GpuModel model) {
        m_device.Retire([old = std::move(model)]() mutable { old = {}; });
    }

    void ModelCache::SetImage(std::uint32_t slot, const RHI::Texture& texture) {
        m_sceneGroup->SetTableTexture(ImageTableSlot, slot, texture, *m_sampler);
    }

    void ModelCache::Release(GpuModelResources& resources) {
        GeometryPage& page = m_pages[resources.page];
        page.vertexRanges.Free(resources.firstVertex, resources.vertexCount);
        page.indexRanges.Free(resources.firstIndex, resources.indexCount);
        // Les cases rendues gardent leur image jusqu'à ce qu'une autre la remplace : aucun matériau ne les lit plus.
        m_imageSlots.Free(resources.firstImage, resources.imageCount);
        m_materialSlots.Free(resources.firstMaterial, resources.materialCount);
        m_layerSlots.Free(resources.firstLayer, resources.layerCount);
        if (resources.rayModel != GpuModelResources::NoRayModel) {
            m_rayModelSlots.Free(resources.rayModel, 1);
        }
        m_rayPartSlots.Free(resources.firstRayPart, resources.rayPartCount);
        page.meshletRanges.Free(resources.firstMeshlet, resources.meshletCount);
        page.meshletDataRanges.Free(resources.firstMeshletWord, resources.meshletWordCount);
        resources.vertexCount = resources.indexCount = resources.imageCount = resources.materialCount = resources.layerCount = 0;
        resources.meshletCount = resources.meshletWordCount = 0;
        resources.images.clear();
        if (!resources.sharedImages.empty()) {
            const std::scoped_lock lock(m_sharedMutex);
            for (const std::string& key : resources.sharedImages) {
                if (const auto found = m_sharedImages.find(key); found != m_sharedImages.end() && --found->second.users == 0) {
                    ++m_unusedImages;
                }
            }
            resources.sharedImages.clear();
        }
    }

    bool ModelCache::IsImageShared(std::string_view key) const {
        const std::scoped_lock lock(m_sharedMutex);
        return m_sharedImages.contains(key);
    }

    void ModelCache::ReleaseUnusedImages() {
        // Rien en lecture : aucun fil n'a pu compter sur une de ces images. Plus aucun modèle ne les lit et le GPU a
        // fini avec eux (Release passe par Retire) : détruites tout de suite.
        if (m_unusedImages == 0 || GetLoadingCount() != 0) {
            return;
        }
        const std::scoped_lock lock(m_sharedMutex);
        std::erase_if(m_sharedImages, [this](const auto& entry) {
            if (entry.second.users != 0) {
                return false;
            }
            m_imageSlots.Free(entry.second.slot, 1);
            return true;
        });
        m_unusedImages = 0;
    }

    std::expected<std::unique_ptr<ModelCache>, std::string> ModelCache::Create(RHI::Device& device) {
        std::unique_ptr<ModelCache> cache(new ModelCache(device));
        cache->m_meshlets = device.HasMeshShaders();
        // Configuration minimum (sans mesh shaders) : 2 couches au plus, les premières de la liste ; chaque couche coûte
        // 3 lectures de texture (6 en mélange par la hauteur) par pixel de coque.
        cache->m_layerLimit = cache->m_meshlets ? MaxMaterialLayers : MaxMaterialLayersMinimum;
        cache->m_rayTracing = device.HasRayTracing();

        // Répété (les UV des modèles sortent souvent de [0, 1]), filtré entre les mips, anisotrope : les couches répétées
        // des matériaux multicouches restent nettes sur une coque vue de biais.
        auto sampler = device.CreateSampler({.filter = RHI::Filter::Linear, .mipFilter = RHI::Filter::Linear,
                                             .address = RHI::AddressMode::Repeat, .anisotropy = 16.0f});
        if (!sampler) {
            return std::unexpected(sampler.error());
        }
        cache->m_sampler = std::move(*sampler);

        // Lues aussi en compute : le sol touché par les rayons des reflets (RayGroundSurface dans Lighting.slang) prend
        // la couleur moyenne de ses matières. Sans le calcul dans la liaison, le pilote AMD plantait à la création du
        // pipeline d'éclairage en rayons.
        constexpr auto binding = [](std::uint32_t slot) {
            return RHI::Binding{slot, RHI::BindingType::Texture, RHI::ShaderStage::Fragment | RHI::ShaderStage::Compute};
        };
        // Groupe blanc, et ceux des textures du sol (GroundTextures, l'ancien vit le temps d'en faire un nouveau).
        constexpr std::array groundBindings{binding(GroundColorSlot), binding(GroundNormalSlot)};
        auto groundLayout = device.CreateBindGroupLayout({.bindings = groundBindings, .maxGroups = 4});
        if (!groundLayout) {
            return std::unexpected(groundLayout.error());
        }
        cache->m_groundLayout = std::move(*groundLayout);
        // L'éclairage différé (LightingRenderer, en compute) lit les matériaux des points touchés par les reflets.
        constexpr RHI::ShaderStage pixels = RHI::ShaderStage::Fragment | RHI::ShaderStage::Compute;
        constexpr std::array sceneBindings{
            RHI::Binding{ImageTableSlot, RHI::BindingType::TextureTable, pixels, MaxImages},
            RHI::Binding{MaterialTableSlot, RHI::BindingType::StorageBuffer, pixels},
            RHI::Binding{LayerTableSlot, RHI::BindingType::StorageBuffer, pixels},
            RHI::Binding{RayModelTableSlot, RHI::BindingType::StorageBuffer, pixels},
            RHI::Binding{RayPartTableSlot, RHI::BindingType::StorageBuffer, pixels}};
        auto sceneLayout = device.CreateBindGroupLayout({.bindings = sceneBindings, .maxGroups = 1});
        if (!sceneLayout) {
            return std::unexpected(sceneLayout.error());
        }
        cache->m_sceneLayout = std::move(*sceneLayout);

        constexpr std::array<std::uint8_t, 4> white{255, 255, 255, 255};
        auto image = device.CreateTexture(RHI::Format::RGBA8Srgb, {1, 1}, white);
        if (!image) {
            return std::unexpected(image.error());
        }
        cache->m_whiteImage = std::move(*image);
        // Le groupe blanc tient la place des textures du sol tant qu'elles chargent : un tableau d'une couche, comme le
        // lit le shader (Sampler2DArray ; une vue 2D simple y est une erreur de validation).
        auto whiteArray = device.CreateTextureArray(RHI::Format::RGBA8Srgb, {1, 1}, 1, white);
        if (!whiteArray) {
            return std::unexpected(whiteArray.error());
        }
        cache->m_whiteArray = std::move(*whiteArray);
        cache->m_whiteGroup = device.CreateBindGroup(*cache->m_groundLayout);
        if (!cache->m_whiteGroup) {
            return std::unexpected("allocation du groupe de l'image blanche");
        }
        for (const RHI::Binding& slot : groundBindings) {
            cache->m_whiteGroup->SetTexture(slot.slot, *cache->m_whiteArray, *cache->m_sampler);
        }

        // Tables : l'image blanche et le matériau blanc en case 0, toujours remplies.
        const MaterialData whiteMaterial{{1.0f, 1.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, {}, 0, 0, 0, 0.0f,
                                         0.0f, 1.5f, {}};
        std::vector<MaterialData> materials(MaxMaterials, whiteMaterial);
        auto table = device.CreateBuffer({MaxMaterials * sizeof(MaterialData), RHI::BufferUsage::Storage}, materials.data());
        if (!table) {
            return std::unexpected(table.error());
        }
        cache->m_materialTable = std::move(*table);
        auto layerTable = device.CreateBuffer({MaxLayers * sizeof(MaterialLayerData), RHI::BufferUsage::Storage});
        if (!layerTable) {
            return std::unexpected(layerTable.error());
        }
        cache->m_layerTable = std::move(*layerTable);
        auto rayModelTable = device.CreateBuffer({MaxRayModels * sizeof(RayModelData), RHI::BufferUsage::Storage});
        auto rayPartTable = device.CreateBuffer({MaxRayParts * sizeof(RayPart), RHI::BufferUsage::Storage});
        if (!rayModelTable || !rayPartTable) {
            return std::unexpected(!rayModelTable ? rayModelTable.error() : rayPartTable.error());
        }
        cache->m_rayModelTable = std::move(*rayModelTable);
        cache->m_rayPartTable = std::move(*rayPartTable);
        cache->m_sceneGroup = device.CreateBindGroup(*cache->m_sceneLayout);
        if (!cache->m_sceneGroup) {
            return std::unexpected("allocation du groupe des tables de matériaux");
        }
        cache->m_sceneGroup->SetTableTexture(ImageTableSlot, 0, *cache->m_whiteImage, *cache->m_sampler);
        cache->m_sceneGroup->SetBuffer(MaterialTableSlot, *cache->m_materialTable);
        cache->m_sceneGroup->SetBuffer(LayerTableSlot, *cache->m_layerTable);
        cache->m_sceneGroup->SetBuffer(RayModelTableSlot, *cache->m_rayModelTable);
        cache->m_sceneGroup->SetBuffer(RayPartTableSlot, *cache->m_rayPartTable);
        cache->m_imageSlots = RangeAllocator(MaxImages);
        cache->m_materialSlots = RangeAllocator(MaxMaterials);
        cache->m_layerSlots = RangeAllocator(MaxLayers);
        cache->m_rayModelSlots = RangeAllocator(MaxRayModels);
        cache->m_rayPartSlots = RangeAllocator(MaxRayParts);
        cache->m_imageSlots.Allocate(1);
        cache->m_materialSlots.Allocate(1);

        auto cube = cache->Upload(BuildCube(), "cube");
        if (!cube) {
            return std::unexpected(cube.error());
        }
        cache->m_cube = std::move(*cube);
        auto sphere = cache->Upload(BuildSphere(), "sphere");
        if (!sphere) {
            return std::unexpected(sphere.error());
        }
        cache->m_sphere = std::move(*sphere);
        return cache;
    }

    // Place les sommets, les indices et les paquets du modèle dans une page de géométrie (une nouvelle si aucune n'a la
    // place) et les y envoie.
    bool ModelCache::PlaceGeometry(const ModelData& data, GpuModelResources& resources) {
        const auto vertexCount = static_cast<std::uint32_t>(data.vertices.size());
        const auto indexCount = static_cast<std::uint32_t>(data.indices.size());
        const bool animated = data.IsAnimated();
        // Paquets : seulement pour les mesh shaders, qui ne lisent que les pages fixes.
        const bool meshlets = m_meshlets && !animated && !data.meshlets.empty();
        const auto meshletCount = meshlets ? static_cast<std::uint32_t>(data.meshlets.size()) : 0u;
        std::uint32_t wordCount = 0;
        if (meshlets) {
            for (const ModelMeshlet& meshlet : data.meshlets) {
                wordCount += meshlet.vertexCount + (meshlet.triangleCount * 3u + 3u) / 4u;
            }
        }
        const auto fits = [&](const GeometryPage& page) {
            return page.animated == animated && page.vertexRanges.GetLargestFree() >= vertexCount
                && page.indexRanges.GetLargestFree() >= indexCount
                && (!meshlets || (page.meshletRanges.GetLargestFree() >= meshletCount
                                  && page.meshletDataRanges.GetLargestFree() >= wordCount));
        };
        std::optional<std::uint32_t> page;
        for (std::uint32_t p = 0; p < m_pages.size() && !page; ++p) {
            if (fits(m_pages[p])) {
                page = p;
            }
        }
        if (!page) {
            GeometryPage created;
            created.animated = animated;
            const std::uint32_t vertices = std::max(vertexCount, animated ? AnimatedPageVertices : PageVertices);
            const std::uint32_t indices = std::max(indexCount, animated ? AnimatedPageIndices : PageIndices);
            // Storage : les mesh shaders lisent les sommets eux-mêmes.
            RHI::BufferUsage vertexUsage = m_meshlets && !animated ? RHI::BufferUsage::Vertex | RHI::BufferUsage::Storage
                                                                  : RHI::BufferUsage::Vertex;
            RHI::BufferUsage indexUsage = RHI::BufferUsage::Index;
            // Ray tracing : les structures des modèles fixes sont construites depuis les sommets et indices de la page.
            if (m_rayTracing && !animated) {
                vertexUsage = vertexUsage | RHI::BufferUsage::AccelerationInput;
                indexUsage = indexUsage | RHI::BufferUsage::AccelerationInput;
            }
            auto vertexBuffer = m_device.CreateBuffer({std::uint64_t{vertices} * sizeof(ModelVertex), vertexUsage});
            auto indexBuffer = m_device.CreateBuffer({std::uint64_t{indices} * sizeof(std::uint32_t), indexUsage});
            if (!vertexBuffer || !indexBuffer) {
                Log::Error("géométrie des modèles : {}", !vertexBuffer ? vertexBuffer.error() : indexBuffer.error());
                return false;
            }
            created.vertices = std::move(*vertexBuffer);
            created.indices = std::move(*indexBuffer);
            if (animated) {
                auto skin = m_device.CreateBuffer({std::uint64_t{vertices} * sizeof(ModelSkinVertex), RHI::BufferUsage::Vertex});
                if (!skin) {
                    Log::Error("géométrie des modèles : {}", skin.error());
                    return false;
                }
                created.skin = std::move(*skin);
            } else if (m_meshlets) {
                const std::uint32_t pageMeshlets = std::max(meshletCount, PageMeshlets);
                const std::uint32_t pageWords = std::max(wordCount, PageMeshletWords);
                auto meshletBuffer = m_device.CreateBuffer({std::uint64_t{pageMeshlets} * sizeof(GpuMeshlet), RHI::BufferUsage::Storage});
                auto dataBuffer = m_device.CreateBuffer({std::uint64_t{pageWords} * sizeof(std::uint32_t), RHI::BufferUsage::Storage});
                if (!meshletBuffer || !dataBuffer) {
                    Log::Error("paquets des modèles : {}", !meshletBuffer ? meshletBuffer.error() : dataBuffer.error());
                    return false;
                }
                created.meshlets = std::move(*meshletBuffer);
                created.meshletData = std::move(*dataBuffer);
                created.meshletRanges = RangeAllocator(pageMeshlets);
                created.meshletDataRanges = RangeAllocator(pageWords);
            }
            created.vertexRanges = RangeAllocator(vertices);
            created.indexRanges = RangeAllocator(indices);
            page = static_cast<std::uint32_t>(m_pages.size());
            m_pages.push_back(std::move(created));
        }
        GeometryPage& target = m_pages[*page];
        resources.page = *page;
        resources.firstVertex = *target.vertexRanges.Allocate(vertexCount);
        resources.vertexCount = vertexCount;
        resources.firstIndex = *target.indexRanges.Allocate(indexCount);
        resources.indexCount = indexCount;
        if (meshlets) {
            resources.firstMeshlet = *target.meshletRanges.Allocate(meshletCount);
            resources.meshletCount = meshletCount;
            resources.firstMeshletWord = *target.meshletDataRanges.Allocate(wordCount);
            resources.meshletWordCount = wordCount;
        }
        // Places neuves : aucune image soumise ne les lit (une place n'est rendue qu'après le GPU, Retire), les copies
        // n'attendent pas la fin des images en vol.
        bool sent = m_device.WriteBuffer(*target.vertices, std::uint64_t{resources.firstVertex} * sizeof(ModelVertex),
                                         data.vertices.data(), data.vertices.size() * sizeof(ModelVertex), false)
                 && m_device.WriteBuffer(*target.indices, std::uint64_t{resources.firstIndex} * sizeof(std::uint32_t),
                                         data.indices.data(), data.indices.size() * sizeof(std::uint32_t), false);
        if (animated) {
            sent = sent && m_device.WriteBuffer(*target.skin, std::uint64_t{resources.firstVertex} * sizeof(ModelSkinVertex),
                                                data.skinVertices.data(), data.skinVertices.size() * sizeof(ModelSkinVertex), false);
        }
        if (meshlets) {
            std::vector<GpuMeshlet> gpuMeshlets;
            std::vector<std::uint32_t> words;
            BuildGpuMeshlets(data, resources.firstVertex, resources.firstMeshletWord, gpuMeshlets, words);
            sent = sent
                && m_device.WriteBuffer(*target.meshlets, std::uint64_t{resources.firstMeshlet} * sizeof(GpuMeshlet), gpuMeshlets.data(),
                                        gpuMeshlets.size() * sizeof(GpuMeshlet), false)
                && m_device.WriteBuffer(*target.meshletData, std::uint64_t{resources.firstMeshletWord} * sizeof(std::uint32_t),
                                        words.data(), words.size() * sizeof(std::uint32_t), false);
        }
        return sent;
    }

    // Sommets, indices, images et matériaux envoyés au GPU. Une image refusée par le GPU (ou plus de case libre) laisse
    // son matériau blanc.
    std::expected<GpuModel, std::string> ModelCache::Upload(const ModelData& data, std::string_view name,
                                                            const RHI::StagingBuffer* staging,
                                                            std::span<const std::uint64_t> imageOffsets,
                                                            std::span<const std::uint32_t> imageLevels,
                                                            std::span<const std::uint8_t> imageCompressed) {
        GpuModel model;
        model.resources = GpuModelResources(*this);
        GpuModelResources& resources = model.resources;
        // Échec : des copies vers ses places et ses images sont peut-être déjà enregistrées.
        const auto fail = [&](std::string message) -> std::unexpected<std::string> {
            Retire(std::move(model));
            return std::unexpected(std::move(message));
        };
        if (!PlaceGeometry(data, resources)) {
            return fail("envoi des sommets au GPU");
        }
        model.animated = data.IsAnimated();
        model.covers = data.covers;
        if (model.animated) {
            model.skeleton = data.skeleton;
        }
        if (model.animated && !data.morphs.IsEmpty()) {
            const ModelMorphs& morphs = data.morphs;
            static_assert(sizeof(ModelMorphDelta) == 32, "ModelMorphDelta doit correspondre à shaders/Morph.slang");
            const std::uint64_t offsetBytes = morphs.offsets.size() * sizeof(std::uint32_t);
            const std::uint64_t deltaBytes = morphs.deltas.size() * sizeof(ModelMorphDelta);
            auto buffer = m_device.CreateBuffer({offsetBytes + std::max<std::uint64_t>(deltaBytes, sizeof(ModelMorphDelta)),
                                                 RHI::BufferUsage::Storage});
            if (!buffer) {
                return fail("formes du modèle : " + buffer.error());
            }
            model.morphs = std::move(*buffer);
            model.morphNames = morphs.names;
            model.morphDefaults = morphs.defaults;
            model.morphDeltaWord = static_cast<std::uint32_t>(morphs.offsets.size());
            if (!m_device.WriteBuffer(*model.morphs, 0, morphs.offsets.data(), offsetBytes, false)
                || (deltaBytes > 0 && !m_device.WriteBuffer(*model.morphs, offsetBytes, morphs.deltas.data(), deltaBytes, false))) {
                return fail("envoi des formes au GPU");
            }
        }

        // Couleurs (couleur de base, émissive) en sRGB, ramenées en linéaire à la lecture ; données (métal-rugosité,
        // normales, occlusion) lues telles quelles. Une image servant aux deux est envoyée deux fois.
        std::vector<bool> colorImages(data.images.size(), false);
        std::vector<bool> dataImages(data.images.size(), false);
        const auto mark = [](std::vector<bool>& used, int index) {
            if (index >= 0 && static_cast<std::size_t>(index) < used.size()) {
                used[static_cast<std::size_t>(index)] = true;
            }
        };
        for (const ModelMaterial& source : data.materials) {
            mark(colorImages, source.baseColorImage);
            mark(colorImages, source.emissiveImage);
            mark(dataImages, source.metallicRoughnessImage);
            mark(dataImages, source.normalImage);
            mark(dataImages, source.occlusionImage);
            mark(dataImages, source.layerMaskImage);
            for (const ModelMaterialLayer& layer : source.layers | std::views::take(m_layerLimit)) {
                mark(colorImages, layer.colorImage);
                mark(dataImages, layer.dataImage);
            }
        }
        // Images communes (couches) : hors des cases du modèle, une texture pour tous les modèles qui les lisent.
        std::vector<const std::string*> sharedKeys(data.images.size(), nullptr);
        for (const ModelData::SharedImage& shared : data.sharedImages) {
            if (shared.image >= 0 && static_cast<std::size_t>(shared.image) < sharedKeys.size()) {
                sharedKeys[static_cast<std::size_t>(shared.image)] = &shared.key;
            }
        }
        std::uint32_t wanted = 0;
        for (std::size_t i = 0; i < data.images.size(); ++i) {
            if (!sharedKeys[i]) {
                wanted += static_cast<std::uint32_t>(colorImages[i]) + static_cast<std::uint32_t>(dataImages[i]);
            }
        }
        const std::optional<std::uint32_t> firstImage = m_imageSlots.Allocate(wanted);
        if (wanted > 0 && !firstImage) {
            Log::Warning("modèle {} : plus de {} images chargées, ses matériaux restent sans image", name, MaxImages);
        } else {
            resources.firstImage = firstImage.value_or(0);
            resources.imageCount = wanted;
        }
        // Case de la table des images envoyée pour cet indice de ModelData::images ; 0 (blanche) si aucune.
        std::vector<std::uint32_t> colorSlots(data.images.size(), 0);
        std::vector<std::uint32_t> dataSlots(data.images.size(), 0);
        const std::vector<float> maskedCutoffs = ModelLoader::GetMaskedCutoffs(data);
        const auto create = [&](std::size_t i, RHI::Format format) -> std::expected<std::unique_ptr<RHI::Texture>, std::string> {
            const ImageData& pixels = data.images[i];
            const RHI::Extent extent{static_cast<std::uint32_t>(pixels.size.x), static_cast<std::uint32_t>(pixels.size.y)};
            const std::uint64_t offset = i < imageOffsets.size() ? imageOffsets[i] : ModelLoader::NoImage;
            // Feuillage : mips qui gardent la couverture de l'alpha (sinon les feuilles s'évaporent de loin et le tronc
            // reste seul), calculés par le fil de lecture ou, sans mémoire d'envoi, ici.
            const bool masked = format == RHI::Format::RGBA8Srgb && maskedCutoffs[i] > 0.0f;
            std::expected<std::unique_ptr<RHI::Texture>, std::string> image;
            if (staging && offset != ModelLoader::NoImage && i < imageCompressed.size() && imageCompressed[i]) {
                // Blocs BC7 ou BC5 et tous leurs mips : 4 fois moins de mémoire vidéo et de lectures qu'en RGBA8.
                const RHI::Format compressed = imageCompressed[i] == ModelLoader::CompressedBC5 ? RHI::Format::BC5Unorm
                                             : format == RHI::Format::RGBA8Srgb               ? RHI::Format::BC7Srgb
                                                                                              : RHI::Format::BC7Unorm;
                image = m_device.CreateTextureLevels(compressed, extent, imageLevels[i], *staging, offset);
            } else if (staging && offset != ModelLoader::NoImage) {
                const std::uint32_t levels = masked && i < imageLevels.size() ? imageLevels[i] : 1;
                image = levels > 1 ? m_device.CreateTextureLevels(format, extent, levels, *staging, offset)
                                   : m_device.CreateTexture(format, extent, *staging, offset, true);
            } else if (masked) {
                std::uint32_t levels = 0;
                const std::vector<std::uint8_t> chain = BuildMipChain(pixels, maskedCutoffs[i], levels);
                image = levels > 1 ? m_device.CreateTextureLevels(format, extent, levels, chain)
                                   : m_device.CreateTexture(format, extent, pixels.rgba, true);
            } else {
                image = m_device.CreateTexture(format, extent, pixels.rgba, true);
            }
            return image;
        };
        const auto send = [&](std::size_t i, RHI::Format format) -> std::uint32_t {
            if (resources.imageCount == 0) {
                return 0;
            }
            auto image = create(i, format);
            if (!image) {
                Log::Warning("modèle {} : image {} : {}", name, i, image.error());
                return 0;
            }
            const std::uint32_t slot = resources.firstImage + static_cast<std::uint32_t>(resources.images.size());
            m_sceneGroup->SetTableTexture(ImageTableSlot, slot, **image, *m_sampler);
            resources.images.push_back(std::move(*image));
            return slot;
        };
        // Image commune : celle du GPU si un autre modèle l'a déjà envoyée (les pixels de celui-ci sont alors ignorés,
        // ou absents : image vide, ApplyLayeredMaterials), sinon envoyée et gardée sous sa clé.
        const auto share = [&](std::size_t i, RHI::Format format) -> std::uint32_t {
            const std::string& key = *sharedKeys[i];
            {
                const std::scoped_lock lock(m_sharedMutex);
                if (const auto found = m_sharedImages.find(key); found != m_sharedImages.end()) {
                    if (found->second.users++ == 0) {
                        --m_unusedImages;
                    }
                    resources.sharedImages.push_back(key);
                    return found->second.slot;
                }
            }
            if (data.images[i].size.x <= 0 || data.images[i].size.y <= 0) {
                Log::Warning("modèle {} : image commune absente du GPU, couche sans image", name);
                return 0;
            }
            const std::optional<std::uint32_t> slot = m_imageSlots.Allocate(1);
            if (!slot) {
                Log::Warning("modèle {} : plus de {} images chargées, couche sans image", name, MaxImages);
                return 0;
            }
            auto image = create(i, format);
            if (!image) {
                Log::Warning("modèle {} : image {} : {}", name, i, image.error());
                m_imageSlots.Free(*slot, 1);
                return 0;
            }
            m_sceneGroup->SetTableTexture(ImageTableSlot, *slot, **image, *m_sampler);
            {
                const std::scoped_lock lock(m_sharedMutex);
                m_sharedImages.emplace(key, SharedImage{std::move(*image), *slot, 1});
            }
            resources.sharedImages.push_back(key);
            return *slot;
        };
        for (std::size_t i = 0; i < data.images.size(); ++i) {
            if (sharedKeys[i]) {
                if (colorImages[i]) {
                    colorSlots[i] = share(i, RHI::Format::RGBA8Srgb);
                } else if (dataImages[i]) {
                    dataSlots[i] = share(i, RHI::Format::RGBA8Unorm);
                }
                continue;
            }
            if (colorImages[i]) {
                colorSlots[i] = send(i, RHI::Format::RGBA8Srgb);
            }
            if (dataImages[i]) {
                dataSlots[i] = send(i, RHI::Format::RGBA8Unorm);
            }
        }
        const auto slotFor = [](const std::vector<std::uint32_t>& slots, int index) -> std::uint32_t {
            return index >= 0 && static_cast<std::size_t>(index) < slots.size() ? slots[static_cast<std::size_t>(index)] : 0u;
        };

        const auto materialCount = static_cast<std::uint32_t>(data.materials.size());
        const std::optional<std::uint32_t> firstMaterial = m_materialSlots.Allocate(materialCount);
        if (materialCount > 0 && !firstMaterial) {
            Log::Warning("modèle {} : plus de {} matériaux chargés, il reste blanc", name, MaxMaterials);
        } else {
            resources.firstMaterial = firstMaterial.value_or(0);
            resources.materialCount = materialCount;
        }
        // Couches des matériaux multicouches, à la suite dans leur table.
        std::uint32_t wantedLayers = 0;
        for (const ModelMaterial& source : data.materials) {
            wantedLayers += static_cast<std::uint32_t>(std::min(source.layers.size(), m_layerLimit));
        }
        const std::optional<std::uint32_t> firstLayer = m_layerSlots.Allocate(wantedLayers);
        if (wantedLayers > 0 && !firstLayer) {
            Log::Warning("modèle {} : plus de {} couches chargées, ses matériaux restent sans couche", name, MaxLayers);
        } else {
            resources.firstLayer = firstLayer.value_or(0);
            resources.layerCount = wantedLayers;
        }
        std::vector<MaterialLayerData> layers;
        std::vector<MaterialData> table;
        for (std::uint32_t m = 0; m < data.materials.size(); ++m) {
            const ModelMaterial& source = data.materials[m];
            GpuMaterial material;
            material.baseColor = source.baseColor;
            // Émissif glTF : 1 vaut NitsPerGltfEmissive cd/m².
            constexpr float Emissive = Photometry::FromNits(Photometry::NitsPerGltfEmissive);
            material.emissive = {source.emissive.r * Emissive, source.emissive.g * Emissive, source.emissive.b * Emissive,
                                 source.emissive.a};
            material.metallic = source.metallic;
            material.roughness = source.roughness;
            material.alphaCutoff = source.alphaCutoff;
            material.doubleSided = source.doubleSided;
            material.blend = source.blend;
            // Verre : un matériau qui transmet, ou le transparent lisse d'un ancien modèle (sans Transmission).
            material.glass = source.transmission > 0.0f || (source.blend && source.roughness <= GlassRoughness);
            const std::array<std::uint32_t, 5> images{
                slotFor(colorSlots, source.baseColorImage), slotFor(colorSlots, source.emissiveImage),
                slotFor(dataSlots, source.metallicRoughnessImage), slotFor(dataSlots, source.normalImage),
                slotFor(dataSlots, source.occlusionImage)};
            material.normalScale = images[NormalImage] != 0 ? source.normalScale : 0.0f;
            material.occlusionStrength = images[OcclusionImage] != 0 ? source.occlusionStrength : 0.0f;
            const auto layerStart = static_cast<std::uint32_t>(layers.size());
            if (resources.layerCount > 0) {
                for (std::size_t l = 0; l < std::min(source.layers.size(), m_layerLimit); ++l) {
                    const ModelMaterialLayer& layer = source.layers[l];
                    const std::uint32_t dataImage = slotFor(dataSlots, layer.dataImage);
                    layers.push_back({{layer.tint.r, layer.tint.g, layer.tint.b, layer.opacity},
                                      layer.metallic,
                                      layer.roughness,
                                      layer.tiling,
                                      dataImage != 0 ? layer.normalScale : 0.0f,
                                      layer.sharpness,
                                      layer.heightInfluence,
                                      slotFor(colorSlots, layer.colorImage),
                                      dataImage,
                                      layer.maskChannel >= 0 && layer.maskChannel < 4 ? static_cast<std::uint32_t>(layer.maskChannel) : 4u,
                                      layer.rotation * 0.0174532925f,
                                      layer.detail ? 1u : 0u,
                                      0u});
                }
            }
            const auto layerCount = static_cast<std::uint32_t>(layers.size()) - layerStart;
            if (resources.materialCount > 0) {
                material.index = resources.firstMaterial + m;
                table.push_back({material.baseColor, material.emissive, material.metallic, material.roughness, material.normalScale,
                                 material.occlusionStrength, material.alphaCutoff, images, resources.firstLayer + layerStart,
                                 layerCount, slotFor(dataSlots, source.layerMaskImage),
                                 images[NormalImage] != 0 ? source.parallaxDepth : 0.0f, source.transmission, source.ior,
                                 GlassAbsorption(source)});
            }
            model.materials.push_back(material);
        }
        if (!table.empty() && !m_device.WriteBuffer(*m_materialTable, std::uint64_t{resources.firstMaterial} * sizeof(MaterialData),
                                                    table.data(), table.size() * sizeof(MaterialData), false)) {
            return fail("envoi des matériaux au GPU");
        }
        if (!layers.empty() && !m_device.WriteBuffer(*m_layerTable, std::uint64_t{resources.firstLayer} * sizeof(MaterialLayerData),
                                                     layers.data(), layers.size() * sizeof(MaterialLayerData), false)) {
            return fail("envoi des couches des matériaux au GPU");
        }
        model.primitives = data.primitives;
        model.shadowPrimitives = data.shadowPrimitives;
        model.lods = data.lods;
        std::vector<std::vector<ModelPrimitive>*> lists{&model.primitives, &model.shadowPrimitives};
        for (ModelLod& lod : model.lods) {
            lists.push_back(&lod.primitives);
            lists.push_back(&lod.shadowPrimitives);
        }
        for (std::vector<ModelPrimitive>* primitives : lists) {
            for (ModelPrimitive& primitive : *primitives) {
                primitive.firstIndex += resources.firstIndex;
                primitive.firstMeshlet += resources.firstMeshlet;
                if (resources.meshletCount == 0) {
                    primitive.meshletCount = 0; // pas de mesh shaders, ou modèle animé
                }
            }
        }
        model.clusters = data.clusters;
        model.bounds = data.bounds;
        if (m_rayTracing && !model.animated) {
            CreateBottomLevel(model, name);
        }
        model.loaded = true;
        return model;
    }

    // Structure du ray tracing d'un modèle fixe : les triangles qui portent une ombre (shadowPrimitives, sans les
    // transparents), lus dans sa page. Construite plus tard, à sa première apparition (RayTracingScene). Les modèles
    // animés n'en ont pas encore : il faudrait la refaire à chaque pose.
    void ModelCache::CreateBottomLevel(GpuModel& model, std::string_view name) {
        const GpuModelResources& resources = model.resources;
        const GeometryPage& page = m_pages[resources.page];
        std::vector<RHI::AccelerationGeometry> geometries;
        geometries.reserve(model.shadowPrimitives.size());
        for (const ModelPrimitive& primitive : model.shadowPrimitives) {
            if (primitive.indexCount == 0) {
                continue;
            }
            const bool masked = primitive.material < model.materials.size() && model.materials[primitive.material].alphaCutoff > 0.0f;
            geometries.push_back({.vertices = page.vertices.get(),
                                  .vertexOffset = std::uint64_t{resources.firstVertex} * sizeof(ModelVertex),
                                  .vertexStride = sizeof(ModelVertex),
                                  .vertexCount = resources.vertexCount,
                                  .indices = page.indices.get(),
                                  .indexOffset = std::uint64_t{primitive.firstIndex} * sizeof(std::uint32_t),
                                  .indexCount = primitive.indexCount,
                                  .opaque = !masked});
        }
        if (geometries.empty()) {
            return; // rien qui porte une ombre (verre seul)
        }
        auto structure = m_device.CreateBottomLevel(geometries);
        if (!structure) {
            Log::Warning("modèle {} : structure du ray tracing : {}", name, structure.error());
            return;
        }
        model.bottomLevel = std::move(*structure);
        WriteRayModel(model, name);
    }

    // Pièces du modèle pour les reflets en rayons : ses géométries dans l'ordre de sa structure (CreateBottomLevel), qui
    // donnent l'indice du triangle touché, puis ses primitives, qui donnent son matériau.
    void ModelCache::WriteRayModel(GpuModel& model, std::string_view name) {
        GpuModelResources& resources = model.resources;
        const GeometryPage& page = m_pages[resources.page];
        const std::uint64_t vertices = page.vertices->GetDeviceAddress();
        const std::uint64_t indices = page.indices->GetDeviceAddress();
        if (vertices == 0 || indices == 0) {
            return;
        }
        std::vector<RayPart> parts;
        for (const ModelPrimitive& primitive : model.shadowPrimitives) {
            if (primitive.indexCount > 0) {
                // Une géométrie ne mêle pas les matériaux à une et à deux faces (ShadowKind, Model.cpp) : le premier suffit.
                const bool singleSided = primitive.material < model.materials.size() && !model.materials[primitive.material].doubleSided;
                parts.push_back({primitive.firstIndex, singleSided ? 1u : 0u, 0, 0});
            }
        }
        const auto geometryCount = static_cast<std::uint32_t>(parts.size());
        for (const ModelPrimitive& primitive : model.primitives) {
            const std::uint32_t material = primitive.material < model.materials.size() ? model.materials[primitive.material].index : 0u;
            parts.push_back({primitive.firstIndex, primitive.indexCount, material, 0});
        }
        const std::optional<std::uint32_t> slot = m_rayModelSlots.Allocate(1);
        const std::optional<std::uint32_t> first = m_rayPartSlots.Allocate(static_cast<std::uint32_t>(parts.size()));
        if (!slot || !first) {
            if (slot) {
                m_rayModelSlots.Free(*slot, 1);
            }
            if (first) {
                m_rayPartSlots.Free(*first, static_cast<std::uint32_t>(parts.size()));
            }
            Log::Warning("modèle {} : tables des reflets en rayons pleines, ses reflets restent gris", name);
            return;
        }
        const std::uint64_t firstVertex = vertices + std::uint64_t{resources.firstVertex} * sizeof(ModelVertex);
        const RayModelData data{{static_cast<std::uint32_t>(firstVertex), static_cast<std::uint32_t>(firstVertex >> 32)},
                                {static_cast<std::uint32_t>(indices), static_cast<std::uint32_t>(indices >> 32)},
                                *first,
                                *first + geometryCount,
                                static_cast<std::uint32_t>(model.primitives.size()),
                                0};
        if (!m_device.WriteBuffer(*m_rayPartTable, std::uint64_t{*first} * sizeof(RayPart), parts.data(),
                                  parts.size() * sizeof(RayPart), false)
            || !m_device.WriteBuffer(*m_rayModelTable, std::uint64_t{*slot} * sizeof(RayModelData), &data, sizeof(data), false)) {
            m_rayModelSlots.Free(*slot, 1);
            m_rayPartSlots.Free(*first, static_cast<std::uint32_t>(parts.size()));
            return;
        }
        resources.rayModel = *slot;
        resources.firstRayPart = *first;
        resources.rayPartCount = static_cast<std::uint32_t>(parts.size());
    }

    void ModelCache::Update() {
        // Modèles dont les copies sont finies : visibles dès cette image ; l'ancienne version est détruite quand les
        // images en vol qui la dessinent sont finies.
        std::erase_if(m_installing, [this](Installing& installing) {
            if (!m_device.IsUploadReady(installing.ticket)) {
                return false;
            }
            GpuModel& model = *installing.target;
            const std::filesystem::file_time_type writeTime = model.writeTime;
            const std::chrono::steady_clock::time_point checked = model.checked;
            std::vector<std::filesystem::path> dependencies = std::move(model.dependencies);
            GpuModel old = std::exchange(model, std::move(installing.model));
            model.writeTime = writeTime;
            model.checked = checked;
            model.dependencies = std::move(dependencies);
            if (old.loaded) {
                Retire(std::move(old));
            }
            return true;
        });

        m_loader.TakeFinished(m_ready);
        ReleaseUnusedImages();
        if (m_ready.empty()) {
            return;
        }
        Install(m_ready.front());
        m_ready.erase(m_ready.begin()); // quelques modèles au plus
    }

    // Envoie ce qui a été lu, visible quand les copies sont finies (Update) ; en cas d'échec, l'ancienne version (s'il
    // y en a une) reste.
    void ModelCache::Install(ModelLoader::Result& result) {
        const auto found = m_models.find(result.key);
        if (found == m_models.end()) {
            return;
        }
        GpuModel& model = found->second;
        // Variante (matériaux d'un objet) : « chemin?matériaux », le nom reste celui du fichier.
        const std::string name = Platform::ToUtf8(Platform::PathFromUtf8(std::string_view(result.key).substr(0, result.key.find('?'))).filename());
        model.dependencies = std::move(result.dependencies);
        if (!result.data) {
            model.loading = false;
            Log::Error("modèle {}", result.data.error());
            return;
        }
        for (const std::string& warning : result.data->warnings) {
            Log::Warning("modèle {} : {}", name, warning);
        }
        // Places neuves (aucune image en vol ne les lit) : rien à attendre, même pour un rechargement.
        m_device.BeginAsyncUploads();
        auto uploaded = Upload(*result.data, name, result.staging.get(), result.imageOffsets, result.imageLevels,
                               result.imageCompressed);
        const std::uint64_t ticket = m_device.EndAsyncUploads();
        m_device.ReleaseStaging(std::move(result.staging));
        if (!uploaded) {
            model.loading = false;
            Log::Error("modèle {} : {}", name, uploaded.error());
            return;
        }
        uploaded->materialNames = std::move(result.materialNames);
        m_installing.push_back({&model, std::move(*uploaded), ticket});
    }

    std::expected<ModelCache::Generated, std::string> ModelCache::UploadGenerated(const ModelData& data,
                                                                                  std::string_view name) {
        m_device.BeginAsyncUploads();
        auto uploaded = Upload(data, name);
        const std::uint64_t ticket = m_device.EndAsyncUploads();
        if (!uploaded) {
            return std::unexpected(uploaded.error());
        }
        uploaded->loaded = true;
        return Generated{std::move(*uploaded), ticket};
    }

    const GpuModel* ModelCache::Find(const std::filesystem::path& path) {
        auto [found, created] = m_models.try_emplace(Platform::ToGenericUtf8(path.lexically_normal()));
        return Refresh(found->first, path, found->second, created);
    }

    void ModelCache::SetAssetsDirectory(const std::filesystem::path& directory) {
        if (directory != m_knownDirectory) {
            m_knownDirectory = directory;
            m_known.clear();
        }
    }

    void ModelCache::PreviewMaterial(const std::filesystem::path& file, std::string text) {
        const std::string key = MaterialPreviewKey(file);
        auto previews = m_previews ? std::make_shared<MaterialPreviews>(*m_previews) : std::make_shared<MaterialPreviews>();
        if (text.empty()) {
            previews->erase(key);
        } else {
            (*previews)[key] = std::move(text);
        }
        m_previews = previews->empty() ? nullptr : std::move(previews);
        // Relus à leur prochaine vérification (Refresh), tout de suite s'ils ne sont pas en lecture.
        for (auto& [name, model] : m_models) {
            if (std::ranges::any_of(model.dependencies, [&](const std::filesystem::path& p) { return MaterialPreviewKey(p) == key; })) {
                model.writeTime = {};
                model.checked = {};
            }
        }
    }

    const GpuModel* ModelCache::Find(const std::filesystem::path& assetsDirectory, std::string_view relativePath,
                                     std::string_view materials) {
        SetAssetsDirectory(assetsDirectory);
        auto known = m_known.find(relativePath);
        bool created = false;
        if (known == m_known.end()) {
            std::filesystem::path path = assetsDirectory / Platform::PathFromUtf8(relativePath);
            const auto [found, added] = m_models.try_emplace(Platform::ToGenericUtf8(path.lexically_normal()));
            created = added;
            known = m_known.emplace(std::string(relativePath), KnownPath{std::move(path), &found->first, &found->second, {}}).first;
        }
        KnownPath& entry = known->second;
        if (materials.empty()) {
            return Refresh(*entry.key, entry.path, *entry.model, created);
        }
        // Le modèle de base n'est pas demandé pour une variante : il ne l'est que si un objet le montre tel quel.
        // Variante pas encore arrivée : le modèle tel quel s'il est là (un matériau changé dans l'inspecteur ne fait
        // pas disparaître l'objet le temps de la lecture).
        const auto orBase = [&](const GpuModel* variant) { return variant ? variant : entry.model->loaded ? entry.model : nullptr; };
        for (const KnownVariant& variant : entry.variants) {
            if (variant.materials == materials) {
                return orBase(Refresh(*variant.key, entry.path, *variant.model, false, variant.materials));
            }
        }
        const auto [found, added] = m_models.try_emplace(*entry.key + '?' + std::string(materials));
        entry.variants.push_back({std::string(materials), &found->first, &found->second});
        return orBase(Refresh(found->first, entry.path, found->second, added, entry.variants.back().materials));
    }

    // Demande le modèle à sa création, puis le redemande si le fichier a changé (vérifié au plus une fois par
    // CheckInterval, et pas pendant une lecture : le changement est vu à la vérification suivante).
    const GpuModel* ModelCache::Refresh(const std::string& key, const std::filesystem::path& path, GpuModel& model, bool created,
                                        std::string_view materials) {
        const auto now = std::chrono::steady_clock::now();
        if (created || (!model.loading && now - model.checked >= CheckInterval)) {
            model.checked = now;
            std::error_code error;
            const std::filesystem::file_time_type writeTime = LatestWriteTime(path, model.dependencies, error);
            // Fichier absent : essayé une fois (pour le signaler), puis de nouveau quand il apparaît.
            if (created || (!error && writeTime != model.writeTime)) {
                model.writeTime = error ? std::filesystem::file_time_type{} : writeTime;
                model.loading = true;
                m_loader.Request(key, path, m_knownDirectory, m_previews, ParseObjectMaterials(materials));
            }
        }
        return model.loaded ? &model : nullptr;
    }
}
