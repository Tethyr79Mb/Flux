#pragma once

#include "Flux/Animation/Animation.hpp"
#include "Flux/Export.hpp"
#include "Flux/Assets/Model.hpp"
#include "Flux/Math/Box3.hpp"
#include "Flux/Math/Color.hpp"
#include "Renderer/ModelLoader.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"
#include "Renderer/RangeAllocator.hpp"

#include <chrono>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Flux {
    // Rugosité au-dessous de laquelle le transparent d'un modèle sans Transmission (alphaMode BLEND) est un verre ; plus
    // rugueux, il diffuse (fumée, plastique dépoli).
    inline constexpr float GlassRoughness = 0.2f;

    // Ce que le GPU sait d'un matériau est dans la table des matériaux (MaterialData dans shaders/Mesh.slang, case
    // `index`) ; le CPU garde de quoi choisir le pipeline et la passe.
    struct GpuMaterial
    {
        Math::LinearColor baseColor{1.0f, 1.0f, 1.0f, 1.0f};
        Math::LinearColor emissive{0.0f, 0.0f, 0.0f, 1.0f}; // multiplie l'image émissive
        float metallic = 1.0f;          // multiplie le canal bleu de l'image métal-rugosité
        float roughness = 1.0f;         // multiplie son canal vert
        float normalScale = 0.0f;       // 0 : pas de carte de normales
        float occlusionStrength = 0.0f; // 0 : pas d'image d'occlusion
        float alphaCutoff = 0.0f;
        bool doubleSided = false;
        bool blend = false; // transparent : dessiné dans la passe triée
        bool glass = false; // verre : sa lumière transmise teinte le fond (Mesh.slang, fragmentGlass)
        std::uint32_t index = 0; // dans la table des matériaux (0 : blanc, sans image)
    };

    class ModelCache;

    // Places d'un modèle dans les tables partagées de ModelCache (sommets et indices d'une page de géométrie, cases
    // de la table des images, de la table des matériaux), et ses images. Rendues à sa destruction : le GPU ne doit
    // plus dessiner le modèle (un modèle remplacé passe par RHI::Device::Retire).
    class FLUX_API GpuModelResources { // exportée pour les tests (modèles faits à la main, VegetationGpuTests)
        public:
        GpuModelResources() = default;
        explicit GpuModelResources(ModelCache& owner) : m_owner(&owner) {}
        ~GpuModelResources() { Release(); }
        GpuModelResources(const GpuModelResources&) = delete;
        GpuModelResources& operator=(const GpuModelResources&) = delete;
        GpuModelResources(GpuModelResources&& other) noexcept { *this = std::move(other); }
        GpuModelResources& operator=(GpuModelResources&& other) noexcept;

        std::uint32_t page = 0;        // page de géométrie (ModelCache::GetPage)
        std::uint32_t firstVertex = 0; // dans les sommets de la page (et les os, page de modèles animés)
        std::uint32_t vertexCount = 0;
        std::uint32_t firstIndex = 0;  // dans les indices de la page
        std::uint32_t indexCount = 0;
        std::uint32_t firstImage = 0;  // cases de la table des images
        std::uint32_t imageCount = 0;
        std::uint32_t firstMaterial = 0; // cases de la table des matériaux
        std::uint32_t materialCount = 0;
        std::uint32_t firstLayer = 0; // cases de la table des couches (matériaux multicouches)
        std::uint32_t layerCount = 0;
        std::uint32_t firstMeshlet = 0;  // paquets dans la page (GeometryPage::meshlets), mesh shaders seulement
        std::uint32_t meshletCount = 0;
        std::uint32_t firstMeshletWord = 0; // leurs sommets et triangles (GeometryPage::meshletData)
        std::uint32_t meshletWordCount = 0;
        // Ray tracing, modèles fixes : sa case de la table des modèles touchés par les rayons (NoRayModel : aucune) et
        // ses cases de celle de leurs pièces (ModelCache::RayModelTableSlot, RayPartTableSlot).
        static constexpr std::uint32_t NoRayModel = 0xFFFFFFFFu;
        std::uint32_t rayModel = NoRayModel;
        std::uint32_t firstRayPart = 0;
        std::uint32_t rayPartCount = 0;
        std::vector<std::unique_ptr<RHI::Texture>> images;
        // Clés des images communes à plusieurs modèles qu'il lit (ModelData::sharedImages), gardées par ModelCache.
        std::vector<std::string> sharedImages;

        private:
        void Release();
        ModelCache* m_owner = nullptr;
    };

    // Modèle 3D envoyé au GPU (le cube du moteur, ou un fichier glTF), et de quoi voir si le fichier a changé. Ses
    // sommets et indices sont dans une page de géométrie partagée avec d'autres modèles : un seul appel indirect
    // dessine des modèles différents (MeshRenderer).
    struct GpuModel
    {
        GpuModelResources resources;
        ModelSkeleton skeleton; // gardé sur le CPU : les poses y sont calculées à chaque image
        std::vector<GpuMaterial> materials;
        // firstIndex : dans les indices de la page ; indices relatifs au premier sommet du modèle (resources.firstVertex).
        // firstMeshlet : dans les paquets de la page (meshletCount à 0 sans mesh shaders).
        std::vector<ModelPrimitive> primitives;
        std::vector<ModelPrimitive> shadowPrimitives; // ModelData::shadowPrimitives
        // ModelData::lods, plages dans la page comme ci-dessus : le niveau 0 est le modèle complet, le niveau n
        // lods[n - 1]. Le ray tracing ne connaît que le modèle complet.
        std::vector<ModelLod> lods;
        std::vector<Math::Box3f> clusters;            // ModelData::clusters ; vide : un seul bloc
        Math::Box3f bounds;
        std::string covers; // ModelData::covers : zones du corps cachées par ce vêtement
        bool animated = false; // page de modèles animés : os et poids (ModelSkinVertex) à côté des sommets
        // Formes (morph targets, ModelData::morphs) d'un modèle animé : noms et poids par défaut gardés sur le CPU, les
        // écarts sur le GPU (mots de 32 bits : offsets, puis les ModelMorphDelta à partir de morphDeltaWord), lus par
        // MorphTargets (shaders/Morph.slang). Sans forme : vides, pas de buffer.
        std::vector<std::string> morphNames;
        std::vector<float> morphDefaults;
        std::unique_ptr<RHI::Buffer> morphs;
        std::uint32_t morphDeltaWord = 0;
        // Ray tracing (RHI::Device::HasRayTracing), modèles fixes : structure de ses triangles qui portent une ombre,
        // construite par RayTracingScene à la première image où le modèle est dans la scène (bottomLevelBuilt).
        std::unique_ptr<RHI::AccelerationStructure> bottomLevel;
        mutable bool bottomLevelBuilt = false; // construction enregistrée : la structure peut entrer dans la scène
        bool loaded = false;
        bool loading = false; // fichier en lecture (ModelLoader) ; l'ancienne version, s'il y en a une, reste dessinée
        // Date la plus récente du fichier et de ceux lus avec lui (dependencies : matériaux multicouches).
        std::filesystem::file_time_type writeTime{};
        std::vector<std::filesystem::path> dependencies;
        std::vector<std::string> materialNames; // du fichier, dans son ordre (ModelLoader::Result::materialNames)
        std::chrono::steady_clock::time_point checked{};

        bool IsAnimated() const { return animated; }
        std::uint32_t GetLodCount() const { return static_cast<std::uint32_t>(lods.size()) + 1; }
        const std::vector<ModelPrimitive>& GetPrimitives(std::uint32_t lod) const {
            return lod == 0 ? primitives : lods[lod - 1].primitives;
        }
        const std::vector<ModelPrimitive>& GetShadowPrimitives(std::uint32_t lod) const {
            return lod == 0 ? shadowPrimitives : lods[lod - 1].shadowPrimitives;
        }
    };

    // Page de géométrie : sommets, indices (32 bits) et, pour les modèles animés, os et poids de plusieurs modèles,
    // chacun à sa place (GpuModelResources).
    struct GeometryPage
    {
        std::unique_ptr<RHI::Buffer> vertices; // ModelVertex
        std::unique_ptr<RHI::Buffer> indices;
        std::unique_ptr<RHI::Buffer> skin;     // ModelSkinVertex, une par sommet ; page de modèles animés seulement
        // Paquets des modèles fixes, lus par les mesh shaders (shaders/ModelMesh.slang ; pages fixes, GPU qui les a) :
        // GpuMeshlet, puis des mots de 32 bits, les sommets de chaque paquet (indices dans la page) et ses triangles
        // (trois octets par triangle, quatre par mot).
        std::unique_ptr<RHI::Buffer> meshlets;
        std::unique_ptr<RHI::Buffer> meshletData;
        RangeAllocator vertexRanges;
        RangeAllocator indexRanges;
        RangeAllocator meshletRanges;
        RangeAllocator meshletDataRanges;
        bool animated = false;
    };

    // Modèles des fichiers glTF (et le cube du moteur) sur le GPU : demandés au premier appel, lus sur un autre fil
    // (ModelLoader) puis envoyés au GPU par Update, relus de même si le fichier change. Partagés par tous les modèles : les pages de géométrie, la table des images et celle des matériaux
    // (groupe 2 des shaders de maillage, GetSceneGroup), lus par indice dans les shaders.
    class ModelCache {
        public:
        static std::expected<std::unique_ptr<ModelCache>, std::string> Create(RHI::Device& device);
        ~ModelCache();

        // Emplacements du groupe 0, où les tuiles de planète lisent les textures du sol (GroundTextures).
        static constexpr std::uint32_t GroundColorSlot = 5;
        static constexpr std::uint32_t GroundNormalSlot = 6;
        // Couches gardées par matériau sur la configuration minimum (GTX 1060) ; MaxMaterialLayers sur la recommandée.
        static constexpr std::size_t MaxMaterialLayersMinimum = 2;
        // Emplacements du groupe 2 (voir shaders/Mesh.slang).
        static constexpr std::uint32_t ImageTableSlot = 0;
        static constexpr std::uint32_t MaterialTableSlot = 1;
        static constexpr std::uint32_t LayerTableSlot = 2;
        // Ray tracing (reflets) : de quoi retrouver, au point touché par un rayon, les sommets et le matériau du
        // triangle (RayModelData et RayPart dans shaders/Mesh.slang).
        static constexpr std::uint32_t RayModelTableSlot = 3;
        static constexpr std::uint32_t RayPartTableSlot = 4;

        // Groupe 0 : textures du sol des planètes (GroundTextures) ; les modèles n'en lisent rien.
        const RHI::BindGroupLayout& GetGroundLayout() const { return *m_groundLayout; }
        // Groupe 0 sans textures du sol (images blanches).
        const RHI::BindGroup& GetWhiteGroup() const { return *m_whiteGroup; }
        // Groupe 2 : tables des images et des matériaux de tous les modèles.
        const RHI::BindGroupLayout& GetSceneLayout() const { return *m_sceneLayout; }
        const RHI::BindGroup& GetSceneGroup() const { return *m_sceneGroup; }
        const GpuModel& GetCube() const { return m_cube; }
        const GpuModel& GetSphere() const { return m_sphere; }
        const GeometryPage& GetPage(std::uint32_t page) const { return m_pages[page]; }
        std::uint32_t GetPageCount() const { return static_cast<std::uint32_t>(m_pages.size()); }
        // Paquets des modèles fixes envoyés au GPU (Device::HasMeshShaders) : primitives à meshletCount non nul.
        bool HasMeshlets() const { return m_meshlets; }

        // Envoie au GPU les modèles lus depuis l'image précédente (un par image : chacun enregistre les copies de ses
        // sommets et de ses images, faites par la file de transfert sans retarder les images), et rend visibles ceux
        // dont les copies sont finies. Une fois par image, avant Find.
        void Update();
        // Modèles demandés et pas encore visibles.
        std::size_t GetLoadingCount() const { return m_loader.GetPending() + m_ready.size() + m_installing.size(); }

        // Cases de la table des images pour des textures faites ailleurs (imposteurs des arbres) : `count` cases à la
        // suite, la première rendue, ou rien si la table est pleine. SetImage y range une texture (lue avec le
        // filtrage des modèles) ; FreeImages les rend, une fois que le GPU ne les lit plus.
        std::optional<std::uint32_t> AllocateImages(std::uint32_t count) { return m_imageSlots.Allocate(count); }
        void SetImage(std::uint32_t slot, const RHI::Texture& texture);
        void FreeImages(std::uint32_t first, std::uint32_t count) { m_imageSlots.Free(first, count); }

        // Modèle fait par le moteur (banc d'essai de l'érosion), envoyé par la file de transfert sans retarder les
        // images : à dessiner une fois GetDevice().IsUploadReady(ticket) vrai ; RetireGenerated le détruit quand le GPU
        // ne s'en sert plus.
        struct Generated
        {
            GpuModel model;
            std::uint64_t ticket = 0;
        };
        std::expected<Generated, std::string> UploadGenerated(const ModelData& data, std::string_view name);
        void RetireGenerated(GpuModel model) { Retire(std::move(model)); }
        RHI::Device& GetDevice() const { return m_device; }

        // Dossier des assets du projet, d'où partent les chemins des matériaux multicouches (ApplyLayeredMaterials).
        void SetAssetsDirectory(const std::filesystem::path& directory);
        // Aperçu de l'éditeur : `text` lu à la place du fichier (un .fluxmat ou la liste d'un modèle), vide : le
        // fichier de nouveau. Les modèles qui le lisent sont relus (en entier : glTF et images, environ une seconde
        // pour un vaisseau).
        void PreviewMaterial(const std::filesystem::path& file, std::string text);
        // Modèle du fichier, demandé au premier appel puis relu s'il change (vérifié une fois par seconde) ; nullptr
        // tant qu'il n'est pas arrivé, ou s'il est illisible (message dans la console).
        const GpuModel* Find(const std::filesystem::path& path);
        // Même chose par chemin relatif au dossier des assets, sans allocation une fois le modèle connu : appelée pour
        // chaque objet à chaque image. materials : ceux de l'objet (ModelComponent::materials) ; non vide, une variante
        // du modèle, lue et envoyée à part (géométrie copiée, images des couches partagées).
        const GpuModel* Find(const std::filesystem::path& assetsDirectory, std::string_view relativePath,
                             std::string_view materials = {});

        private:
        friend class GpuModelResources;
        explicit ModelCache(RHI::Device& device)
            : m_device(device), m_loader(device, [this](std::string_view key) { return IsImageShared(key); }) {}
        // staging, imageOffsets, imageLevels, imageCompressed : pixels des images (et mips du feuillage, ou blocs BC7)
        // déjà dans une mémoire d'envoi (ModelLoader::Result), sinon lus dans data.images.
        std::expected<GpuModel, std::string> Upload(const ModelData& data, std::string_view name,
                                                    const RHI::StagingBuffer* staging = nullptr,
                                                    std::span<const std::uint64_t> imageOffsets = {},
                                                    std::span<const std::uint32_t> imageLevels = {},
                                                    std::span<const std::uint8_t> imageCompressed = {});
        // Détruit le modèle quand le GPU ne s'en sert plus (rend ses places aux tables à ce moment-là).
        void Retire(GpuModel model);
        bool PlaceGeometry(const ModelData& data, GpuModelResources& resources);
        void CreateBottomLevel(GpuModel& model, std::string_view name);
        void WriteRayModel(GpuModel& model, std::string_view name);
        void Release(GpuModelResources& resources);
        // Image commune déjà sur le GPU (tout fil). La garder ensuite est l'affaire d'Upload : une image sans modèle
        // n'est détruite que lorsqu'aucun modèle n'est en lecture (ReleaseUnusedImages), donc pas entre la question du
        // fil de lecture et l'envoi.
        bool IsImageShared(std::string_view key) const;
        void ReleaseUnusedImages();
        void Install(ModelLoader::Result& result);
        const GpuModel* Refresh(const std::string& key, const std::filesystem::path& path, GpuModel& model, bool created,
                                std::string_view materials = {});

        struct StringHash
        {
            using is_transparent = void;
            std::size_t operator()(std::string_view text) const { return std::hash<std::string_view>{}(text); }
        };
        // Variante d'un modèle aux matériaux d'un objet ; clé dans m_models : chemin, « ? », materials.
        struct KnownVariant
        {
            std::string materials;
            const std::string* key;
            GpuModel* model;
        };
        struct KnownPath
        {
            std::filesystem::path path; // complet, pour relire le fichier
            const std::string* key;     // et le modèle, dans m_models (les éléments d'un unordered_map ne bougent pas)
            GpuModel* model;
            std::vector<KnownVariant> variants; // peu nombreuses : parcourues sans table
        };

        RHI::Device& m_device;
        bool m_meshlets = false;
        std::size_t m_layerLimit = MaxMaterialLayers;
        bool m_rayTracing = false;
        // Dans cet ordre : les groupes sont rendus avant leur layout, et les modèles (qui rendent leurs places aux
        // tables) avant les tables.
        std::unique_ptr<RHI::Sampler> m_sampler;
        std::unique_ptr<RHI::BindGroupLayout> m_groundLayout;
        std::unique_ptr<RHI::BindGroupLayout> m_sceneLayout;
        std::unique_ptr<RHI::Texture> m_whiteImage; // 1 x 1, case 0 de la table des images
        std::unique_ptr<RHI::Texture> m_whiteArray; // la même en tableau d'une couche : groupe blanc du sol
        std::unique_ptr<RHI::BindGroup> m_whiteGroup;
        std::unique_ptr<RHI::Buffer> m_materialTable; // MaterialData, une case par matériau
        std::unique_ptr<RHI::Buffer> m_layerTable;    // MaterialLayerData, une case par couche
        std::unique_ptr<RHI::Buffer> m_rayModelTable; // RayModelData, une case par modèle dans le ray tracing
        std::unique_ptr<RHI::Buffer> m_rayPartTable;  // RayPart : géométries de sa structure, puis ses primitives
        std::unique_ptr<RHI::BindGroup> m_sceneGroup;
        RangeAllocator m_imageSlots;
        RangeAllocator m_materialSlots;
        RangeAllocator m_layerSlots;
        RangeAllocator m_rayModelSlots;
        RangeAllocator m_rayPartSlots;
        std::vector<GeometryPage> m_pages;
        // Images communes à plusieurs modèles (couches des matériaux de la bibliothèque), par clé : une texture et une
        // case de la table des images pour tous. Avant les modèles : ils les rendent en disparaissant.
        struct SharedImage
        {
            std::unique_ptr<RHI::Texture> texture;
            std::uint32_t slot = 0;
            std::uint32_t users = 0; // modèles qui la lisent ; 0 : détruite par ReleaseUnusedImages
        };
        mutable std::mutex m_sharedMutex; // les fils de lecture demandent les clés (IsImageShared)
        std::unordered_map<std::string, SharedImage, StringHash, std::equal_to<>> m_sharedImages;
        std::size_t m_unusedImages = 0; // images à 0 lecteur dans m_sharedImages
        GpuModel m_cube;
        GpuModel m_sphere;
        // Par chemin (UTF-8, normalisé) ; les échecs aussi, pour ne pas relire à chaque image.
        std::unordered_map<std::string, GpuModel> m_models;
        // Chemins relatifs déjà vus, pour le dossier m_knownDirectory.
        std::filesystem::path m_knownDirectory;
        std::unordered_map<std::string, KnownPath, StringHash, std::equal_to<>> m_known;
        std::vector<ModelLoader::Result> m_ready; // lus, en attente d'envoi (Update)
        // Aperçus de l'éditeur (PreviewMaterial) ; remplacés à chaque changement, jamais modifiés : un fil de lecture
        // garde sans verrou la version de sa demande.
        std::shared_ptr<const MaterialPreviews> m_previews;
        // Envoyés, visibles quand leurs copies sont finies (RHI::Device::IsUploadReady) ; l'ancienne version reste
        // dessinée jusque-là.
        struct Installing
        {
            GpuModel* target; // dans m_models
            GpuModel model;
            std::uint64_t ticket = 0;
        };
        std::vector<Installing> m_installing;
        ModelLoader m_loader; // en dernier : ses fils s'arrêtent avant que le reste disparaisse
    };
}
