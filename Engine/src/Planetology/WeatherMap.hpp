#pragma once

#include "Flux/Renderer/RHI/RHI.hpp"

#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>

namespace Flux {
    struct CloudsComponent;
}

namespace Flux::Planetology {
    // Cartes météo des planètes de l'image (shaders/WeatherMap.slang) : où le ciel est couvert ou dégagé à l'échelle de
    // la planète. Une carte n'est calculée que lorsqu'une planète apparaît ou que ses réglages changent, puis lue par
    // les nuages et leur ombre (CloudRegion dans Mesh.slang).
    // Mémoire vidéo : 16 Mo, pour quatre planètes. Chaque carte est un octaèdre déplié, sans pôles pincés.
    class FLUX_API WeatherMap {
        public:
        static constexpr std::uint32_t Size = 1024; // un texel : 1,5 km environ sur une planète de 600 km de rayon
        static constexpr std::uint32_t Layers = 4;  // planètes dessinées au plus dans une image (MaxPlanets)
        static constexpr std::uint32_t MaxCyclones = 16;

        static std::expected<std::unique_ptr<WeatherMap>, std::string> Create(RHI::Device& device);

        // Début d'une image : les étages que plus aucune planète ne demande pourront servir à d'autres.
        void Begin() { ++m_frame; }
        // Étage de la carte de ces nuages ; à calculer par Compute s'il n'y est pas déjà.
        std::uint32_t Use(const CloudsComponent& clouds);
        // Calcule les cartes demandées qui manquent, hors d'une passe et avant toute lecture de la texture.
        bool NeedsCompute() const;
        void Compute(RHI::CommandList& commands);

        // Les étages à la suite, de haut en bas.
        const RHI::Texture& GetTexture() const { return *m_texture; }
        const RHI::Sampler& GetSampler() const { return *m_sampler; }

        private:
        struct Settings
        {
            std::int32_t seed = 0;
            float scale = 1.0f;
            float wind = 1.0f;
            std::uint32_t cyclones = 0;
            bool operator==(const Settings&) const = default;
        };
        struct Layer
        {
            std::optional<Settings> settings;
            std::uint64_t used = 0; // dernière image qui l'a demandé
            bool computed = false;
        };

        WeatherMap() = default;

        std::unique_ptr<RHI::BindGroupLayout> m_layout;
        std::unique_ptr<RHI::Pipeline> m_pipeline;
        std::unique_ptr<RHI::Texture> m_texture;
        std::unique_ptr<RHI::Sampler> m_sampler;
        std::unique_ptr<RHI::BindGroup> m_group;
        std::array<Layer, Layers> m_layers{};
        std::uint64_t m_frame = 1;
        bool m_ready = false; // la texture peut être liée (contenu quelconque tant qu'aucune carte n'est demandée)
    };
}
