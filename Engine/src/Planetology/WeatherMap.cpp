#include "Planetology/WeatherMap.hpp"

#include "Flux/Platform/Filesystem.hpp"
#include "Flux/Scene/Components/Planet.hpp"

#include <algorithm>

namespace Flux::Planetology {
    namespace {
        // Doit correspondre à Constants dans shaders/WeatherMap.slang.
        struct Constants
        {
            std::array<float, 3> offset;
            float scale;
            float wind;
            std::uint32_t cyclones;
            std::uint32_t layer;
            std::uint32_t size;
        };
        static_assert(sizeof(Constants) == 32);

        constexpr std::uint32_t GroupSide = 8; // numthreads (8, 8)

        // Décalage des bruits : petit (le hachage du shader perd sa précision loin de zéro), sans lien d'une graine à
        // la suivante.
        std::array<float, 3> MakeOffset(std::int32_t seed) {
            std::uint32_t state = static_cast<std::uint32_t>(seed) * 747796405u + 2891336453u;
            std::array<float, 3> offset{};
            for (float& value : offset) {
                state = state * 747796405u + 2891336453u;
                const std::uint32_t word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
                value = static_cast<float>(((word >> 22u) ^ word) & 0xFFFFu) / 1024.0f; // de 0 à 64
            }
            return offset;
        }
    }

    std::expected<std::unique_ptr<WeatherMap>, std::string> WeatherMap::Create(RHI::Device& device) {
        std::unique_ptr<WeatherMap> map(new WeatherMap);
        constexpr std::array bindings{RHI::Binding{0, RHI::BindingType::StorageTexture, RHI::ShaderStage::Compute}};
        auto layout = device.CreateBindGroupLayout({bindings, 1});
        if (!layout) {
            return std::unexpected(layout.error());
        }
        map->m_layout = std::move(*layout);
        const std::array<const RHI::BindGroupLayout*, 1> layouts{map->m_layout.get()};
        auto pipeline = device.CreateComputePipeline({Platform::GetExecutableDirectory() / "shaders" / "WeatherMap.spv", "computeWeather",
                                                      layouts, sizeof(Constants)});
        if (!pipeline) {
            return std::unexpected(pipeline.error());
        }
        map->m_pipeline = std::move(*pipeline);
        auto texture = device.CreateRenderTarget(RHI::Format::RGBA8Unorm, {Size, Size * Layers}, true, true);
        if (!texture) {
            return std::unexpected(texture.error());
        }
        map->m_texture = std::move(*texture);
        auto sampler = device.CreateSampler({.filter = RHI::Filter::Linear, .mipFilter = RHI::Filter::Nearest,
                                             .address = RHI::AddressMode::ClampToEdge});
        if (!sampler) {
            return std::unexpected(sampler.error());
        }
        map->m_sampler = std::move(*sampler);
        map->m_group = device.CreateBindGroup(*map->m_layout);
        if (!map->m_group) {
            return std::unexpected("carte météo : groupe de ressources");
        }
        map->m_group->SetStorageTexture(0, *map->m_texture);
        return map;
    }

    std::uint32_t WeatherMap::Use(const CloudsComponent& clouds) {
        const Settings settings{.seed = clouds.weatherSeed,
                                .scale = std::clamp(clouds.weatherScale, 0.25f, 4.0f),
                                .wind = std::clamp(clouds.weatherWind, 0.0f, 3.0f),
                                .cyclones = static_cast<std::uint32_t>(std::clamp(clouds.cyclones, 0, static_cast<int>(MaxCyclones)))};
        auto layer = std::ranges::find_if(m_layers, [&](const Layer& l) { return l.settings == settings; });
        if (layer == m_layers.end()) {
            layer = std::ranges::min_element(m_layers, {}, &Layer::used); // le plus longtemps sans servir
            *layer = {.settings = settings};
        }
        layer->used = m_frame;
        return static_cast<std::uint32_t>(layer - m_layers.begin());
    }

    bool WeatherMap::NeedsCompute() const {
        return !m_ready || std::ranges::any_of(m_layers, [](const Layer& l) { return l.settings && !l.computed; });
    }

    void WeatherMap::Compute(RHI::CommandList& commands) {
        if (!NeedsCompute()) {
            return;
        }
        commands.Use(*m_texture, RHI::TextureAccess::Storage, !m_ready);
        commands.BindPipeline(*m_pipeline);
        commands.SetBindGroup(0, *m_group);
        for (std::uint32_t i = 0; i < Layers; ++i) {
            Layer& layer = m_layers[i];
            if (!layer.settings || layer.computed) {
                continue;
            }
            const Constants constants{MakeOffset(layer.settings->seed), layer.settings->scale, layer.settings->wind,
                                      layer.settings->cyclones, i, Size};
            commands.PushConstants(&constants, sizeof(constants));
            commands.Dispatch(Size / GroupSide, Size / GroupSide);
            layer.computed = true;
        }
        commands.Use(*m_texture, RHI::TextureAccess::Sampled);
        m_ready = true;
    }
}
