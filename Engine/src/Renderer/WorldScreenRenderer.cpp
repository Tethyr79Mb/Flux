#include "Renderer/WorldScreenRenderer.hpp"

#include "Flux/Core/Log.hpp"
#include "Renderer/OverlayRenderer.hpp"
#include "Scene/Photometry.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace Flux {
    namespace {
        // Taille minimale du buffer des sommets des écrans : évite de réallouer pour quelques lignes de plus.
        constexpr std::uint64_t MinBufferSize = 64 * 1024;
    }

    Math::Vector2i WorldScreenRenderer::GetPixelSize(const WorldScreenComponent& screen) {
        const std::int32_t rows = std::clamp(screen.resolution, MinResolution, MaxResolution);
        const float width = std::max(screen.width, 1.0e-3f);
        const float height = std::max(screen.height, 1.0e-3f);
        const auto columns = static_cast<std::int32_t>(std::lround(static_cast<float>(rows) * width / height));
        return {std::clamp(columns, MinResolution, MaxResolution), rows};
    }

    ModelData WorldScreenRenderer::BuildQuad(const WorldScreenComponent& screen) {
        ModelData quad;
        const float x = 0.5f * std::max(screen.width, 1.0e-3f);
        const float y = 0.5f * std::max(screen.height, 1.0e-3f);
        const Math::Vector3f normal{0.0f, 0.0f, 1.0f};
        quad.vertices = {{{-x, -y, 0.0f}, normal, {0.0f, 1.0f}},
                         {{x, -y, 0.0f}, normal, {1.0f, 1.0f}},
                         {{x, y, 0.0f}, normal, {1.0f, 0.0f}},
                         {{-x, y, 0.0f}, normal, {0.0f, 0.0f}}};
        quad.indices = {0, 1, 2, 0, 2, 3};
        quad.primitives.push_back({0, 6, 0});
        // Vitre sombre et lisse : noire éteinte, elle reflète le cockpit ; l'interface est sa lumière propre. L'image
        // émissive (1 x 1 blanche ici) est remplacée par la texture de l'écran une fois envoyée.
        ModelMaterial& material = quad.materials.emplace_back();
        material.name = "écran";
        material.baseColor = {0.01f, 0.01f, 0.01f, 1.0f};
        material.metallic = 0.0f;
        material.roughness = std::clamp(screen.roughness, 0.0f, 1.0f);
        const float luminance = Photometry::FromNits(std::max(screen.luminance, 0.0f));
        material.emissive = {luminance, luminance, luminance, 1.0f};
        material.emissiveImage = 0;
        quad.images.push_back({{1, 1}, {255, 255, 255, 255}});
        quad.bounds = {{-x, -y, 0.0f}, {x, y, 0.0f}};
        PrepareModel(quad);
        return quad;
    }

    WorldScreenRenderer::~WorldScreenRenderer() {
        for (auto& [entity, screen] : m_screens) {
            Retire(std::move(screen.current));
            Retire(std::move(screen.next));
        }
    }

    std::unique_ptr<WorldScreenRenderer::Version> WorldScreenRenderer::Create(const WorldScreenComponent& screen, const Key& key) {
        RHI::Device& device = m_models.GetDevice();
        const RHI::Extent extent{static_cast<std::uint32_t>(key.pixels.x), static_cast<std::uint32_t>(key.pixels.y)};
        // Mips jusqu'à 1 pixel : un écran vu de loin ou de biais ne scintille pas.
        const auto levels = static_cast<std::uint32_t>(std::bit_width(static_cast<std::uint32_t>(std::max(key.pixels.x, key.pixels.y))));
        auto texture = device.CreateRenderTarget(Format, extent, true, false, levels);
        if (!texture) {
            Log::Warning("Écran dans la scène : {}", texture.error());
            return nullptr;
        }
        auto uploaded = m_models.UploadGenerated(BuildQuad(screen), "écran");
        if (!uploaded) {
            Log::Warning("Écran dans la scène : {}", uploaded.error());
            return nullptr;
        }
        auto version = std::make_unique<Version>();
        version->key = key;
        version->texture = std::move(*texture);
        version->model = std::move(uploaded->model);
        version->ticket = uploaded->ticket;
        if (version->model.resources.imageCount == 0) {
            Log::Warning("Écran dans la scène : table des images pleine");
            Retire(std::move(version));
            return nullptr;
        }
        // Le rectangle n'est pas encore dessiné : sa case peut changer d'image sans attendre le GPU.
        m_models.SetImage(version->model.resources.firstImage, *version->texture);
        return version;
    }

    void WorldScreenRenderer::Retire(std::unique_ptr<Version> version) {
        if (!version) {
            return;
        }
        m_models.RetireGenerated(std::move(version->model));
        m_models.GetDevice().Retire([texture = std::move(version->texture)] {});
    }

    UI::DrawList* WorldScreenRenderer::BeginScreen(Entity entity) {
        Screen& screen = m_screens[entity];
        screen.seen = true;
        const Version* target = Target(screen);
        if (target && target->drawn && !screen.wasVisible) {
            return nullptr;
        }
        if (!screen.list) {
            screen.list = std::make_unique<UI::DrawList>(m_font);
        }
        screen.list->Clear();
        screen.filled = true;
        return screen.list.get();
    }

    const GpuModel* WorldScreenRenderer::Find(Entity entity, const WorldScreenComponent& component) {
        Screen& screen = m_screens[entity];
        screen.seen = true;
        const Key key{GetPixelSize(component), component.width, component.height, component.luminance, component.roughness};
        const Version* newest = Target(screen);
        if ((!newest || !(newest->key == key)) && screen.failed != key) {
            // Un seul remplacement en route : un réglage glissé dans l'inspecteur ne crée que la dernière version.
            Retire(std::move(screen.next));
            std::unique_ptr<Version> created = Create(component, key);
            screen.failed = created ? std::nullopt : std::optional<Key>(key);
            if (screen.current) {
                screen.next = std::move(created);
            } else {
                screen.current = std::move(created);
            }
        }
        if (screen.next && screen.next->drawn && m_models.GetDevice().IsUploadReady(screen.next->ticket)) {
            Retire(std::move(screen.current));
            screen.current = std::move(screen.next);
        }
        const Version* current = screen.current.get();
        if (!current || !current->drawn || !m_models.GetDevice().IsUploadReady(current->ticket)) {
            return nullptr;
        }
        return &current->model;
    }

    void WorldScreenRenderer::SetVisible(Entity entity) {
        if (const auto found = m_screens.find(entity); found != m_screens.end()) {
            found->second.visible = true;
        }
    }

    bool WorldScreenRenderer::Upload(std::uint32_t frameIndex) {
        m_frameIndex = frameIndex;
        m_pendingCount = 0;
        std::uint64_t vertices = 0;
        for (auto& [entity, screen] : m_screens) {
            Version* target = Target(screen);
            // Dans le champ, ou jamais remplie (une version neuve, pas encore montrée, attend sa première image). Une
            // liste vide aussi : l'écran sans interface reste une vitre noire.
            screen.pending = screen.filled && target && (screen.visible || !target->drawn);
            if (screen.pending) {
                screen.firstVertex = static_cast<std::uint32_t>(vertices);
                vertices += screen.list->GetVertices().size();
                ++m_pendingCount;
            }
        }
        if (m_pendingCount == 0) {
            return true;
        }
        const std::uint64_t bytes = vertices * sizeof(UI::Vertex);
        std::unique_ptr<RHI::Buffer>& buffer = m_buffers[frameIndex];
        if (!buffer || buffer->GetSize() < bytes) {
            auto grown = m_models.GetDevice().CreateBuffer({std::bit_ceil(std::max(bytes, MinBufferSize)), RHI::BufferUsage::Vertex,
                                                            RHI::MemoryType::Upload});
            if (!grown) {
                Log::Error("{}", grown.error());
                m_pendingCount = 0;
                return false;
            }
            buffer = std::move(*grown);
        }
        for (const auto& [entity, screen] : m_screens) {
            if (screen.pending) {
                const std::span<const UI::Vertex> list = screen.list->GetVertices();
                buffer->Write(list.data(), list.size_bytes(), screen.firstVertex * sizeof(UI::Vertex));
            }
        }
        return true;
    }

    void WorldScreenRenderer::Draw(RHI::CommandList& commands, const OverlayRenderer& overlay, std::uint32_t frameIndex) {
        const RHI::Buffer* vertices = m_buffers[frameIndex].get();
        if (m_pendingCount == 0 || !vertices) {
            return;
        }
        for (auto& [entity, screen] : m_screens) {
            if (!screen.pending) {
                continue;
            }
            Version& target = *Target(screen);
            const RHI::Extent extent{static_cast<std::uint32_t>(target.key.pixels.x), static_cast<std::uint32_t>(target.key.pixels.y)};
            commands.Use(*target.texture, RHI::TextureAccess::ColorTarget, true);
            commands.BeginRenderPass({.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}, .colorTarget = target.texture.get()});
            overlay.DrawScreen(commands, *vertices, screen.firstVertex, *screen.list, extent);
            commands.EndRenderPass();
            commands.GenerateMipmaps(*target.texture); // la laisse lisible
            target.drawn = true;
        }
    }

    void WorldScreenRenderer::EndFrame() {
        for (auto it = m_screens.begin(); it != m_screens.end();) {
            Screen& screen = it->second;
            if (!screen.seen) {
                Retire(std::move(screen.current));
                Retire(std::move(screen.next));
                it = m_screens.erase(it);
                continue;
            }
            screen.wasVisible = screen.visible;
            screen.visible = false;
            screen.filled = false;
            screen.pending = false;
            screen.seen = false;
            ++it;
        }
        m_pendingCount = 0;
    }
}
