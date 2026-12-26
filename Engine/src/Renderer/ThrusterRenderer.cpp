#include "Renderer/ThrusterRenderer.hpp"

#include "Flux/Graphics/Camera.hpp"
#include "Flux/Platform/Filesystem.hpp"
#include "Renderer/TemporalView.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace Flux {
    namespace {
        // Boîte un peu plus large que la tuyère : les bords de la flamme remuent au-delà (voir Emission dans
        // shaders/Flame.slang, qui reçoit la sortie de la tuyère dans la boîte : 1 / BoxMargin).
        constexpr float BoxMargin = 1.25f;
        // Boîte au ralenti, en part de sa longueur à fond : elle doit seulement couvrir l'ouverture de la tuyère.
        constexpr float IdleLength = 0.35f;
        // Boîte la plus courte, en diamètres : l'ouverture se voit à travers elle, même flamme cloisonnée.
        constexpr float MinReach = 0.1f;
        // Boîte plus longue que le dépassement réglé : la plupart des langues finissent vers lui, les plus longues vont
        // jusqu'au bout (voir Emission dans shaders/Flame.slang).
        constexpr float TongueRoom = 1.65f;
        // Vitesse du gaz (diamètres par seconde) à vitesse constante, et quand le vaisseau accélère, en boost ou en mode
        // voyage (Bruno, 2026-12-26). Elle monte vite et retombe lentement : de petits coups d'accélérateur ne
        // l'agitent pas.
        constexpr double CruiseGasSpeed = 5.0;
        constexpr double SurgeGasSpeed = 11.0;
        constexpr double SurgeRise = 8.0; // 1/s
        constexpr double SurgeFall = 2.0;
        // Le chemin du gaz repart à zéro après cette longueur (une demi-heure au plus vite) : en float, il
        // perdrait sa précision.
        constexpr double FlowWrap = 20000.0;
        // Vue restée sans image (fenêtre réduite) : le gaz n'avance pas de tout ce temps d'un coup.
        constexpr double LongestFrame = 0.1;
        constexpr std::uint32_t NoiseFrames = 64; // le décalage des pas se répète après autant d'images
    }

    std::expected<std::unique_ptr<ThrusterRenderer>, std::string> ThrusterRenderer::Create(RHI::Device& device, RHI::Format colorFormat,
                                                                                            RHI::Format motionFormat,
                                                                                            RHI::Format depthFormat,
                                                                                            RHI::Format reactiveFormat) {
        std::unique_ptr<ThrusterRenderer> renderer(new ThrusterRenderer());
        // Caché par ce qui est devant (test de profondeur), sans cacher ce qui est derrière (pas d'écriture). Les
        // deux faces : caméra dans la boîte, seules celles du fond sont vues (le shader garde celles où le rayon
        // entre dans la boîte, ou en sort quand il part de dedans).
        RHI::PipelineDesc desc;
        desc.shaderPath = Platform::GetExecutableDirectory() / "shaders" / "Flame.spv";
        desc.pushConstantsSize = sizeof(FlameParams);
        desc.colorFormat = colorFormat;
        desc.extraColors[0].format = motionFormat; // transparentes : le mouvement reste celui de ce qui est derrière
        desc.depthFormat = depthFormat;
        desc.depthTest = true;
        desc.depthWrite = false;
        desc.depthCompare = RHI::CompareOp::GreaterOrEqual;
        desc.blend = RHI::BlendMode::Premultiplied; // lumière ajoutée, sauf dans la tuyère, dont elle cache le fond
        auto pipeline = device.CreatePipeline(desc);
        if (!pipeline) {
            return std::unexpected(pipeline.error());
        }
        renderer->m_pipeline = std::move(*pipeline);
        desc.fragmentEntryPoint = "fragmentReactive";
        desc.blend = RHI::BlendMode::Additive;
        desc.colorFormat = reactiveFormat;
        desc.extraColors[0].format = RHI::Format::Undefined;
        auto reactive = device.CreatePipeline(desc);
        if (!reactive) {
            return std::unexpected(reactive.error());
        }
        renderer->m_reactive = std::move(*reactive);
        return renderer;
    }

    float ThrusterRenderer::GetDiameter(const ThrusterComponent& thruster) {
        return std::sqrt(std::max(thruster.width, 0.01f) * std::max(thruster.height, 0.01f));
    }

    Math::Vector3f ThrusterRenderer::GetBox(const ThrusterComponent& thruster, float throttle) {
        const float reach = std::max(thruster.reach * TongueRoom, MinReach) * (IdleLength + (1.0f - IdleLength) * std::clamp(throttle, 0.0f, 1.0f));
        return {0.5f * std::max(thruster.width, 0.01f) * BoxMargin, 0.5f * std::max(thruster.height, 0.01f) * BoxMargin,
                GetDiameter(thruster) * reach};
    }

    void ThrusterRenderer::Prepare(std::span<const ThrusterDraw> thrusters, const Camera& camera, float aspect,
                                   Math::Vector2f jitter, std::uint32_t noiseFrame, float preExposure) {
        m_flames.clear();
        const Math::Matrix4f viewProjection = Jittered(camera.GetProjectionMatrix(aspect) * camera.GetViewMatrix(), jitter);
        const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
        const double seconds = std::clamp(std::chrono::duration<double>(now - m_previous).count(), 0.0, LongestFrame);
        m_previous = now;
        for (Flow& flow : m_flows) {
            flow.drawn = false;
        }
        const Math::Vector3f forward = camera.GetForward();
        for (const ThrusterDraw& draw : thrusters) {
            const ThrusterComponent& thruster = *draw.thruster;
            const float throttle = std::clamp(draw.throttle, 0.0f, 1.0f);
            const double flow = Advance(draw, seconds);
            if (thruster.intensity <= 0.0f) {
                continue;
            }
            const RelativeTransform& transform = draw.transform;
            const Math::Vector3f box = GetBox(thruster, throttle);
            const Math::Vector3f scale{std::abs(transform.scale.x), std::abs(transform.scale.y), std::abs(transform.scale.z)};
            const Math::Vector3f meters{box.x * scale.x, box.y * scale.y, box.z * scale.z};
            if (meters.x < 1.0e-4f || meters.y < 1.0e-4f || meters.z < 1.0e-4f) {
                continue;
            }
            // Derrière la caméra (la sphère de la boîte en entier) : rien à dessiner.
            const Math::Vector3f position(transform.position);
            const Math::Vector3f center = position + transform.rotation.Rotate(Math::Vector3f{0.0f, 0.0f, 0.5f * meters.z});
            if (Math::Dot(center, forward) < -Math::Length(Math::Vector3f{meters.x, meters.y, 0.5f * meters.z})) {
                continue;
            }
            // Repère normalisé : la boîte de -1 à 1 en x et y, de 0 à 1 en z (voir shaders/Flame.slang).
            const Math::Matrix4f boxToWorld = Math::Matrix4f::Translation(position) * transform.rotation.ToMatrix()
                                            * Math::Matrix4f::Scale(Math::Vector3f{box.x * transform.scale.x, box.y * transform.scale.y,
                                                                                    box.z * transform.scale.z});
            const Math::Vector3f local = transform.rotation.Conjugate().Rotate(-position);
            const auto divide = [](float value, float size) { return value / (std::abs(size) > 1.0e-12f ? size : 1.0e-12f); };
            const Math::Vector3f cameraInBox{divide(local.x, box.x * transform.scale.x), divide(local.y, box.y * transform.scale.y),
                                             divide(local.z, box.z * transform.scale.z)};
            // Nettement plus sombre au ralenti : de derrière, l'accélération se voit d'abord à la lumière.
            const float brightness = thruster.intensity * (0.6f + 0.4f * throttle);
            const std::uint32_t seed = static_cast<std::uint32_t>(transform.entity) * 0x9e3779b9u;
            m_flames.push_back({viewProjection * boxToWorld,
                                {cameraInBox.x, cameraInBox.y, cameraInBox.z, static_cast<float>(flow)},
                                {draw.color.r * brightness, draw.color.g * brightness, draw.color.b * brightness, throttle},
                                {meters.x, meters.y, meters.z, 1.0f / BoxMargin},
                                {std::bit_cast<float>(seed), static_cast<float>(noiseFrame % NoiseFrames), preExposure, std::max(thruster.depth, 0.05f)}});
        }
        std::erase_if(m_flows, [](const Flow& flow) { return !flow.drawn; }); // réacteurs disparus de la scène
    }

    double ThrusterRenderer::Advance(const ThrusterDraw& draw, double seconds) {
        auto flow = std::ranges::find(m_flows, draw.transform.entity, &Flow::entity);
        if (flow == m_flows.end()) {
            flow = m_flows.insert(m_flows.end(), Flow{.entity = draw.transform.entity});
        }
        flow->drawn = true;
        const double change = static_cast<double>(draw.surge) - flow->surge;
        flow->surge += change * std::min(1.0, seconds * (change > 0.0 ? SurgeRise : SurgeFall));
        flow->distance = std::fmod(flow->distance + std::lerp(CruiseGasSpeed, SurgeGasSpeed, flow->surge) * seconds, FlowWrap);
        return flow->distance;
    }

    void ThrusterRenderer::Draw(RHI::CommandList& commands) const {
        Draw(commands, *m_pipeline);
    }

    void ThrusterRenderer::DrawReactive(RHI::CommandList& commands) const {
        Draw(commands, *m_reactive);
    }

    void ThrusterRenderer::Draw(RHI::CommandList& commands, const RHI::Pipeline& pipeline) const {
        if (m_flames.empty()) {
            return;
        }
        commands.BindPipeline(pipeline);
        for (const FlameParams& flame : m_flames) {
            commands.PushConstants(&flame, sizeof(flame));
            commands.Draw(36, 0);
        }
    }
}
