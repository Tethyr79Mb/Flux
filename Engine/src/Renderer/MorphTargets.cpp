#include "Renderer/MorphTargets.hpp"

#include "Flux/Assets/Model.hpp"
#include "Flux/Core/Log.hpp"
#include "Flux/Platform/Filesystem.hpp"
#include "Renderer/ModelCache.hpp"

#include <algorithm>
#include <bit>

namespace Flux {
    namespace {
        // Doit correspondre à MorphConstants dans shaders/Morph.slang.
        struct MorphConstants
        {
            std::uint32_t vertexCount;
            std::uint32_t deltaBase;  // premier sommet de l'entité dans le buffer des écarts
            std::uint32_t weightBase; // son premier poids
            std::uint32_t deltaWord;  // premier mot des écarts du modèle (GpuModel::morphDeltaWord)
        };

        constexpr std::uint32_t GroupSize = 64; // GroupSize dans shaders/Morph.slang
        constexpr std::uint64_t DeltaBytes = 32;  // deux float4 par sommet
        constexpr std::uint32_t MinCapacity = 1u << 16; // sommets : un personnage et ses vêtements
        constexpr std::uint64_t MinWeightBytes = 4096;
        // Modèles différents mélangés dans une image, au plus (un groupe chacun) ; les autres attendent l'image suivante.
        constexpr std::uint32_t MaxGroups = 32;

        // Emplacements du groupe (voir shaders/Morph.slang).
        constexpr std::uint32_t SourceSlot = 0;
        constexpr std::uint32_t WeightSlot = 1;
        constexpr std::uint32_t DeltaSlot = 2;
    }

    std::expected<std::unique_ptr<MorphTargets>, std::string> MorphTargets::Create(RHI::Device& device) {
        std::unique_ptr<MorphTargets> morphs(new MorphTargets(device));
        constexpr auto compute = RHI::ShaderStage::Compute;
        constexpr std::array bindings{
            RHI::Binding{SourceSlot, RHI::BindingType::StorageBuffer, compute},
            RHI::Binding{WeightSlot, RHI::BindingType::StorageBuffer, compute},
            RHI::Binding{DeltaSlot, RHI::BindingType::StorageBuffer, compute},
        };
        auto layout = device.CreateBindGroupLayout({bindings, MaxGroups * RHI::FramesInFlight});
        if (!layout) {
            return std::unexpected(layout.error());
        }
        morphs->m_layout = std::move(*layout);
        const std::array<const RHI::BindGroupLayout*, 1> layouts{morphs->m_layout.get()};
        auto pipeline = device.CreateComputePipeline({Platform::GetExecutableDirectory() / "shaders" / "Morph.spv", "morphMain",
                                                      layouts, sizeof(MorphConstants)});
        if (!pipeline) {
            return std::unexpected(pipeline.error());
        }
        morphs->m_pipeline = std::move(*pipeline);
        morphs->m_capacity = MinCapacity;
        morphs->m_ranges = RangeAllocator(MinCapacity);
        for (Frame& frame : morphs->m_frames) {
            auto deltas = device.CreateBuffer({MinCapacity * DeltaBytes, RHI::BufferUsage::Storage});
            auto weights = device.CreateBuffer({MinWeightBytes, RHI::BufferUsage::Storage, RHI::MemoryType::Upload});
            if (!deltas || !weights) {
                return std::unexpected(!deltas ? deltas.error() : weights.error());
            }
            frame.deltas = std::move(*deltas);
            frame.weights = std::move(*weights);
        }
        return morphs;
    }

    MorphTargets::~MorphTargets() {
        for (Frame& frame : m_frames) {
            frame.groups.clear(); // avant leur layout
        }
    }

    void MorphTargets::Begin(std::uint32_t frameIndex) {
        ++m_frame;
        m_frames[frameIndex].dispatches.clear();
    }

    std::uint32_t MorphTargets::Use(Entity entity, const GpuModel& model, std::string_view base, std::string_view own) {
        auto [found, added] = m_entitySlots.try_emplace(entity, 0u);
        if (added) {
            if (m_freeSlots.empty()) {
                m_slots.emplace_back();
                found->second = static_cast<std::uint32_t>(m_slots.size() - 1);
            } else {
                found->second = m_freeSlots.back();
                m_freeSlots.pop_back();
            }
            Slot& created = m_slots[found->second];
            created = Slot{};
            created.entity = entity;
            created.alive = true;
        }
        Slot& slot = m_slots[found->second];
        slot.usedFrame = m_frame;
        // Autre modèle (fichier relu, version lointaine) : autre taille, autres formes.
        const auto vertexCount = model.resources.vertexCount;
        if (slot.model != &model || slot.modelTime != model.writeTime || slot.vertexCount != vertexCount) {
            if (slot.first) {
                m_ranges.Free(*slot.first, slot.vertexCount);
                slot.first.reset();
            }
            slot.model = &model;
            slot.modelTime = model.writeTime;
            slot.vertexCount = vertexCount;
            slot.base = base;
            slot.own = own;
            Resolve(slot);
        } else if (slot.base != base || slot.own != own) {
            // Copies seulement quand un poids a changé : comparer ne coûte rien à l'image.
            slot.base = base;
            slot.own = own;
            Resolve(slot);
        }
        return found->second;
    }

    // Poids de chaque forme du modèle : ceux du fichier, puis ceux du parent suivi, puis les siens.
    void MorphTargets::Resolve(Slot& slot) const {
        const GpuModel& model = *slot.model;
        slot.weights = model.morphDefaults;
        for (const std::string* text : {&slot.base, &slot.own}) {
            for (const auto& [name, weight] : ParseMorphWeights(*text)) {
                const auto found = std::ranges::find(model.morphNames, name);
                if (found != model.morphNames.end()) {
                    slot.weights[static_cast<std::size_t>(found - model.morphNames.begin())] = weight;
                }
            }
        }
        slot.stale.fill(true);
    }

    // Places des entités qui n'en ont pas ; si le buffer est trop petit, il grandit et tout est replacé (les écarts
    // de chaque image refaits). false si la mémoire manque.
    bool MorphTargets::Place() {
        bool placed = true;
        for (Slot& slot : m_slots) {
            if (slot.alive && !slot.first && !(slot.first = m_ranges.Allocate(slot.vertexCount))) {
                placed = false;
            }
        }
        if (placed) {
            return true;
        }
        std::uint64_t needed = 0;
        for (const Slot& slot : m_slots) {
            needed += slot.alive ? slot.vertexCount : 0;
        }
        m_capacity = static_cast<std::uint32_t>(std::bit_ceil(std::max<std::uint64_t>(needed, std::uint64_t{m_capacity} * 2)));
        m_ranges = RangeAllocator(m_capacity);
        for (Slot& slot : m_slots) {
            if (slot.alive) {
                slot.first = m_ranges.Allocate(slot.vertexCount);
                slot.stale.fill(true);
            }
        }
        return true;
    }

    bool MorphTargets::End(std::uint32_t frameIndex) {
        Frame& frame = m_frames[frameIndex];
        frame.groupModels.clear();
        // Entités absentes de l'image (retirées, modèle changé, plus dessinées) : leur place est rendue.
        for (std::uint32_t s = 0; s < m_slots.size(); ++s) {
            Slot& slot = m_slots[s];
            if (slot.alive && slot.usedFrame != m_frame) {
                if (slot.first) {
                    m_ranges.Free(*slot.first, slot.vertexCount);
                }
                m_entitySlots.erase(slot.entity);
                slot = Slot{};
                m_freeSlots.push_back(s);
            }
        }
        Place();

        // Buffer de l'image à la taille des places : recréé, il a perdu les écarts de toutes les entités.
        bool rebound = false;
        if (frame.deltas->GetSize() < std::uint64_t{m_capacity} * DeltaBytes) {
            auto grown = m_device.CreateBuffer({std::uint64_t{m_capacity} * DeltaBytes, RHI::BufferUsage::Storage});
            if (!grown) {
                Log::Error("formes des modèles : {}", grown.error());
                for (Slot& slot : m_slots) {
                    slot.stale[frameIndex] = slot.alive; // rien de prêt : dessinées sans formes
                }
                return false;
            }
            frame.deltas = std::move(*grown);
            for (Slot& slot : m_slots) {
                slot.stale[frameIndex] = true;
            }
            rebound = true;
        }

        // Mélanges à refaire pour cette image : leurs poids à la suite, un groupe par modèle.
        m_weightData.clear();
        for (std::uint32_t s = 0; s < m_slots.size(); ++s) {
            Slot& slot = m_slots[s];
            if (!slot.alive || !slot.first || !slot.stale[frameIndex] || !slot.model->morphs) {
                continue;
            }
            const auto known = std::ranges::find(frame.groupModels, slot.model);
            if (known == frame.groupModels.end() && frame.groupModels.size() >= MaxGroups) {
                continue; // à l'image suivante
            }
            const auto group = static_cast<std::uint32_t>(known - frame.groupModels.begin());
            if (known == frame.groupModels.end()) {
                frame.groupModels.push_back(slot.model);
            }
            frame.dispatches.push_back({s, group, static_cast<std::uint32_t>(m_weightData.size())});
            m_weightData.insert(m_weightData.end(), slot.weights.begin(), slot.weights.end());
            slot.stale[frameIndex] = false;
        }
        if (frame.dispatches.empty()) {
            return rebound;
        }
        const std::uint64_t weightBytes = m_weightData.size() * sizeof(float);
        if (frame.weights->GetSize() < weightBytes) {
            auto grown = m_device.CreateBuffer({std::bit_ceil(weightBytes), RHI::BufferUsage::Storage, RHI::MemoryType::Upload});
            if (!grown) {
                Log::Error("formes des modèles : {}", grown.error());
                for (const Dispatch& dispatch : frame.dispatches) {
                    m_slots[dispatch.slot].stale[frameIndex] = true;
                }
                frame.dispatches.clear();
                return rebound;
            }
            frame.weights = std::move(*grown);
        }
        frame.weights->Write(m_weightData.data(), weightBytes);
        // Groupes de l'image : le GPU a fini avec eux (après BeginFrame), ils peuvent changer de modèle.
        while (frame.groups.size() < frame.groupModels.size()) {
            auto group = m_device.CreateBindGroup(*m_layout);
            if (!group) {
                Log::Error("formes des modèles : groupe impossible à allouer");
                for (const Dispatch& dispatch : frame.dispatches) {
                    m_slots[dispatch.slot].stale[frameIndex] = true;
                }
                frame.dispatches.clear();
                return rebound;
            }
            frame.groups.push_back(std::move(group));
        }
        for (std::size_t g = 0; g < frame.groupModels.size(); ++g) {
            frame.groups[g]->SetBuffer(SourceSlot, *frame.groupModels[g]->morphs);
            frame.groups[g]->SetBuffer(WeightSlot, *frame.weights);
            frame.groups[g]->SetBuffer(DeltaSlot, *frame.deltas);
        }
        return rebound;
    }

    std::optional<std::uint32_t> MorphTargets::GetDeltaBase(std::uint32_t slot, std::uint32_t frameIndex) const {
        const Slot& found = m_slots[slot];
        if (!found.alive || !found.first || found.stale[frameIndex] || !found.model->morphs) {
            return std::nullopt;
        }
        return found.first;
    }

    void MorphTargets::Record(RHI::CommandList& commands, std::uint32_t frameIndex) {
        const Frame& frame = m_frames[frameIndex];
        if (frame.dispatches.empty()) {
            return;
        }
        commands.BindPipeline(*m_pipeline);
        for (const Dispatch& dispatch : frame.dispatches) {
            const Slot& slot = m_slots[dispatch.slot];
            commands.SetBindGroup(0, *frame.groups[dispatch.group]);
            const MorphConstants constants{slot.vertexCount, *slot.first, dispatch.weightBase, slot.model->morphDeltaWord};
            commands.PushConstants(&constants, sizeof(constants));
            commands.Dispatch((slot.vertexCount + GroupSize - 1) / GroupSize);
        }
        commands.ComputeBarrier(RHI::ComputeReaders::Draw); // écarts lus par les vertex shaders
    }
}
