#pragma once

#include "Flux/Math/Color.hpp"
#include "Flux/Math/Quaternion.hpp"
#include "Flux/Math/Vector3.hpp"
#include "Flux/Planetology/OceanWaves.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"
#include "Flux/Scene/Components/Core.hpp"
#include "Planetology/OceanWavesGpu.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>

namespace Flux {
    struct PlanetComponent;
}

namespace Flux::Planetology {
    // La mer la plus proche de la caméra : ses vagues (OceanWavesGpu), posées sur le plan tangent qui suit la caméra
    // (OceanWavePlane), et ce que l'eau voile quand la caméra est dessous. Une seule mer à la fois. Le dessin de l'eau,
    // sur les tuiles des planètes, reste dans MeshRenderer (DrawOcean, shaders/Ocean.slang).
    // Chaque image : Begin, Offer et SetSeen pour chaque planète qui a une mer, Prepare, puis Simulate si NeedsStep.
    class OceanSurface {
        public:
        // Les vagues soulèvent les sommets de l'eau jusqu'à DisplacementRange de la caméra (m), puis s'effacent au pixel
        // (normales, écume) jusqu'à NormalRange : au-delà, plus fines qu'un pixel, elles ne font que rendre le reflet du
        // soleil plus large (rugosité).
        static constexpr float DisplacementRange = 4000.0f;
        static constexpr float NormalRange = 20000.0f;

        // cascades : 3, ou 2 sur la configuration minimum (sans les vaguelettes de moins d'un mètre, rendues par la
        // rugosité).
        static std::expected<std::unique_ptr<OceanSurface>, std::string> Create(RHI::Device& device, std::uint32_t cascades);

        // Textures des vagues, liées une fois pour toutes : un emplacement par cascade, à partir de chacun des deux.
        void BindTextures(RHI::BindGroup& group, std::uint32_t firstDisplacement, std::uint32_t firstSlopes) const;

        void Begin() { m_nearest = {}; }
        // Mer d'une planète (center : relatif à la caméra ; index : sa place dans les planètes de l'image), retenue si sa
        // surface est la plus proche de la caméra, au-dessus ou au-dessous.
        void Offer(Entity entity, const PlanetComponent& planet, const Math::Vector3d& center, const Math::Quaternionf& rotation,
                   double seaRadius, int index);
        // Une tuile de cette mer est dans le champ à moins de NormalRange, seule portée où les shaders lisent les vagues.
        // Sans effet si une autre mer est retenue.
        void SetSeen(Entity entity, bool seen);
        // Ce que les vagues soulèvent au plus au-dessus de cette mer (m), d'après l'image d'avant ; 0 pour les autres mers.
        float GetWaveMargin(Entity entity) const { return entity == m_wavePlanet ? m_waveMargin : 0.0f; }
        // Cette mer est retenue, et la caméra assez près d'elle pour qu'une vague la couvre ou la découvre : Prepare a
        // alors besoin de SetGround.
        bool IsAmongWaves(Entity entity) const { return entity == m_nearest.entity && m_nearest.height < GetWaveMargin(entity); }
        // Sous la caméra : profondeur de l'eau au repos (m, les vagues meurent sur les hauts-fonds) et écart des sommets
        // qui dessinent sa surface (m).
        void SetGround(float waterDepth, float spacing);
        // ambient : lumière ambiante du ciel.
        void Prepare(float ambient);

        // Faux : aucun océan dans la scène, ou aucune eau de cette mer dans le champ assez près pour que les shaders
        // lisent les vagues (caméra trop haute, regard loin de la mer).
        bool HasWaves() const { return m_planetIndex >= 0 && m_seen; }
        // Simulate a encore à faire : vagues à calculer, ou textures à rendre lisibles une première fois.
        bool NeedsStep() const { return HasWaves() || !m_waves->IsReady(); }
        // Hors de toute passe, avant la passe principale.
        void Simulate(RHI::CommandList& commands);

        // La caméra est sous la surface de la mer retenue, vagues comprises.
        bool IsUnderwater() const { return m_underwater; }
        // Profondeur de la caméra sous elle (m), 0 au-dessus.
        float GetCameraDepth() const { return m_underwater ? m_underwaterFrame[0][3] : 0.0f; }
        // La surface passe tout près de la caméra : trop près pour décider pour toute l'image. Elle se dessine des deux
        // côtés, et chaque pixel suit ce qu'il voit : l'eau devant un point sous la mer, l'air devant les autres.
        bool IsCrossing() const { return m_crossing; }
        const std::array<std::array<float, 4>, 5>& GetWaveFrame() const { return m_waveFrame; }             // FrameData::waveOrigin à waveOffsets
        const std::array<std::array<float, 4>, 3>& GetUnderwaterFrame() const { return m_underwaterFrame; } // FrameData::waterUp à waterColor

        private:
        OceanSurface() = default;
        void PrepareWaves();
        void PrepareUnderwater(float ambient);
        // IsCrossing à moins de cette hauteur de la surface (m) : l'écart entre la hauteur calculée et l'eau dessinée, plus
        // grand au large où ses sommets sont plus écartés, et le plan proche de la caméra.
        static float GetCrossingRange(float spacing) { return std::min(0.4f + 0.05f * spacing, 1.0f); }

        // La mer la plus proche de cette image, et ce qu'il en faut.
        struct Sea
        {
            Entity entity = NullEntity;
            double height = 0.0;   // m de la caméra au-dessus de la mer
            Math::Vector3d camera; // caméra dans le repère de la planète
            Math::Vector3d center; // centre de la planète, relatif à la caméra
            Math::Quaternionf rotation;
            double radius = 0.0;   // rayon de la mer (m)
            int index = -1;
            OceanWaveSettings settings;
            float clarity = 0.0f;           // m (PlanetComponent::waterClarity)
            Math::LinearColor tint, color;  // waterTint, waterColor
            bool seen = false;
            float waterDepth = 0.0f, spacing = 0.0f; // SetGround
        };

        std::unique_ptr<OceanWavesGpu> m_waves;
        std::unique_ptr<RHI::Sampler> m_sampler;
        OceanWavePlane m_plane;
        Entity m_wavePlanet = NullEntity; // planète du plan (un changement le repose)
        Sea m_nearest;
        int m_planetIndex = -1;           // Sea::index, -1 : pas de vagues à cette image
        bool m_seen = false;              // les shaders liront les vagues à cette image (Simulate utile)
        float m_waveMargin = 0.0f;        // m
        std::chrono::steady_clock::time_point m_start = std::chrono::steady_clock::now();
        double m_time = 0.0;              // s depuis m_start, pour cette image (Prepare)
        double m_simulated = -1.0;        // idem, à la dernière simulation
        std::array<std::array<float, 4>, 5> m_waveFrame{};
        std::array<std::array<float, 4>, 3> m_underwaterFrame{};
        bool m_underwater = false;
        bool m_crossing = false;
    };
}
