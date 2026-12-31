#pragma once

#include "Flux/Renderer/RHI/RHI.hpp"

#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>

namespace Flux {
    class MeshRenderer;

    // Lissage des reflets en rayons (shaders/Lighting.slang, variante LightingRays), quand MeshRenderer les a activés à
    // cette image : la passe d'éclairage a tiré un rayon par pixel dans le lobe GGX et écrit sa lumière à part, avec le
    // poids qui la multiplie. Filter fait la moyenne des voisins de même surface sur la largeur du flou du reflet ;
    // Resolve la mêle à l'historique (deux copies, l'une lue, l'autre écrite) puis l'ajoute à l'image de la scène.
    // Coût : deux passages par pixel de la vue ; les pixels sans reflet en rayon quittent aussitôt, le lissage lit 16
    // voisins (aucun sur un miroir), la composition 9 et l'historique.
    class RayReflectionRenderer {
        public:
        // Format des textures de travail (rayons, poids, lissé, historique), écrites par les compute shaders.
        static constexpr RHI::Format WorkFormat = RHI::Format::RGBA16Float;
        // Historique : profondeur et nombre d'images mêlées rangés ensemble dans l'alpha (Lighting.slang).
        static constexpr RHI::Format HistoryFormat = RHI::Format::RGBA32Float;

        // Les données de l'image (groupes 0 à 2) sont celles de `meshes`, qui doit vivre plus longtemps.
        static std::expected<std::unique_ptr<RayReflectionRenderer>, std::string> Create(RHI::Device& device, const MeshRenderer& meshes);

        struct Targets
        {
            const RHI::Texture* depth = nullptr;
            const RHI::Texture* normals = nullptr; // G-buffer
            const RHI::Texture* motion = nullptr;  // mouvement propre des objets (PostRenderer::MotionFormat)
            const RHI::Texture* rays = nullptr;    // écrites par la passe d'éclairage
            const RHI::Texture* weight = nullptr;
            const RHI::Texture* filtered = nullptr;
            std::array<const RHI::Texture*, 2> history{};
            const RHI::Texture* color = nullptr; // l'image de la scène, lue puis écrite
        };
        // Après chaque changement de taille des textures (GPU à l'arrêt).
        void Bind(const Targets& targets);

        // Hors d'une passe, chacun dans la sienne. nearPlane : celui de la caméra. target : la copie de l'historique
        // écrite à cette image (RenderGraph::GetWriteCopy), l'autre est lue.
        void Filter(RHI::CommandList& commands, std::uint32_t frameIndex, float nearPlane) const;
        void Resolve(RHI::CommandList& commands, std::uint32_t frameIndex, float nearPlane, std::uint32_t target);

        // Caméra qui saute, reflets coupés ou textures refaites : l'historique n'est plus repris à la prochaine image.
        void ResetHistory() { m_historyValid = false; }

        private:
        RayReflectionRenderer(RHI::Device& device, const MeshRenderer& meshes) : m_device(device), m_meshes(meshes) {}
        void Run(RHI::CommandList& commands, std::uint32_t frameIndex, const RHI::Pipeline& pipeline,
                 const RHI::BindGroup& group, float nearPlane, bool history) const;

        RHI::Device& m_device;
        const MeshRenderer& m_meshes;
        std::unique_ptr<RHI::BindGroupLayout> m_layout;
        std::unique_ptr<RHI::Sampler> m_pointSampler;
        std::unique_ptr<RHI::Pipeline> m_filter;
        std::unique_ptr<RHI::Pipeline> m_resolve;
        std::unique_ptr<RHI::BindGroup> m_filterGroup;
        std::array<std::unique_ptr<RHI::BindGroup>, 2> m_resolveGroups; // selon la copie écrite
        RHI::Extent m_extent{};
        bool m_historyValid = false;
    };
}
