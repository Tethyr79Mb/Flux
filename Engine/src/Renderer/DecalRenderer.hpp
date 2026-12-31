#pragma once

#include "Flux/Renderer/RHI/RHI.hpp"
#include "Flux/Scene/Components/Render.hpp"
#include "Flux/Scene/Scene.hpp"

#include <array>
#include <chrono>
#include <expected>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace Flux {
    struct Camera;
    class MeshRenderer;
    class ModelCache;

    // Décalcomanie de l'image, relevée parmi les entités par MeshRenderer::Prepare.
    struct DecalDraw
    {
        RelativeTransform transform;
        const DecalComponent* decal = nullptr;
    };

    // Décalcomanies (DecalComponent), en décalques projetés (shaders/Decal.slang) : entre la passe « G-buffer » et
    // l'éclairage, une boîte par décalcomanie, toutes en un appel. Leurs pixels retrouvent le point de la scène depuis
    // la profondeur ; sur un modèle opaque dans la boîte et tourné vers son +z, ils mélangent la couleur de base et la
    // matière (métal, rugosité) du G-buffer, et réécrivent ses normales avec le relief de l'image. Une copie des
    // normales et de la sorte de matière (passe d'avant, DrawCopy) sert à les lire.
    // Images : dans la table des images des modèles (ModelCache), lues une fois (sur ce fil, à la première vue) puis
    // relues si leur fichier change (vérifié une fois par seconde).
    // Coût : la copie (12 octets lus et 9 écrits par pixel, seulement s'il y a une décalcomanie en vue), puis les pixels
    // des faces arrière de chaque boîte ; les décalcomanies de moins d'environ 2 pixels sont écartées sur le CPU.
    class DecalRenderer {
        public:
        static constexpr RHI::Format KindFormat = RHI::Format::R8Unorm; // copie de la sorte de matière
        static constexpr std::uint32_t MaxDecals = 4096;

        // Les données de l'image (groupes 0 à 2) et la table des images sont celles de `meshes`, qui doit vivre plus
        // longtemps.
        static std::expected<std::unique_ptr<DecalRenderer>, std::string> Create(RHI::Device& device, MeshRenderer& meshes);
        ~DecalRenderer();

        // Textures du graphe de rendu, à la taille de rendu.
        struct Targets
        {
            const RHI::Texture* depth = nullptr;
            const RHI::Texture* base = nullptr;        // G-buffer, lu par la copie
            const RHI::Texture* normals = nullptr;     // G-buffer, lu par la copie
            const RHI::Texture* normalsCopy = nullptr; // écrites par la copie, lues par la passe
            const RHI::Texture* kindCopy = nullptr;
        };
        // Après chaque changement de taille des textures (GPU à l'arrêt).
        void Bind(const Targets& targets);

        // Après Device::BeginFrame (le buffer de l'image frameIndex est libre) : boîtes en vue et leurs images.
        void Prepare(std::span<const DecalDraw> decals, const Camera& camera, const std::filesystem::path& assetsDirectory,
                     std::uint32_t frameIndex);
        bool IsEmpty() const { return m_count == 0; }

        // Dans une passe sur les normales et la sorte de matière copiées (cibles 0 et 1).
        void DrawCopy(RHI::CommandList& commands) const;
        // Dans une passe sur la couleur de base, les normales et la matière du G-buffer (gardées). nearPlane : celui de
        // la caméra.
        void Draw(RHI::CommandList& commands, std::uint32_t frameIndex, float nearPlane) const;

        private:
        DecalRenderer(RHI::Device& device, MeshRenderer& meshes, ModelCache& models)
            : m_device(device), m_meshes(meshes), m_models(models) {}

        // Doit correspondre à DecalData dans shaders/Decal.slang.
        struct DecalData
        {
            std::array<std::array<float, 4>, 3> toBox;   // lignes : relatif à la caméra -> boîte de -0,5 à 0,5
            std::array<std::array<float, 4>, 3> toWorld; // lignes : boîte -> relatif à la caméra
            std::array<float, 4> tint;                   // rgb ; a : opacité de la couleur
            std::array<float, 4> surface;                // métal, rugosité, opacité de la matière, force du relief
            std::uint32_t colorImage = 0;
            std::uint32_t normalImage = 0;
            std::array<std::uint32_t, 2> padding{};
        };
        static_assert(sizeof(DecalData) == 144);

        // Image d'un fichier dans la table des modèles.
        struct Image
        {
            std::unique_ptr<RHI::Texture> texture;
            std::uint32_t slot = 0; // 0 : pas chargée (case blanche)
            std::filesystem::file_time_type writeTime{};
            std::chrono::steady_clock::time_point checked{};
        };
        // Case de l'image (0 : vide, absente ou illisible).
        std::uint32_t GetImage(const std::filesystem::path& assetsDirectory, const std::string& file, bool normals);
        void Load(const std::filesystem::path& path, bool normals, Image& image);
        void Retire(Image& image);

        RHI::Device& m_device;
        MeshRenderer& m_meshes;
        ModelCache& m_models;
        std::unique_ptr<RHI::BindGroupLayout> m_layout;
        std::unique_ptr<RHI::BindGroupLayout> m_copyLayout;
        std::unique_ptr<RHI::Sampler> m_pointSampler;
        std::unique_ptr<RHI::Pipeline> m_pipeline;
        std::unique_ptr<RHI::Pipeline> m_copyPipeline;
        std::array<std::unique_ptr<RHI::BindGroup>, RHI::FramesInFlight> m_groups;
        std::unique_ptr<RHI::BindGroup> m_copyGroup;
        std::array<std::unique_ptr<RHI::Buffer>, RHI::FramesInFlight> m_buffers;
        std::unordered_map<std::string, Image> m_images; // chemin (« | n » pour des normales)
        std::vector<DecalData> m_data;                   // de l'image, gardé : pas d'allocation
        std::uint32_t m_count = 0;
    };
}
