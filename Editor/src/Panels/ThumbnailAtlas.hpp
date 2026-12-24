#pragma once

#include <Flux/Assets/Image.hpp>
#include <Flux/UI/DrawList.hpp>

#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <future>
#include <optional>
#include <string>
#include <unordered_map>

namespace Flux {
    class Renderer;
}

namespace FluxEditor {
    // Planche de vignettes de l'éditeur (Contenu, bibliothèque de matériaux) : 256 cases de 128 pixels dans une seule
    // image d'interface. Le moteur garde au plus 256 images d'interface (polices et images des interfaces comprises) :
    // une image par vignette les épuiserait.
    //
    // Une vignette d'image est réduite sur un autre fil (une à la fois), puis gardée sur le disque si cacheDirectory
    // est donné : relue telle quelle aux lancements suivants tant que l'image n'a pas changé. La planche est renvoyée
    // au GPU au plus quatre fois par seconde, et seulement quand une vignette est arrivée (Renderer::UpdateTexture
    // attend le GPU). Pleine, la vignette vue depuis le plus longtemps cède sa case.
    class ThumbnailAtlas {
        public:
        static constexpr int SlotSize = 128;
        static constexpr int AtlasSize = 2048;
        static constexpr int SlotsPerRow = AtlasSize / SlotSize;
        static constexpr int SlotCount = SlotsPerRow * SlotsPerRow;

        // Dossier où garder les vignettes réduites des images de sourceRoot (les assets), au même chemin relatif ;
        // vide : aucun, recalculées à chaque lancement. Une image hors de sourceRoot n'est pas gardée.
        void SetCacheDirectory(const std::filesystem::path& directory, const std::filesystem::path& sourceRoot) {
            m_cacheDirectory = directory;
            m_sourceRoot = sourceRoot.lexically_normal();
        }

        // Vignette de l'image source (PNG, JPEG, TGA, BMP), réduite à SlotSize au plus, proportions gardées. nullptr
        // tant qu'elle n'est pas prête : elle est alors demandée. Relue quand le fichier change. cache : la garder sur
        // le disque (pas pour une image déjà petite, vignette d'un matériau par exemple).
        const Flux::UI::TextureInfo* GetImage(const std::filesystem::path& source, bool cache = true);

        // Vignette d'un modèle (.glb, .gltf) : comme GetImage, mais une vignette absente du disque (ou plus ancienne
        // que le modèle) est à dessiner par ModelThumbnails, qui la prend par TakeRenderRequest et la rend par Deliver.
        const Flux::UI::TextureInfo* GetModel(const std::filesystem::path& source);
        // Vignette d'un matériau multicouche (.fluxmat) : une sphère qui le porte, dessinée de même. Refaite quand le
        // fichier du matériau change (pas quand seules ses images changent).
        const Flux::UI::TextureInfo* GetMaterial(const std::filesystem::path& source);

        enum class Kind : std::uint8_t { Image, Model, Material };

        // Une fois par image, sur le fil principal : range les vignettes finies, envoie la planche si elle a changé.
        void Update(Flux::Renderer& renderer);

        // Vignette à dessiner (modèle), la plus ancienne demande d'abord ; nullopt : rien à dessiner.
        struct RenderRequest
        {
            std::string key;
            std::filesystem::path source;
            std::filesystem::path cacheFile; // vide : pas de cache
            std::filesystem::file_time_type time{};
            Kind kind = Kind::Model; // Model ou Material
        };
        std::optional<RenderRequest> TakeRenderRequest();
        // L'image dessinée (réduite ici à SlotSize, gardée sur le disque) ; nullopt : dessin impossible (modèle
        // illisible), pas de nouvel essai avant que le fichier change.
        void Deliver(const RenderRequest& request, std::optional<Flux::ImageData> image);

        static bool IsImage(const std::filesystem::path& path); // .png, .jpg, .jpeg, .tga, .bmp

        // Réduction d'une image à `side` pixels au plus (moyenne des blocs en lumière linéaire, alpha prémultiplié :
        // les bords transparents ne noircissent pas) ; jamais agrandie. Publique pour les tests.
        static Flux::ImageData Shrink(const Flux::ImageData& image, int side);

        private:
        struct Slot
        {
            int index = -1;                           // case de la planche (-1 : pas encore prête)
            Flux::UI::TextureInfo info;               // id rempli à l'envoi de la planche
            std::filesystem::file_time_type time{};   // date de la source vue pour cette vignette
            std::uint64_t lastUsed = 0;               // m_frame du dernier GetImage
            std::chrono::steady_clock::time_point checked{}; // dernière lecture de la date de la source
            bool queued = false;                      // demandée, pas encore calculée
            bool failed = false;                      // source illisible : pas de nouvel essai avant qu'elle change
        };
        struct Job
        {
            std::string key;
            std::filesystem::path source;
            std::filesystem::path cacheFile; // vide : pas de cache
            std::filesystem::file_time_type time{};
            Kind kind = Kind::Image; // modèle ou matériau sans cache à jour : à dessiner (RenderRequest), pas à lire
        };
        struct Result
        {
            std::string key;
            std::filesystem::file_time_type time{};
            std::optional<Flux::ImageData> image{}; // vide : source illisible, ou modèle à dessiner
            bool render = false;                    // modèle ou matériau sans vignette sur le disque
            Job job{};                              // la demande, pour la passer à ModelThumbnails
        };

        static Result Compute(Job job);
        const Flux::UI::TextureInfo* Get(const std::filesystem::path& source, bool cache, Kind kind);
        void Store(const std::string& key, std::filesystem::file_time_type time, std::optional<Flux::ImageData> image);
        int TakeSlot(); // case libre, ou celle de la vignette vue depuis le plus longtemps
        void Place(Slot& slot, const Flux::ImageData& image);

        std::filesystem::path m_cacheDirectory;
        std::filesystem::path m_sourceRoot;
        std::unordered_map<std::string, Slot> m_slots; // par chemin de la source (UTF-8)
        std::deque<Job> m_queue;
        std::deque<RenderRequest> m_renderQueue;
        std::future<Result> m_job;
        Flux::ImageData m_pixels;                      // la planche, côté processeur
        std::optional<Flux::UI::TextureInfo> m_texture; // la planche, côté GPU (après le premier envoi)
        bool m_dirty = false;
        std::chrono::steady_clock::time_point m_lastUpload{};
        std::uint64_t m_frame = 0;
        int m_used = 0; // cases déjà données (avant de réutiliser les anciennes)
    };
}
