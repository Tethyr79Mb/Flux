#pragma once

#include "Flux/Math/Vector2.hpp"
#include "Flux/Scene/Components/Ship.hpp"
#include "Flux/Scene/Scene.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace Flux {
    struct Camera;

    // Un réacteur à dessiner (ThrusterComponent), relevé par MeshRenderer::Prepare.
    struct ThrusterDraw
    {
        RelativeTransform transform;
        const ThrusterComponent* thruster = nullptr;
        float throttle = 0.0f; // poussée montrée, de 0 (ralenti) à 1, ralenti compris
        float surge = 0.0f;       // Ships::GetSurge
        Math::LinearColor color;  // celle du réacteur, ou en route vers sa couleur de warp
    };

    // Flammes des réacteurs : un volume de gaz lumineux calculé au pixel (shaders/Flame.slang), dans la tuyère et dans
    // la boîte de ce qui en dépasse, après les transparents. Un appel de dessin par flamme (36 sommets, sans buffer) ;
    // le coût est au pixel couvert par la boîte : 6 à 20 pas de trois octaves de bruit chacun.
    class ThrusterRenderer {
        public:
        // `motionFormat` : seconde cible de la passe de la scène (PostRenderer::MotionFormat), laissée telle quelle ;
        // `reactiveFormat` : celui du masque réactif de FSR (PostRenderer::ReactiveFormat).
        static std::expected<std::unique_ptr<ThrusterRenderer>, std::string> Create(RHI::Device& device, RHI::Format colorFormat,
                                                                                     RHI::Format motionFormat,
                                                                                     RHI::Format depthFormat,
                                                                                     RHI::Format reactiveFormat);

        // Flammes de l'image : boîtes relatives à la caméra, celles hors du champ écartées. L'exposition s'applique
        // après, sur toute l'image (PostRenderer). `jitter` : TemporalView::jitter.
        // `noiseFrame` : TemporalView::noiseFrame.
        // `preExposure` : multiplie la lumière écrite dans l'image de la scène (Radiance dans shaders/Mesh.slang).
        void Prepare(std::span<const ThrusterDraw> thrusters, const Camera& camera, float aspect, Math::Vector2f jitter,
                     std::uint32_t noiseFrame, float preExposure);
        // Dans la passe de la scène, après les transparents.
        void Draw(RHI::CommandList& commands) const;
        // En FSR, dans la passe du masque réactif (profondeur de la scène gardée) : la place des mêmes
        // flammes, approchée sans parcourir le gaz (shaders/Flame.slang, fragmentReactive).
        void DrawReactive(RHI::CommandList& commands) const;

        // Diamètre moyen de la sortie de la tuyère (m) : l'unité de ThrusterComponent::reach et depth.
        static float GetDiameter(const ThrusterComponent& thruster);
        // Boîte de ce qui dépasse, dans le repère de l'entité : demi-largeur, demi-hauteur (un peu plus grandes que la
        // tuyère : la flamme remue) et longueur (selon la poussée).
        static Math::Vector3f GetBox(const ThrusterComponent& thruster, float throttle);

        private:
        // Doit correspondre à FlameParams dans shaders/Flame.slang.
        struct FlameParams
        {
            Math::Matrix4f boxToClip;
            std::array<float, 4> camera;
            std::array<float, 4> color;
            std::array<float, 4> size;
            std::array<float, 4> options;
        };
        static_assert(sizeof(FlameParams) == 128);

        // Chemin déjà fait par le gaz d'un réacteur. Additionné d'une image à l'autre : vitesse x temps écoulé ferait
        // défiler tout le passé d'un coup à chaque changement de poussée (flamme affolée pendant l'accélération).
        struct Flow
        {
            Entity entity = NullEntity;
            double distance = 0.0; // diamètres
            double surge = 0.0;    // ThrusterDraw::surge, lissé
            bool drawn = false;    // vu à cette image
        };

        ThrusterRenderer() = default;
        double Advance(const ThrusterDraw& draw, double seconds);
        void Draw(RHI::CommandList& commands, const RHI::Pipeline& pipeline) const;

        std::unique_ptr<RHI::Pipeline> m_pipeline;
        std::unique_ptr<RHI::Pipeline> m_reactive;
        std::vector<FlameParams> m_flames;
        std::vector<Flow> m_flows; // quelques dizaines au plus : cherchés un par un
        std::chrono::steady_clock::time_point m_previous = std::chrono::steady_clock::now();
    };
}
