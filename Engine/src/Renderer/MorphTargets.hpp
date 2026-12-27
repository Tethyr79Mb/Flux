#pragma once

#include "Flux/Renderer/RHI/RHI.hpp"
#include "Flux/Scene/Components/Core.hpp"
#include "Renderer/RangeAllocator.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Flux {
    struct GpuModel;

    // Formes (morph targets) des modèles animés, mélangées par le GPU (shaders/Morph.slang) : chaque entité à formes a
    // sa place dans un buffer d'écarts (position et normale par sommet), que les vertex shaders des modèles animés
    // ajoutent au sommet avant les os (shaders/Mesh.slang). Le mélange n'est refait que quand les poids changent (un
    // curseur du menu de création), pas à chaque image : un personnage réglé ne coûte que la lecture de ses écarts.
    // Un buffer d'écarts par image en vol : celui d'une image n'est réécrit qu'une fois le GPU fini avec elle, sans
    // attendre les lectures des autres.
    class MorphTargets {
        public:
        static std::expected<std::unique_ptr<MorphTargets>, std::string> Create(RHI::Device& device);
        ~MorphTargets();
        MorphTargets(const MorphTargets&) = delete;
        MorphTargets& operator=(const MorphTargets&) = delete;

        // Début de la préparation de l'image, après Device::BeginFrame : aucun mélange tant que End n'en choisit pas.
        void Begin(std::uint32_t frameIndex);
        // Entité à formes de l'image, avec le texte de ses poids (ModelComponent::morphs, ParseMorphWeights) ; `base`,
        // ceux de son parent qu'elle suit (vêtement), lus d'abord. Rend sa case, pour GetDeltaBase après End.
        std::uint32_t Use(Entity entity, const GpuModel& model, std::string_view base, std::string_view own);
        // Fin de la préparation : rend les places des entités absentes, place les nouvelles, agrandit le buffer de
        // l'image et choisit les mélanges à refaire. true si le buffer d'écarts de l'image a changé (à relier).
        bool End(std::uint32_t frameIndex);
        // Buffer des écarts de l'image, deux float4 par sommet (position, normale) : à lier aux vertex shaders.
        const RHI::Buffer& GetDeltas(std::uint32_t frameIndex) const { return *m_frames[frameIndex].deltas; }
        // Premier sommet de la case dans le buffer des écarts, si ses écarts sont prêts pour cette image.
        std::optional<std::uint32_t> GetDeltaBase(std::uint32_t slot, std::uint32_t frameIndex) const;
        // Les mélanges choisis par End, hors d'une passe, avant les dessins.
        void Record(RHI::CommandList& commands, std::uint32_t frameIndex);

        private:
        explicit MorphTargets(RHI::Device& device) : m_device(device) {}

        struct Slot
        {
            Entity entity = entt::null;
            const GpuModel* model = nullptr;
            std::filesystem::file_time_type modelTime{};
            std::uint32_t vertexCount = 0;
            std::optional<std::uint32_t> first; // dans le buffer des écarts ; vide : à placer
            std::string base;                   // textes des poids lus la dernière fois
            std::string own;
            std::vector<float> weights;         // un par forme du modèle
            std::array<bool, RHI::FramesInFlight> stale{}; // écarts de cette image à refaire
            std::uint64_t usedFrame = 0;
            bool alive = false;
        };
        // Un mélange de l'image : une entité, et les buffers de son modèle (groupe partagé par ses entités).
        struct Dispatch
        {
            std::uint32_t slot = 0;
            std::uint32_t group = 0;
            std::uint32_t weightBase = 0;
        };
        struct Frame
        {
            std::unique_ptr<RHI::Buffer> deltas;
            std::unique_ptr<RHI::Buffer> weights;
            std::vector<std::unique_ptr<RHI::BindGroup>> groups; // un par modèle mélangé dans l'image
            std::vector<const GpuModel*> groupModels;
            std::vector<Dispatch> dispatches;
        };

        void Resolve(Slot& slot) const;
        bool Place();

        RHI::Device& m_device;
        std::unique_ptr<RHI::BindGroupLayout> m_layout;
        std::unique_ptr<RHI::Pipeline> m_pipeline;
        std::array<Frame, RHI::FramesInFlight> m_frames;
        std::vector<Slot> m_slots;
        std::vector<std::uint32_t> m_freeSlots;
        std::unordered_map<Entity, std::uint32_t> m_entitySlots;
        RangeAllocator m_ranges;
        std::uint32_t m_capacity = 0; // sommets du buffer des écarts
        std::uint64_t m_frame = 0;
        std::vector<float> m_weightData; // poids envoyés à l'image, réutilisé
    };
}
