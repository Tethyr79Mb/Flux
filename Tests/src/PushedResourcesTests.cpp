// Tests de CommandList::PushResources sur ses deux chemins : push descriptors, puis réserve de descriptor sets
// (FLUX_PUSH_DESCRIPTORS=0). Mêmes calculs et mêmes résultats attendus. Ignorés (réussis) sur une machine sans GPU
// Vulkan 1.3, sauf avec FLUX_TESTS_GPU=1 (la CI, sur lavapipe).
#include "Check.hpp"

#include "Flux/Core/JobSystem.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <vector>

using namespace Flux;

namespace {
    constexpr std::uint32_t Width = 16;
    constexpr std::uint32_t Count = Width * Width;
    constexpr std::uint64_t Size = Count * sizeof(float);

    // Doit correspondre à Constants dans shaders/PushedResourcesTests.slang.
    struct Constants
    {
        std::uint32_t width;
        float value;
    };

    // Le repli est lu à la création du device : la variable ne vaut que pour lui.
    class ForcedFallback {
        public:
        explicit ForcedFallback(bool forced) : m_forced(forced) {
            if (m_forced) {
                _putenv_s("FLUX_PUSH_DESCRIPTORS", "0");
            }
        }
        ~ForcedFallback() {
            if (m_forced) {
                _putenv_s("FLUX_PUSH_DESCRIPTORS", "");
            }
        }
        ForcedFallback(const ForcedFallback&) = delete;
        ForcedFallback& operator=(const ForcedFallback&) = delete;

        private:
        bool m_forced;
    };

    bool RunPath(RHI::Device& device) {
        const auto layoutOf = [&](RHI::BindingType first, RHI::BindingType second) {
            const RHI::ShaderStage stages = RHI::ShaderStage::Compute | RHI::ShaderStage::Fragment;
            const std::array bindings{RHI::Binding{0, first, stages}, RHI::Binding{1, second, stages}};
            return device.CreateBindGroupLayout({.bindings = bindings, .pushed = true});
        };
        auto buffersLayout = layoutOf(RHI::BindingType::StorageBuffer, RHI::BindingType::StorageBuffer);
        auto writeLayout = layoutOf(RHI::BindingType::StorageBuffer, RHI::BindingType::StorageTexture);
        auto readLayout = layoutOf(RHI::BindingType::Texture, RHI::BindingType::StorageBuffer);
        CHECK(buffersLayout && writeLayout && readLayout);
        CHECK(device.CreateBindGroup(**buffersLayout) == nullptr); // pas de groupe pour un layout « pushed »
        // Une table de textures ne se pousse pas.
        CHECK(!layoutOf(RHI::BindingType::TextureTable, RHI::BindingType::StorageBuffer));

        const auto compute = [&](const char* entryPoint, const RHI::BindGroupLayout& layout) {
            const std::array<const RHI::BindGroupLayout*, 1> layouts{&layout};
            return device.CreateComputePipeline({"shaders/PushedResourcesTests.spv", entryPoint, layouts, sizeof(Constants)});
        };
        auto add = compute("computeAdd", **buffersLayout);
        auto writeImage = compute("computeWriteImage", **writeLayout);
        auto readImage = compute("computeReadImage", **readLayout);
        const std::array<const RHI::BindGroupLayout*, 1> drawLayouts{buffersLayout->get()};
        RHI::PipelineDesc drawDesc;
        drawDesc.shaderPath = "shaders/PushedResourcesTests.spv";
        drawDesc.bindGroupLayouts = drawLayouts;
        drawDesc.pushConstantsSize = sizeof(Constants);
        drawDesc.colorFormat = RHI::Format::RGBA16Float;
        auto draw = device.CreatePipeline(drawDesc);
        if (!add || !writeImage || !readImage || !draw) {
            std::printf("ÉCHEC : pipelines des ressources poussées\n");
            return false;
        }

        // Une paire de buffers par liste parallèle : chacune va et vient entre les deux.
        constexpr std::uint32_t Lists = 4;
        std::vector<float> start(Count);
        for (std::uint32_t i = 0; i < Count; ++i) {
            start[i] = static_cast<float>(i);
        }
        std::array<std::array<std::unique_ptr<RHI::Buffer>, 2>, Lists> buffers;
        for (auto& pair : buffers) {
            for (auto& buffer : pair) {
                auto created = device.CreateBuffer({Size, RHI::BufferUsage::Storage, RHI::MemoryType::Readback});
                CHECK(created.has_value());
                buffer = std::move(*created);
            }
        }
        auto source = device.CreateBuffer({Size, RHI::BufferUsage::Storage, RHI::MemoryType::GpuOnly}, start.data());
        CHECK(source.has_value());

        // Plus d'appels par liste que la réserve n'a de places dans un pool (64) : elle doit grandir. Deux soumissions :
        // la seconde reprend les sets rendus. Des fils enregistrent en même temps.
        constexpr std::uint32_t Steps = 151; // impair : le résultat finit dans le premier buffer
        JobSystem jobs(3);
        std::vector<float> output(Count);
        for (int submission = 0; submission < 2; ++submission) {
            bool forked = false;
            const bool submitted = device.Submit([&](RHI::CommandList& commands) {
                const std::span<RHI::CommandList* const> lists = commands.Fork(Lists);
                forked = lists.size() == Lists;
                jobs.ParallelFor(static_cast<std::uint32_t>(lists.size()), 1, [&](std::uint32_t begin, std::uint32_t end) {
                    for (std::uint32_t l = begin; l < end; ++l) {
                        RHI::CommandList& list = *lists[l];
                        const Constants constants{Count, static_cast<float>(l + 1)};
                        list.BindPipeline(**add);
                        list.PushConstants(&constants, sizeof(constants));
                        for (std::uint32_t step = 0; step < Steps; ++step) {
                            const RHI::Buffer& from = step == 0 ? **source : *buffers[l][1 - step % 2];
                            list.PushResources({{0, from}, {1, *buffers[l][step % 2]}});
                            list.Dispatch((Count + 63) / 64);
                            list.ComputeBarrier(step + 1 < Steps ? RHI::ComputeReaders::Compute : RHI::ComputeReaders::Host);
                        }
                    }
                });
            });
            CHECK(submitted && forked);
            for (std::uint32_t l = 0; l < Lists; ++l) {
                buffers[l][0]->Read(output.data(), Size);
                for (std::uint32_t i = 0; i < Count; ++i) {
                    CHECK(output[i] == start[i] + static_cast<float>(Steps * (l + 1)));
                }
            }
        }

        // Image écrite par un calcul puis lue par un sampler ; ensuite dessinée par des listes secondaires, un quart
        // chacune, et relue.
        auto image = device.CreateRenderTarget(RHI::Format::RGBA16Float, {Width, Width}, true, true);
        auto sampler = device.CreateSampler({.filter = RHI::Filter::Nearest});
        CHECK(image.has_value() && sampler.has_value());
        const auto readBack = [&](RHI::CommandList& commands, const RHI::Buffer& target) {
            const Constants constants{Width, 0.0f};
            commands.Use(**image, RHI::TextureAccess::Sampled);
            commands.BindPipeline(**readImage);
            commands.PushResources({{0, **image, **sampler}, {1, target}});
            commands.PushConstants(&constants, sizeof(constants));
            commands.Dispatch(Width / 8, Width / 8);
            commands.ComputeBarrier(RHI::ComputeReaders::Host);
        };
        bool opened = false;
        const bool submitted = device.Submit([&](RHI::CommandList& commands) {
            const Constants constants{Width, 2.0f};
            commands.Use(**image, RHI::TextureAccess::Storage, true);
            commands.BindPipeline(**writeImage);
            commands.PushResources({{0, **source}, {1, **image}});
            commands.PushConstants(&constants, sizeof(constants));
            commands.Dispatch(Width / 8, Width / 8);
            readBack(commands, *buffers[0][0]);

            commands.Use(**image, RHI::TextureAccess::ColorTarget, true);
            const std::span<RHI::CommandList* const> inside = commands.BeginParallelRenderPass({.colorTarget = image->get()}, 4);
            opened = inside.size() == 4;
            jobs.ParallelFor(static_cast<std::uint32_t>(inside.size()), 1, [&](std::uint32_t begin, std::uint32_t end) {
                for (std::uint32_t i = begin; i < end; ++i) {
                    constexpr std::uint32_t Half = Width / 2;
                    const Constants quarter{Width, static_cast<float>(i)};
                    inside[i]->SetViewport({0.0f, 0.0f, static_cast<float>(Width), static_cast<float>(Width)});
                    inside[i]->SetScissor({static_cast<std::int32_t>(i % 2 * Half), static_cast<std::int32_t>(i / 2 * Half), Half, Half});
                    inside[i]->BindPipeline(**draw);
                    inside[i]->PushResources({{0, **source}, {1, *buffers[1][1]}});
                    inside[i]->PushConstants(&quarter, sizeof(quarter));
                    inside[i]->Draw(3, 0);
                }
            });
            commands.EndRenderPass();
            readBack(commands, *buffers[1][0]);
        });
        CHECK(submitted && opened);
        buffers[0][0]->Read(output.data(), Size);
        for (std::uint32_t i = 0; i < Count; ++i) {
            CHECK(output[i] == start[i] + 2.0f);
        }
        buffers[1][0]->Read(output.data(), Size);
        for (std::uint32_t i = 0; i < Count; ++i) {
            const std::uint32_t quarter = i % Width / (Width / 2) + i / Width / (Width / 2) * 2;
            CHECK(output[i] == static_cast<float>(quarter));
        }
        return true;
    }
}

bool RunPushedResourcesTests() {
    for (const bool fallback : {false, true}) {
        const ForcedFallback forced(fallback);
        auto device = RHI::Device::CreateHeadless();
        if (!device) {
            return GpuMissing("ressources poussées", device.error().c_str());
        }
        if (fallback) {
            CHECK(!(*device)->HasPushDescriptors());
        } else if (!(*device)->HasPushDescriptors()) {
            std::printf("push descriptors absents : seul le repli est testé\n");
        }
        if (!RunPath(**device)) {
            std::printf("ÉCHEC : ressources poussées, %s\n", fallback ? "repli" : "push descriptors");
            return false;
        }
    }
    return true;
}
