#pragma once

#include "Flux/Planetology/TileErosion.hpp"
#include "Flux/Scene/Components/Core.hpp"
#include "Flux/Scene/Components/Planet.hpp"
#include "Renderer/ModelCache.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <thread>
#include <unordered_map>

namespace Flux::Planetology {
    // Banc d'essai de l'érosion par tuile (ErosionTestComponent) : la surface de chaque entité est calculée dans un fil à
    // part (une à plusieurs secondes), puis envoyée au GPU comme un modèle fixe (une primitive et un bloc par tuile,
    // écartés à part hors du champ), dessiné et ombré par MeshRenderer comme les autres. Un réglage changé pendant un
    // calcul attend sa fin : seul le dernier réglage est recalculé. Rien par image une fois le modèle prêt.
    class ErosionTestRenderer {
        public:
        struct TextureJob
        {
            float rockAngle = 0.0f;
            float rockBlend = 0.0f;
            float textureSize = 0.0f;
            std::filesystem::path assets;
        };

        explicit ErosionTestRenderer(ModelCache& models) : m_models(models) {}
        ~ErosionTestRenderer();

        ErosionTestRenderer(const ErosionTestRenderer&) = delete;
        ErosionTestRenderer& operator=(const ErosionTestRenderer&) = delete;

        // Modèle de la surface de l'entité (le dernier prêt, pendant le calcul du suivant) ; nullptr avant le premier.
        // assetsDirectory : d'où lire les textures du sol (vide : couleur unie).
        const GpuModel* Find(entt::entity entity, const ErosionTestComponent& component,
                             const std::filesystem::path& assetsDirectory);
        // Une fois par image, après les Find : détruit les surfaces des entités qui n'en ont plus demandé.
        void EndFrame();

        private:
        struct Key
        {
            TileErosionSettings settings;
            TileErosionView view = TileErosionView::Tiles;
            bool showTiles = false;
            Math::LinearColor color;
            float roughness = 0.0f;
            bool textured = false;
            float rockAngle = 0.0f;
            float rockBlend = 0.0f;
            float textureSize = 0.0f;
            std::filesystem::path assets; // dossier des assets (textures du sol)

            bool operator==(const Key&) const = default;
        };

        struct Job
        {
            Key key;
            ModelData data;
            double seconds = 0.0;
            std::atomic<bool> done = false;
        };

        struct Surface
        {
            Key key;          // dernier réglage demandé
            bool computed = false;
            std::unique_ptr<Job> job;
            std::jthread worker;
            GpuModel model;
            bool hasModel = false;
            std::unique_ptr<GpuModel> uploading;
            std::uint64_t ticket = 0;
            bool seen = false;
        };

        ModelCache& m_models;
        std::unordered_map<entt::entity, Surface> m_surfaces;

        static Key MakeKey(const ErosionTestComponent& component, const std::filesystem::path& assetsDirectory);
        static void Compute(Job& job);
        void Start(Surface& surface);
    };
}
