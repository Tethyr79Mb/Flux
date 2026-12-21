#pragma once

#include "Flux/Renderer/RHI/RHI.hpp"
#include "Renderer/MeshRenderer.hpp"

#include <expected>
#include <memory>
#include <string>

namespace Flux {
    // Débruiteur des reflets en rayons par NRD de NVIDIA (méthode ReBLUR, reflets seuls), à la place du lissage de
    // RayReflectionRenderer : la passe d'éclairage a tiré un rayon par pixel et écrit sa lumière et son poids ; NRD la
    // moyenne entre voisins et d'une image à l'autre, en suivant l'image réfléchie et le mouvement des objets.
    // NRD (cmake/nrd) donne la liste des calculs à lancer, leurs constantes et leurs textures ; cette classe les lance
    // avec le RHI, entre deux calculs à elle (shaders/ReflectionDenoise.slang) : ranger ses entrées, ajouter son
    // résultat à l'image de la scène. Rien de propre aux cartes NVIDIA : des compute shaders ordinaires.
    // Coût : environ sept calculs par pixel à la taille de rendu, les tuiles sans reflet en rayon écartées ; mémoire,
    // une vingtaine de textures à la taille de rendu (environ 200 Mo en 1440p).
    class ReflectionDenoiser {
        public:
        // Erreur : GPU sans Device::HasDenoiserShaders, ou shaders absents ; le lissage maison reste alors.
        static std::expected<std::unique_ptr<ReflectionDenoiser>, std::string> Create(RHI::Device& device);
        ~ReflectionDenoiser();

        struct Targets
        {
            const RHI::Texture* depth = nullptr;
            const RHI::Texture* normals = nullptr; // G-buffer
            const RHI::Texture* motion = nullptr;  // mouvement propre des objets, écrit par la passe du G-buffer
            const RHI::Texture* rays = nullptr;    // écrites par la passe d'éclairage
            const RHI::Texture* weight = nullptr;
            const RHI::Texture* color = nullptr;   // l'image de la scène, lue puis écrite
        };
        // Après chaque changement de taille des textures (GPU à l'arrêt) : refait aussi celles de NRD.
        std::expected<void, std::string> Bind(const Targets& targets);

        // Hors d'une passe, Targets::color en TextureAccess::Storage et les autres lisibles. preExposure : ce qui a
        // multiplié la lumière des rayons à cette image.
        void Denoise(RHI::CommandList& commands, std::uint32_t frameIndex, const MeshRenderer::RayShadowView& view,
                     const TemporalView& temporal, float preExposure);

        // Caméra qui saute, passe sautée ou reflets coupés : l'historique n'est plus repris à la prochaine image.
        void ResetHistory();
        // NRD a refusé une image (dit au journal) : ne plus appeler Denoise, le lissage maison prend la suite.
        bool HasFailed() const;

        private:
        struct Impl; // les types de NRD n'en sortent pas
        explicit ReflectionDenoiser(std::unique_ptr<Impl> impl);
        std::unique_ptr<Impl> m_impl;
    };
}
