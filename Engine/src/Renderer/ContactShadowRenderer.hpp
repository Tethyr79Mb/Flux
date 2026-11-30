#pragma once

#include "Flux/Renderer/ContactShadows.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"
#include "Renderer/MeshRenderer.hpp"

#include <expected>
#include <memory>
#include <string>

namespace Flux {
    // Ombres de contact du soleil (shaders/ContactShadows.slang) des pixels du G-buffer, entre sa passe et celle de
    // l'éclairage, qui en multiplie la lumière du soleil : quelques pas vers le soleil dans la profondeur de l'écran.
    // Le bruit change à chaque image : l'anticrénelage temporel en fait la moyenne. Coupée avec les ombres en ray
    // tracing (le renderer ne lance pas sa passe).
    // Coût : Haute, 16 lectures de profondeur par pixel de rendu ; Moyenne, 8. Les pixels lointains (longueur sous deux
    // pixels) et les faces dos au soleil sortent aussitôt.
    class ContactShadowRenderer {
        public:
        static std::expected<std::unique_ptr<ContactShadowRenderer>, std::string> Create(RHI::Device& device);

        // Format du masque (à la taille de rendu) : la part du soleil qui arrive.
        static constexpr RHI::Format MaskFormat = RHI::Format::R8Unorm;
        // Réglages de la scène (composant Ciel).
        struct Settings
        {
            float length = 0.3f;    // m : distance cherchée vers le soleil
            // m : épaisseur supposée des objets vus (derrière, la lumière passe), plus l'avance en profondeur d'un pas
            // (ContactShadows.slang). 0,1 m élargissait l'ombre des barreaux fins et tachait le sol à côté d'une caisse
            // (rayons passés derrière eux, vus sur la RX 7700 XT le 2026-11-30).
            float thickness = 0.03f;
        };
        struct Targets
        {
            const RHI::Texture* depth = nullptr;   // profondeur de la scène
            const RHI::Texture* base = nullptr;    // G-buffer : sorte de matière en alpha
            const RHI::Texture* normals = nullptr; // G-buffer : normales
            const RHI::Texture* mask = nullptr;    // MaskFormat, lu par l'éclairage
        };
        // Après chaque changement de taille des textures (GPU à l'arrêt).
        void Bind(const Targets& targets);

        // Hors d'une passe (le graphe de rendu met les barrières).
        void Compute(RHI::CommandList& commands, const MeshRenderer::RayShadowView& view, const Settings& settings) const;

        void SetQuality(ContactShadowQuality quality) { m_quality = quality; }
        ContactShadowQuality GetQuality() const { return m_quality; }
        bool IsActive() const { return m_quality != ContactShadowQuality::Off; }

        private:
        explicit ContactShadowRenderer(RHI::Device& device) : m_device(device) {}

        RHI::Device& m_device;
        std::unique_ptr<RHI::BindGroupLayout> m_layout;
        std::unique_ptr<RHI::Sampler> m_pointSampler;
        std::unique_ptr<RHI::Pipeline> m_pipeline;
        std::unique_ptr<RHI::BindGroup> m_group;
        RHI::Extent m_extent{};
        ContactShadowQuality m_quality = DefaultContactShadowQuality;
    };
}
