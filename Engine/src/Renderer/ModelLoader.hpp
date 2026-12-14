#pragma once

#include "Flux/Assets/LayeredMaterial.hpp"
#include "Flux/Assets/Model.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <expected>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Flux {
    // Fichiers de modèles lus sur des fils à part (LoadModelFile : glTF, décodage des images, rangement pour le rendu),
    // le plus long d'un chargement, puis pixels des images copiés dans une mémoire d'envoi : le fil de l'image n'a plus
    // qu'à enregistrer les copies vers le GPU (ModelCache).
    class ModelLoader {
        public:
        struct Result
        {
            std::string key; // celui de la demande
            std::expected<ModelData, std::string> data;
            // Pixels des images à la suite (data->images[i].rgba alors vidé), à imageOffsets[i] ; NoImage : image
            // restée dans rgba (vide ou taille fausse). staging nul : toutes restées dans rgba (mémoire refusée).
            std::unique_ptr<RHI::StagingBuffer> staging;
            std::vector<std::uint64_t> imageOffsets;
            // Niveaux de mip rangés à imageOffsets[i] avec l'image (BuildMipChain : feuillage ; tous si compressée) ;
            // 1 : niveau 0 seul, le GPU calcule les autres.
            std::vector<std::uint32_t> imageLevels;
            // Image rangée compressée avec ses mips (TextureCache) : CompressedBC7 (BC7Srgb ou BC7Unorm selon l'usage),
            // CompressedBC5 (BC5Unorm, carte de normales seule) ; 0 : RGBA8.
            std::vector<std::uint8_t> imageCompressed;
            // Fichiers lus en plus du modèle (matériaux multicouches, ApplyLayeredMaterials) : relu si l'un change.
            std::vector<std::filesystem::path> dependencies;
            // Noms des matériaux du fichier, avant que les identiques soient réunis (inspecteur de l'éditeur).
            std::vector<std::string> materialNames;
        };
        static constexpr std::uint64_t NoImage = UINT64_MAX;
        static constexpr std::uint8_t CompressedBC7 = 1;
        static constexpr std::uint8_t CompressedBC5 = 2;

        // Seuil d'alpha de chaque image de data.images servant de couleur de base à un matériau à seuil (feuillage), 0
        // pour les autres : leurs mips sont calculés par BuildMipChain pour garder la couverture.
        static std::vector<float> GetMaskedCutoffs(const ModelData& data);
        // Ce que les matériaux lisent dans chaque image de data.images : couleur (sRGB), carte de normales du modèle,
        // autres données (métal-rugosité, occlusion, masques, données des couches).
        struct ImageUse
        {
            bool color = false;
            bool normal = false;
            bool data = false;
        };
        static std::vector<ImageUse> GetImageUses(const ModelData& data);

        // device : de quoi créer les mémoires d'envoi, depuis les fils de lecture (doit vivre plus longtemps).
        // isShared : images de couches que le GPU a déjà (ApplyLayeredMaterials), appelée depuis les fils.
        ModelLoader(RHI::Device& device, SharedImageQuery isShared);
        ~ModelLoader() = default; // les fils finissent le fichier en cours, puis s'arrêtent
        ModelLoader(const ModelLoader&) = delete;
        ModelLoader& operator=(const ModelLoader&) = delete;

        // Lire `path` et ses matériaux multicouches (chemins relatifs à `assetsDirectory`) ; `key` revient avec le
        // résultat.
        // previews : aperçus de l'éditeur (ApplyLayeredMaterials), partagés en lecture seule avec le fil.
        // overrides : matériaux de l'objet (ModelComponent::materials), par-dessus la liste du modèle.
        void Request(std::string key, std::filesystem::path path, std::filesystem::path assetsDirectory,
                     std::shared_ptr<const MaterialPreviews> previews = nullptr, MaterialList overrides = {});
        // Ajoute à `results` les fichiers lus depuis le dernier appel ; sans allocation s'il n'y en a pas.
        void TakeFinished(std::vector<Result>& results);
        // Demandés et pas encore rendus par TakeFinished.
        std::size_t GetPending() const;

        private:
        struct Job
        {
            std::string key;
            std::filesystem::path path;
            std::filesystem::path assetsDirectory;
            std::shared_ptr<const MaterialPreviews> previews;
            MaterialList overrides;
        };

        void Run(std::stop_token stop);
        // Range les pixels des images dans une mémoire d'envoi (Result::staging) ; compress : en BC7, par le cache.
        void Stage(Result& result, bool compress);

        RHI::Device& m_device;
        SharedImageQuery m_isShared;
        std::filesystem::path m_cacheDirectory; // bin/Cache/Modeles ; vide sans formats BC : images en RGBA8
        mutable std::mutex m_mutex;
        std::condition_variable_any m_wake;
        std::deque<Job> m_queue;
        std::vector<Result> m_finished;
        std::size_t m_pending = 0;
        std::vector<std::jthread> m_threads; // en dernier : arrêtés et attendus avant le reste
    };
}
