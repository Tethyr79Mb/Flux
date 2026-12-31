// File de calcul (CommandList::ForkAsync, JoinAsync) : une image coupée entre les deux files donne les mêmes résultats
// que dans une seule, chaque morceau voyant ce que ceux qu'il attend ont écrit ; listes parallèles et structures du ray
// tracing comprises. Sans famille de calcul à part (lavapipe, la CI), FLUX_COMPUTE_QUEUE=1 en fait une seconde Queue sur
// la file graphique : mêmes morceaux, mêmes attentes. Ignorés (réussis) sans GPU, sauf avec FLUX_TESTS_GPU=1.
#include "Check.hpp"

#include "Flux/Core/JobSystem.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"

#include <array>
#include <cmath>
#include <cstdlib>
#include <span>
#include <vector>

using namespace Flux;

namespace {
    // Lu à la création du device.
    std::expected<std::unique_ptr<RHI::Device>, std::string> CreateDevice(const char* computeQueue) {
        _putenv_s("FLUX_COMPUTE_QUEUE", computeQueue);
        auto device = RHI::Device::CreateHeadless();
        _putenv_s("FLUX_COMPUTE_QUEUE", "");
        return device;
    }

    bool RunChain(RHI::Device& device, bool expectAsync) {
        CHECK(device.HasAsyncCompute() == expectAsync);
        constexpr std::uint32_t Count = 1000;
        constexpr std::uint64_t Size = Count * sizeof(float);
        std::vector<float> input(Count);
        for (std::uint32_t i = 0; i < Count; ++i) {
            input[i] = static_cast<float>(i) * 0.5f - 100.0f;
        }
        auto inputBuffer = device.CreateBuffer({Size, RHI::BufferUsage::Storage, RHI::MemoryType::GpuOnly}, input.data());
        auto first = device.CreateBuffer({Size, RHI::BufferUsage::Storage, RHI::MemoryType::Readback});
        auto second = device.CreateBuffer({Size, RHI::BufferUsage::Storage, RHI::MemoryType::Readback});
        CHECK(inputBuffer && first && second);
        constexpr std::array bindings{RHI::Binding{0, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Compute},
                                      RHI::Binding{1, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Compute}};
        auto layout = device.CreateBindGroupLayout({bindings, 2});
        CHECK(layout.has_value());
        const std::array<const RHI::BindGroupLayout*, 1> layouts{layout->get()};
        struct Constants
        {
            std::uint32_t count;
            float scale;
        };
        auto scale = device.CreateComputePipeline({"shaders/ComputeTests.spv", "computeMain", layouts, sizeof(Constants)});
        auto twice = device.CreateComputePipeline({"shaders/ComputeTests.spv", "computeDouble", layouts, sizeof(Constants)});
        CHECK(scale && twice);
        const auto groupOf = [&](RHI::Buffer& target) {
            auto group = device.CreateBindGroup(**layout);
            group->SetBuffer(0, **inputBuffer);
            group->SetBuffer(1, target);
            return group;
        };
        const auto firstGroup = groupOf(**first);
        const auto secondGroup = groupOf(**second);
        const Constants constants{Count, 3.0f};
        const auto run = [&](RHI::CommandList& list, const RHI::Pipeline& pipeline, const RHI::BindGroup& group) {
            list.BindPipeline(pipeline);
            list.SetBindGroup(0, group);
            list.PushConstants(&constants, sizeof(constants));
            list.Dispatch((Count + 63) / 64);
            // Tous les lecteurs : les étapes de dessin sont inconnues de la file de calcul.
            list.ComputeBarrier(RHI::ComputeReaders::Draw | RHI::ComputeReaders::Host);
        };

        bool async = true;
        bool nested = false;
        std::uint32_t taken = 0;
        JobSystem jobs(2);
        for (int repeat = 0; repeat < 3; ++repeat) { // command buffers repris d'une soumission à l'autre
            CHECK(device.Submit([&](RHI::CommandList& commands) {
                commands.JoinAsync(); // rien à attendre : sans effet
                run(commands, **scale, *firstGroup);
                // Calcul : double ce que la file graphique vient d'écrire, pendant qu'elle remplit l'autre buffer.
                RHI::CommandList* list = commands.ForkAsync();
                async = async && (list != nullptr) == expectAsync;
                nested = nested || (list && (list->ForkAsync() || !list->Fork(1).empty()));
                run(list ? *list : commands, **twice, *firstGroup);
                const std::span<RHI::CommandList* const> forked = commands.Fork(2);
                if (forked.size() == 2) {
                    jobs.ParallelFor(2, 1, [&](std::uint32_t begin, std::uint32_t end) {
                        for (std::uint32_t i = begin; i < end; ++i) {
                            run(*forked[i], i == 0 ? **scale : **twice, *secondGroup);
                        }
                    });
                }
                commands.JoinAsync();
                run(commands, **twice, *firstGroup); // après le calcul
                // Listes jusqu'au maximum, sans JoinAsync : la fin de la soumission les attend quand même.
                taken = list ? 1 : 0;
                for (std::uint32_t i = 0; i < RHI::MaxAsyncCommandLists + 1; ++i) {
                    if (RHI::CommandList* more = commands.ForkAsync()) {
                        ++taken;
                        if (i == 0) {
                            run(*more, **twice, *firstGroup);
                        }
                    }
                }
            }));
            CHECK(async && !nested && taken == (expectAsync ? RHI::MaxAsyncCommandLists : 0));
            std::vector<float> one(Count);
            std::vector<float> two(Count);
            (*first)->Read(one.data(), Size);
            (*second)->Read(two.data(), Size);
            const float doublings = expectAsync ? 8.0f : 4.0f;
            for (std::uint32_t i = 0; i < Count; ++i) {
                const float base = input[i] * 3.0f + static_cast<float>(i);
                CHECK(std::abs(one[i] - base * doublings) < 1.0e-2f && std::abs(two[i] - base * 2.0f) < 1.0e-2f);
            }
        }
        return true;
    }

    // Structures basse et haute construites par la file de calcul, comme la passe « ray tracing ».
    bool RunStructures(RHI::Device& device) {
        if (!device.HasRayTracing()) {
            return true;
        }
        const std::array<float, 9> vertices{0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
        const std::array<std::uint32_t, 3> indices{0, 1, 2};
        auto vertexBuffer = device.CreateBuffer({sizeof(vertices), RHI::BufferUsage::Vertex | RHI::BufferUsage::AccelerationInput}, vertices.data());
        auto indexBuffer = device.CreateBuffer({sizeof(indices), RHI::BufferUsage::Index | RHI::BufferUsage::AccelerationInput}, indices.data());
        CHECK(vertexBuffer && indexBuffer);
        const RHI::AccelerationGeometry geometry{vertexBuffer->get(), 0, 3 * sizeof(float), 3, indexBuffer->get(), 0, 3, true};
        auto bottom = device.CreateBottomLevel({&geometry, 1});
        auto top = device.CreateTopLevel(1);
        CHECK(bottom && top);
        auto bottomScratch = device.CreateBuffer({(*bottom)->GetScratchSize(), RHI::BufferUsage::AccelerationScratch});
        auto topScratch = device.CreateBuffer({(*top)->GetScratchSize(), RHI::BufferUsage::AccelerationScratch});
        CHECK(bottomScratch && topScratch);
        RHI::AccelerationInstance instance{};
        instance.transform = {{{1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f}}};
        instance.bottom = bottom->get();
        RHI::AccelerationStructure* toBuild = bottom->get();
        bool async = false;
        CHECK(device.Submit([&](RHI::CommandList& commands) {
            if (RHI::CommandList* list = commands.ForkAsync()) {
                async = true;
                list->BeginStep("structures");
                list->BuildBottomLevels({&toBuild, 1}, **bottomScratch);
                list->BuildTopLevel(**top, {&instance, 1}, **topScratch);
            }
            commands.JoinAsync();
        }));
        CHECK(async);
        return true;
    }
}

bool RunAsyncComputeTests() {
    auto shared = CreateDevice("1");
    if (!shared) {
        return GpuMissing("file de calcul", shared.error().c_str());
    }
    CHECK(RunChain(**shared, true) && RunStructures(**shared));
    shared->reset();
    auto single = CreateDevice("0"); // coupée : ForkAsync refusé, tout reste dans la liste
    CHECK(single.has_value());
    return RunChain(**single, false);
}
