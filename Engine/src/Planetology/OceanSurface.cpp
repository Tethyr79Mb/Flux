#include "Planetology/OceanSurface.hpp"

#include "Flux/Scene/Components/Planet.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

namespace Flux::Planetology {
    namespace {
        std::array<float, 4> ToArray(const Math::Vector3f& v, float w) { return {v.x, v.y, v.z, w}; }
    }

    std::expected<std::unique_ptr<OceanSurface>, std::string> OceanSurface::Create(RHI::Device& device, std::uint32_t cascades) {
        std::unique_ptr<OceanSurface> surface(new OceanSurface());
        auto waves = OceanWavesGpu::Create(device, cascades);
        if (!waves) {
            return std::unexpected(waves.error());
        }
        surface->m_waves = std::move(*waves);
        auto sampler = device.CreateSampler({.address = RHI::AddressMode::Repeat, .anisotropy = 8.0f});
        if (!sampler) {
            return std::unexpected(sampler.error());
        }
        surface->m_sampler = std::move(*sampler);
        return surface;
    }

    void OceanSurface::BindTextures(RHI::BindGroup& group, std::uint32_t firstDisplacement, std::uint32_t firstSlopes) const {
        // Sans troisième cascade, la deuxième une seconde fois (non lue : FrameData::waveOffsets[1].z).
        for (std::uint32_t c = 0; c < OceanCascadeCount; ++c) {
            const std::uint32_t cascade = std::min(c, m_waves->GetCascadeCount() - 1);
            group.SetTexture(firstDisplacement + c, m_waves->GetDisplacement(cascade), *m_sampler);
            group.SetTexture(firstSlopes + c, m_waves->GetSlopes(cascade), *m_sampler);
        }
    }

    void OceanSurface::Offer(Entity entity, const PlanetComponent& planet, const Math::Vector3d& center,
                             const Math::Quaternionf& rotation, double seaRadius, int index) {
        const Math::Vector3d camera = rotation.Conjugate().Rotate(-center);
        const double height = std::abs(Math::Length(camera) - seaRadius);
        if (m_nearest.entity != NullEntity && height >= m_nearest.height) {
            return;
        }
        m_nearest = {.entity = entity, .height = height, .camera = camera, .center = center, .rotation = rotation,
                     .radius = seaRadius, .index = index,
                     .settings = {.windSpeed = std::clamp(planet.waveWind, 0.5f, 40.0f),
                                  .windDirection = planet.waveDirection,
                                  .fetch = std::clamp(planet.waveFetch, 1.0f, 2000.0f) * 1000.0f,
                                  .spread = std::clamp(planet.waveSpread, 0.2f, 4.0f),
                                  .choppiness = std::clamp(planet.waveChoppiness, 0.0f, 2.0f),
                                  .seed = std::bit_cast<std::uint32_t>(planet.seed)},
                     .clarity = planet.waterClarity, .tint = planet.waterTint, .color = planet.waterColor};
    }

    void OceanSurface::SetSeen(Entity entity, bool seen) {
        if (m_nearest.entity == entity) {
            m_nearest.seen = seen;
        }
    }

    void OceanSurface::SetGround(float waterDepth, float spacing) {
        m_nearest.waterDepth = waterDepth;
        m_nearest.spacing = spacing;
    }

    void OceanSurface::Prepare(float ambient) {
        m_time = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_start).count();
        PrepareWaves();
        PrepareUnderwater(ambient); // lit la hauteur des vagues
    }

    // Vagues de la mer retenue par Offer (la plus proche) : réglages envoyés s'ils ont changé, plan qui suit la
    // caméra, et ce que les shaders de l'eau en lisent (FrameData::waveOrigin et suivants).
    void OceanSurface::PrepareWaves() {
        m_planetIndex = -1;
        m_seen = false;
        m_waveFrame = {};
        m_waveFrame[0][3] = -1.0f;
        const Sea& wave = m_nearest;
        if (wave.entity == NullEntity || !m_waves->SetSettings(wave.settings)) {
            m_wavePlanet = NullEntity;
            m_waveMargin = 0.0f;
            return;
        }
        if (wave.entity != m_wavePlanet) {
            m_plane.Reset();
            m_wavePlanet = wave.entity;
        }
        m_plane.Follow(wave.camera, wave.radius);
        if (!m_plane.IsValid()) {
            return;
        }
        m_planetIndex = wave.index;
        m_seen = wave.seen;
        // Crêtes à 4 écarts types (bien plus haut que la hauteur significative), poussées sur le côté par les crêtes pointues.
        m_waveMargin = 4.0f * m_waves->GetHeightDeviation() * (1.0f + wave.settings.choppiness);
        // L'ancrage relatif à la caméra, calculé en double : quelques mètres sous elle au lieu de milliers de km.
        const Math::Vector3f origin(wave.center + wave.rotation.Rotate(m_plane.GetAnchor()));
        const Math::Vector3f east(wave.rotation.Rotate(m_plane.GetEast()));
        const Math::Vector3f north(wave.rotation.Rotate(m_plane.GetNorth()));
        m_waveFrame[0] = ToArray(origin, static_cast<float>(wave.index));
        m_waveFrame[1] = ToArray(east, DisplacementRange);
        m_waveFrame[2] = ToArray(north, NormalRange);
        // Place de l'ancrage dans chaque cascade, en fraction de sa longueur : le modulo en double garde le float précis.
        std::array<float, 6> fractions{};
        for (std::uint32_t c = 0; c < OceanCascadeCount; ++c) {
            for (std::uint32_t axis = 0; axis < 2; ++axis) {
                const double turns = m_plane.GetOffset()[axis] / double{OceanCascadeLengths[c]};
                fractions[c * 2 + axis] = static_cast<float>(turns - std::floor(turns));
            }
        }
        m_waveFrame[3] = {fractions[0], fractions[1], fractions[2], fractions[3]};
        m_waveFrame[4] = {fractions[4], fractions[5], static_cast<float>(m_waves->GetCascadeCount()), 0.0f};
    }

    // Caméra sous la mer retenue par Offer, à la hauteur de la vague qui passe sur elle : ce que l'eau voile et absorbe (FrameData::waterUp et suivants, AirTo et fragmentOcean).
    void OceanSurface::PrepareUnderwater(float ambient) {
        m_underwaterFrame = {};
        const Sea& sea = m_nearest;
        m_underwater = false;
        m_crossing = false;
        if (sea.entity == NullEntity) {
            return;
        }
        double depth = sea.radius - Math::Length(sea.camera);
        float range = 1.0f;
        if (m_planetIndex >= 0 && std::abs(depth) < m_waveMargin && sea.waterDepth > 0.0f) {
            // Même effacement près du bord que vertexOcean (WaveShoreDepth dans Ocean.slang).
            constexpr float WaveShoreDepth = 8.0f;
            const float fade = std::min(sea.waterDepth / WaveShoreDepth, 1.0f);
            // Le plan des vagues est ancré à la verticale de la caméra : ses coordonnées sont celles de l'ancrage.
            depth += m_waves->SampleHeight(m_plane.GetOffset(), m_time, sea.spacing, fade);
            range = GetCrossingRange(sea.spacing);
            m_crossing = std::abs(depth) < range;
        }
        m_underwater = depth > 0.0;
        if (!m_underwater && !m_crossing) {
            return;
        }
        // Absorption par canal : la couleur la plus forte de la teinte s'éteint à 5 % (exp(-3)) à la distance de
        // visibilité, les autres jusqu'à trois fois plus vite (le rouge disparaît en premier dans l'eau de mer).
        const float clarity = std::max(sea.clarity, 0.5f);
        const float strongest = std::max({sea.tint.r, sea.tint.g, sea.tint.b, 1.0e-3f});
        const auto absorb = [&](float tint) { return 3.0f / clarity * (1.0f + 2.0f * (1.0f - std::clamp(tint / strongest, 0.0f, 1.0f))); };
        const Math::Vector3f up(sea.rotation.Rotate(Math::Normalize(sea.camera)));
        m_underwaterFrame[0] = ToArray(up, static_cast<float>(depth));
        m_underwaterFrame[1] = {absorb(sea.tint.r), absorb(sea.tint.g), absorb(sea.tint.b), 
                                // Rayon de la mer à la hauteur de la vague : les profondeurs se comptent depuis elle.
                                static_cast<float>(Math::Length(sea.camera) + depth)};
        // Part du voile de l'eau (WaterVeil, Underwater.slang) : entière sous l'eau et tout près de la surface, elle s'efface
        // en s'en éloignant vers le haut, pour ne pas apparaître d'un coup.
        m_waveFrame[4][3] = std::clamp(2.0f + 2.0f * static_cast<float>(depth) / range, 0.0f, 1.0f);
        m_underwaterFrame[2] = {sea.color.r, sea.color.g, sea.color.b, ambient * 0.05f};
    }

    void OceanSurface::Simulate(RHI::CommandList& commands) {
        if (!HasWaves()) {
            m_waves->Prepare(commands); // une fois, scène sans mer visible au départ
            return;
        }
        const float seconds = m_simulated >= 0.0 ? static_cast<float>(m_time - m_simulated) : 0.0f;
        m_simulated = m_time;
        m_waves->Update(commands, m_time, seconds);
    }
}
