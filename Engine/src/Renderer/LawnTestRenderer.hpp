#pragma once

#include "Flux/Renderer/RHI/RHI.hpp"
#include "Flux/Scene/Components/Planet.hpp"

#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <vector>

namespace Flux {
    class MeshRenderer;

    // Essai d'herbe instanciée (LawnTestComponent, shaders/Lawn.slang) : des carrés de pelouse fabriqués une fois par
    // un compute shader, gardés en mémoire vidéo et refaits seulement quand un réglage de leurs brins change ; à chaque
    // image, un second choisit les cases visibles autour de la caméra et leur niveau de détail, dessinées en un appel
    // indirect par niveau. Deux poses : une pelouse à plat (LawnTest.slang), ou
    // les tuiles d'une planète, à la place de son herbe (LawnPlanet.slang) ; les autres planètes gardent la leur (Grass.slang).
    // Rien n'est créé tant qu'aucune scène n'a de pelouse d'essai ; puis environ 14 Mo pour les brins, et 32 octets par
    // case et par niveau (une dizaine de Mo à 150 m de portée), 96 sur une planète (une trentaine de Mo).
    class LawnTestRenderer {
        public:
        // `meshes` donne la pelouse (GetLawnTest) et les données de l'image ; il doit vivre plus longtemps.
        LawnTestRenderer(RHI::Device& device, const MeshRenderer& meshes, RHI::Format colorFormat, RHI::Format motionFormat,
                         RHI::Format depthFormat);
        ~LawnTestRenderer();

        LawnTestRenderer(const LawnTestRenderer&) = delete;
        LawnTestRenderer& operator=(const LawnTestRenderer&) = delete;

        // Après MeshRenderer::Prepare.
        void Prepare(std::uint32_t frameIndex);
        bool IsActive() const { return m_active; } // une pelouse à dessiner à cette image
        // Hors d'une passe, avant les dessins : brins à refaire, puis choix des cases.
        void Compute(RHI::CommandList& commands, std::uint32_t frameIndex);
        // Dans la passe « G-buffer », les brins avant le sol qu'ils cachent.
        void DrawBlades(RHI::CommandList& commands, std::uint32_t frameIndex) const;
        // Pelouse à plat seulement : une planète a son sol.
        bool HasGround() const { return m_active && !m_planet; }
        void DrawGround(RHI::CommandList& commands, std::uint32_t frameIndex) const;

        struct Stats
        {
            std::uint32_t patches = 0;
            std::uint32_t triangles = 0; // des brins
        };
        // Deux images plus tôt.
        Stats GetStats() const { return m_stats; }

        private:
        static constexpr std::uint32_t Lods = 12; // LawnLods dans Lawn.slang

        // Ce dont dépendent les brins d'un carré.
        struct BladeSettings
        {
            std::uint32_t variants = 0;
            std::uint32_t blades = 0;
            float patchSize = 0.0f; // m
            float height = 0.0f;
            float width = 0.0f;
            float disorder = 0.0f;
            float tuftBlades = 0.0f;
            float tuftRadius = 0.0f;

            bool operator==(const BladeSettings&) const = default;
        };
        struct Frame
        {
            std::unique_ptr<RHI::Buffer> data;  // LawnFrame
            std::unique_ptr<RHI::Buffer> stats; // copie des commandes, relue par le CPU
            std::unique_ptr<RHI::BindGroup> group;
            // Planète : le même groupe, plus une page de tuiles (emplacement 0) ; faits à leur première utilisation.
            std::vector<std::unique_ptr<RHI::BindGroup>> pages;
            const RHI::Buffer* instances = nullptr; // celui que désignent les groupes
            bool counted = false;
        };

        std::expected<void, std::string> CreateResources();
        std::expected<void, std::string> ReserveInstances(std::uint32_t perLod, std::uint64_t instanceBytes);
        std::unique_ptr<RHI::BindGroup> CreateGroup(const Frame& frame) const;
        std::expected<void, std::string> PreparePages(Frame& frame);
        void Bind(RHI::CommandList& commands, std::uint32_t frameIndex) const;

        RHI::Device& m_device;
        const MeshRenderer& m_meshes;
        RHI::Format m_colorFormat;
        RHI::Format m_motionFormat;
        RHI::Format m_depthFormat;

        std::unique_ptr<RHI::BindGroupLayout> m_layout;
        std::unique_ptr<RHI::Pipeline> m_makeBlades;
        std::unique_ptr<RHI::Pipeline> m_clear;
        std::unique_ptr<RHI::Pipeline> m_cull;
        std::unique_ptr<RHI::Pipeline> m_stored;         // LawnTestMethod::Stored
        std::unique_ptr<RHI::Pipeline> m_direct;         // LawnTestMethod::Direct
        std::unique_ptr<RHI::Pipeline> m_storedGeometry; // sans pixels (MeshRenderer::IsGroundGeometryOnly)
        std::unique_ptr<RHI::Pipeline> m_directGeometry;
        std::unique_ptr<RHI::Pipeline> m_ground;
        std::unique_ptr<RHI::Pipeline> m_planetCull;
        std::unique_ptr<RHI::Pipeline> m_planetBlades;
        std::unique_ptr<RHI::Pipeline> m_planetGeometry;
        std::unique_ptr<RHI::Buffer> m_blades;
        std::unique_ptr<RHI::Buffer> m_commands;
        std::unique_ptr<RHI::Buffer> m_instances;
        std::unique_ptr<RHI::Buffer> m_bladeIndices; // brins de 3, 2 puis 1 segments
        std::unique_ptr<RHI::Buffer> m_groundIndices;
        std::array<Frame, RHI::FramesInFlight> m_frames;

        std::uint32_t m_instancesPerLod = 0;
        std::uint32_t m_cells = 0;
        BladeSettings m_settings; // voulus à cette image
        BladeSettings m_made;     // ceux des brins en mémoire
        LawnTestMethod m_method = LawnTestMethod::Stored;
        bool m_ready = false;
        bool m_failed = false; // déjà signalé au journal
        bool m_active = false;
        bool m_planet = false; // posée sur les tuiles d'une planète à cette image
        Stats m_stats;
    };
}
