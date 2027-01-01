// Cartes météo des nuages calculées par le GPU (Planetology::WeatherMap) relues pixel par pixel : régions variées mais de
// moyenne neutre (la couverture réglée reste celle de la planète), pas de couture aux plis de l'octaèdre, un étage par
// réglage, gardé tant qu'il sert. Ignorés (réussis) sans GPU Vulkan 1.3, sauf avec FLUX_TESTS_GPU=1 (la CI, sur lavapipe).
#include "Check.hpp"

#include "Flux/Renderer/RHI/RHI.hpp"
#include "Flux/Scene/Components/Planet.hpp"
#include "Planetology/WeatherMap.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace Flux;

namespace {
    using Planetology::WeatherMap;
    constexpr std::uint32_t Size = WeatherMap::Size;
    constexpr std::uint32_t Count = Size * Size * WeatherMap::Layers;

    // Doit correspondre à Constants dans Tests/shaders/WeatherMapTests.slang.
    struct Constants
    {
        std::uint32_t width;
        std::uint32_t height;
    };

    // Calcule les cartes demandées, puis les relit toutes, étage après étage ; vide en cas d'échec.
    std::vector<float> ComputeAndRead(RHI::Device& device, WeatherMap& weather) {
        auto output = device.CreateBuffer({Count * sizeof(float), RHI::BufferUsage::Storage, RHI::MemoryType::Readback});
        constexpr std::array bindings{RHI::Binding{0, RHI::BindingType::Texture, RHI::ShaderStage::Compute},
                                      RHI::Binding{1, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Compute}};
        auto layout = device.CreateBindGroupLayout({bindings, 1});
        if (!output || !layout) {
            return {};
        }
        const std::array<const RHI::BindGroupLayout*, 1> layouts{layout->get()};
        auto pipeline = device.CreateComputePipeline({"shaders/WeatherMapTests.spv", "computeMain", layouts, sizeof(Constants)});
        if (!pipeline) {
            std::printf("ÉCHEC %s\n", pipeline.error().c_str());
            return {};
        }
        std::vector<float> values(Count);
        {
            auto group = device.CreateBindGroup(**layout);
            group->SetTexture(0, weather.GetTexture(), weather.GetSampler());
            group->SetBuffer(1, **output);
            const Constants constants{Size, Size * WeatherMap::Layers};
            const bool submitted = device.Submit([&](RHI::CommandList& commands) {
                weather.Compute(commands);
                commands.BindPipeline(**pipeline);
                commands.SetBindGroup(0, *group);
                commands.PushConstants(&constants, sizeof(constants));
                commands.Dispatch(constants.width / 8, constants.height / 8);
                commands.ComputeBarrier(RHI::ComputeReaders::Host);
            });
            if (!submitted) {
                return {};
            }
        }
        (*output)->Read(values.data(), Count * sizeof(float));
        return values;
    }

    bool CheckMap(const std::vector<float>& values, std::uint32_t layer, const char* name) {
        const auto at = [&](std::uint32_t x, std::uint32_t y) { return values[(std::size_t{layer} * Size + y) * Size + x]; };
        double sum = 0.0;
        double squares = 0.0;
        for (std::uint32_t y = 0; y < Size; ++y) {
            for (std::uint32_t x = 0; x < Size; ++x) {
                sum += at(x, y);
                squares += double{at(x, y)} * at(x, y);
            }
        }
        const double mean = sum / (double{Size} * Size);
        const double deviation = std::sqrt(std::max(squares / (double{Size} * Size) - mean * mean, 0.0));
        // Chaque bord se replie sur lui-même en son milieu : ses deux moitiés sont le même méridien.
        float fold = 0.0f;
        for (std::uint32_t i = 0; i < Size / 2; ++i) {
            const std::uint32_t j = Size - 1 - i;
            fold = std::max({fold, std::abs(at(i, 0) - at(j, 0)), std::abs(at(i, Size - 1) - at(j, Size - 1)),
                             std::abs(at(0, i) - at(0, j)), std::abs(at(Size - 1, i) - at(Size - 1, j))});
        }
        std::printf("       carte météo %s : moyenne %.3f, écart type %.3f, pli %.4f\n", name, mean, deviation, fold);
        CHECK(std::abs(mean - 0.5) < 0.08);
        CHECK(deviation > 0.1);
        CHECK(fold < 0.02f);
        return true;
    }
}

bool RunWeatherMapTests() {
    auto device = RHI::Device::CreateHeadless();
    if (!device) {
        return GpuMissing("cartes météo", device.error().c_str());
    }
    auto created = WeatherMap::Create(**device);
    if (!created) {
        std::printf("ÉCHEC %s\n", created.error().c_str());
        return false;
    }
    WeatherMap& weather = **created;
    const CloudsComponent base{};
    CloudsComponent other = base;
    other.weatherSeed = base.weatherSeed + 1;
    CloudsComponent calm = base;
    calm.weatherWind = 0.0f;
    calm.cyclones = 0;

    weather.Begin();
    const std::uint32_t first = weather.Use(base);
    const std::uint32_t second = weather.Use(other);
    const std::uint32_t third = weather.Use(calm);
    CHECK(first != second && first != third && second != third);
    // Ce qui ne change pas la carte n'en demande pas une autre.
    CloudsComponent thicker = base;
    thicker.thickness *= 2.0f;
    thicker.coverage = 0.9f;
    thicker.weatherContrast = 0.3f;
    CHECK(weather.Use(thicker) == first);
    CHECK(weather.NeedsCompute());
    const std::vector<float> values = ComputeAndRead(**device, weather);
    CHECK(values.size() == Count);
    CHECK(!weather.NeedsCompute());
    CHECK(CheckMap(values, first, "de base"));
    CHECK(CheckMap(values, second, "d'une autre graine"));
    CHECK(CheckMap(values, third, "sans vent"));
    double difference = 0.0;
    for (std::size_t i = 0; i < std::size_t{Size} * Size; ++i) {
        difference += std::abs(values[first * std::size_t{Size} * Size + i] - values[second * std::size_t{Size} * Size + i]);
    }
    CHECK(difference / (double{Size} * Size) > 0.05);

    // Image suivante : la planète de base garde son étage pendant que les réglages d'une autre défilent.
    for (int seed = 10; seed < 20; ++seed) {
        CloudsComponent edited = base;
        edited.weatherSeed = seed;
        weather.Begin();
        CHECK(weather.Use(base) == first);
        CHECK(weather.Use(edited) != first);
    }
    return true;
}
