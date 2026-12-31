#include "Renderer/OverlayRenderer.hpp"

#include "Renderer/WorldScreenRenderer.hpp"

#include "Flux/Assets/Image.hpp"
#include "Flux/Core/Log.hpp"
#include "Flux/Platform/Filesystem.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>

namespace Flux {
    namespace {
        // Doit correspondre à OverlayParams dans shaders/Overlay.slang.
        struct OverlayParams
        {
            float screenSize[2];
            float atlasSize[2];
            float distanceRange;
            float mode; // 0 : atlas MSDF ; 1 : image
        };

        // Images et polices chargées au plus : un groupe chacune, réservés d'avance.
        constexpr std::uint32_t MaxTextures = 256;
        // Intervalle entre deux vérifications de la date d'un fichier d'image (rechargé s'il a changé) :
        // assez court pour voir une retouche aussitôt, assez long pour ne pas interroger le disque à chaque image.
        constexpr std::chrono::milliseconds TextureCheckInterval{1000};
        // Taille minimale d'un vertex buffer d'overlay : évite de réallouer pour quelques caractères de plus.
        constexpr std::uint64_t MinBufferSize = 64 * 1024;
    }

    std::expected<std::unique_ptr<OverlayRenderer>, std::string> OverlayRenderer::Create(RHI::Device& device, RHI::Format colorFormat,
                                                                                         RHI::Format depthFormat,
                                                                                         const std::filesystem::path& fontPath) {
        std::unique_ptr<OverlayRenderer> overlay(new OverlayRenderer(device));
        // Police choisie par le programme, sinon (absente ou abîmée) Arimo : une police manquante ne bloque jamais.
        // Pictogrammes de l'éditeur dans le même atlas : rien de plus à envoyer ni à dessiner.
        const std::filesystem::path fonts = Platform::GetExecutableDirectory() / "assets" / "fonts";
        const UI::FontAtlasSettings settings{.icons = fonts / "Icons.ttf"};
        std::expected<std::unique_ptr<UI::Font>, std::string> font = std::unexpected(std::string());
        if (!fontPath.empty()) {
            font = UI::Font::Load(fontPath, settings);
            if (!font) {
                Log::Warning("police de l'interface illisible ({}) : Arimo à la place", font.error());
            }
        }
        if (!font) {
            font = UI::Font::Load(fonts / "Arimo.ttf", settings);
        }
        if (!font) {
            return std::unexpected(font.error());
        }
        overlay->m_font = std::move(*font);
        overlay->m_drawList = std::make_unique<UI::DrawList>(*overlay->m_font);

        // UNORM et pas SRGB : l'atlas contient des distances, pas des couleurs.
        const Math::Vector2i atlasSize = overlay->m_font->GetAtlasSize();
        auto atlas = device.CreateTexture(RHI::Format::RGBA8Unorm,
                                          {static_cast<std::uint32_t>(atlasSize.x), static_cast<std::uint32_t>(atlasSize.y)},
                                          overlay->m_font->GetAtlasPixels());
        if (!atlas) {
            return std::unexpected(atlas.error());
        }
        overlay->m_atlas = std::move(*atlas);

        // Filtrage linéaire obligatoire : le MSDF reconstruit le contour entre les texels. Convient aussi aux images.
        auto sampler = device.CreateSampler({.filter = RHI::Filter::Linear, .mipFilter = RHI::Filter::Nearest,
                                             .address = RHI::AddressMode::ClampToEdge});
        if (!sampler) {
            return std::unexpected(sampler.error());
        }
        overlay->m_sampler = std::move(*sampler);

        // L'atlas, puis les images.
        constexpr RHI::Binding binding{0, RHI::BindingType::Texture, RHI::ShaderStage::Fragment};
        auto layout = device.CreateBindGroupLayout({.bindings = {&binding, 1}, .maxGroups = 1 + MaxTextures});
        if (!layout) {
            return std::unexpected(layout.error());
        }
        overlay->m_layout = std::move(*layout);
        std::unique_ptr<RHI::BindGroup> atlasGroup = device.CreateBindGroup(*overlay->m_layout);
        if (!atlasGroup) {
            return std::unexpected("allocation du groupe de l'atlas");
        }
        atlasGroup->SetTexture(0, *overlay->m_atlas, *overlay->m_sampler);
        overlay->m_groups.push_back(std::move(atlasGroup)); // UI::FontTexture
        overlay->m_params.push_back({{static_cast<float>(atlasSize.x), static_cast<float>(atlasSize.y)},
                                     overlay->m_font->GetDistanceRange(), 0.0f});

        const RHI::VertexBufferLayout vertexBuffer{0, sizeof(UI::Vertex)};
        const std::array attributes{
            RHI::VertexAttribute{0, 0, RHI::Format::RG32Float, offsetof(UI::Vertex, position)},
            RHI::VertexAttribute{1, 0, RHI::Format::RG32Float, offsetof(UI::Vertex, uv)},
            RHI::VertexAttribute{2, 0, RHI::Format::RGBA32Float, offsetof(UI::Vertex, color)},
            RHI::VertexAttribute{3, 0, RHI::Format::RGBA32Float, offsetof(UI::Vertex, local)}, // local, feather, shadowOffset
            RHI::VertexAttribute{4, 0, RHI::Format::RGBA32Float, offsetof(UI::Vertex, shape)},
            RHI::VertexAttribute{5, 0, RHI::Format::R32Float, offsetof(UI::Vertex, depth)},
        };
        const RHI::BindGroupLayout* layouts[] = {overlay->m_layout.get()};
        RHI::PipelineDesc desc;
        desc.shaderPath = Platform::GetExecutableDirectory() / "shaders" / "Overlay.spv";
        desc.vertexBuffers = {&vertexBuffer, 1};
        desc.vertexAttributes = attributes;
        desc.bindGroupLayouts = layouts;
        desc.pushConstantsSize = sizeof(OverlayParams);
        desc.colorFormat = colorFormat;
        desc.depthFormat = depthFormat; // l'overlay passe par-dessus tout : pas de test de profondeur
        desc.blend = RHI::BlendMode::Alpha;
        auto pipeline = device.CreatePipeline(desc);
        if (!pipeline) {
            return std::unexpected(pipeline.error());
        }
        overlay->m_pipeline = std::move(*pipeline);
        // Écrans de la scène : même shader, vers leur texture sRGB (le GPU encode, comme pour la fenêtre).
        desc.colorFormat = WorldScreenRenderer::Format;
        desc.depthFormat = RHI::Format::Undefined;
        auto screenPipeline = device.CreatePipeline(desc);
        if (!screenPipeline) {
            return std::unexpected(screenPipeline.error());
        }
        overlay->m_screenPipeline = std::move(*screenPipeline);
        return overlay;
    }

    // Lit le fichier et remplace l'image de la texture ; en cas d'échec, l'ancienne image (s'il y en a une) reste.
    void OverlayRenderer::Reload(const std::filesystem::path& path, Texture& texture) {
        auto pixels = LoadImageFile(path);
        if (!pixels) {
            Log::Warning("image {}", pixels.error());
            return;
        }
        Store(*pixels, texture, Platform::ToUtf8(path));
    }

    // Envoie l'image au GPU dans la texture (nouvelle ou déjà utilisée) ; name sert aux messages d'erreur.
    void OverlayRenderer::Store(const ImageData& pixels, Texture& texture, std::string_view name) {
        // Avant la texture : une texture envoyée doit vivre jusqu'à la fin de la prochaine image.
        if (texture.id == UI::FontTexture && m_groups.size() > MaxTextures) {
            Log::Warning("plus de {} images chargées, {} ignorée", MaxTextures, name);
            return;
        }
        // SRGB : les couleurs d'une image sont en sRGB, le GPU les ramène en linéaire à la lecture.
        auto image = m_device.CreateTexture(RHI::Format::RGBA8Srgb,
                                            {static_cast<std::uint32_t>(pixels.size.x), static_cast<std::uint32_t>(pixels.size.y)},
                                            pixels.rgba);
        if (!image) {
            Log::Error("image {} : {}", name, image.error());
            return;
        }
        if (texture.id == UI::FontTexture) {
            if (!AddGroup(texture.id, {}, name)) {
                return;
            }
        } else {
            // Rechargement (fichier retouché) : les images en vol dessinent peut-être encore l'ancienne image,
            // et un groupe ne se modifie pas pendant qu'il sert. Rare : attendre le GPU suffit.
            m_device.WaitIdle();
        }
        texture.image = std::move(*image);
        texture.size = pixels.size;
        m_groups[texture.id]->SetTexture(0, *texture.image, *m_sampler);
    }

    std::optional<UI::TextureId> OverlayRenderer::AddTarget() {
        UI::TextureId id = UI::FontTexture;
        if (!AddGroup(id, {}, "image d'une vue")) {
            return std::nullopt;
        }
        return id;
    }

    void OverlayRenderer::BindTarget(UI::TextureId id, const RHI::Texture& texture) {
        m_groups[id]->SetTexture(0, texture, *m_sampler);
    }

    RHI::BindGroup* OverlayRenderer::AddGroup(UI::TextureId& id, const GroupParams& params, std::string_view name) {
        if (m_groups.size() > MaxTextures) {
            Log::Warning("plus de {} images et polices chargées, {} ignorée", MaxTextures, name);
            return nullptr;
        }
        std::unique_ptr<RHI::BindGroup> group = m_device.CreateBindGroup(*m_layout);
        if (!group) {
            return nullptr;
        }
        id = static_cast<UI::TextureId>(m_groups.size());
        m_groups.push_back(std::move(group));
        m_params.push_back(params);
        return m_groups.back().get();
    }

    std::optional<UI::FontRef> OverlayRenderer::LoadFont(const std::filesystem::path& path) {
        auto [found, created] = m_fonts.try_emplace(Platform::ToGenericUtf8(path.lexically_normal()));
        LoadedFont& loaded = found->second;
        if (created) {
            // L'atlas se construit sur le processeur (0,3 à 0,5 s) : sur un autre fil, pour ne pas figer l'image.
            // Font::Load a sa propre bibliothèque FreeType, rien n'est partagé. Une seule tentative : un fichier qui
            // manque n'est pas relu à chaque image.
            loaded.pending = std::async(std::launch::async, [path] { return UI::Font::Load(path); });
            ++m_fontsLoading;
        }
        if (loaded.pending.valid()) {
            if (loaded.pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                return std::nullopt;
            }
            --m_fontsLoading;
            Install(loaded, loaded.pending.get(), Platform::ToUtf8(path));
        }
        if (loaded.id == UI::FontTexture) {
            return std::nullopt;
        }
        return UI::FontRef{loaded.font.get(), loaded.id};
    }

    void OverlayRenderer::Install(LoadedFont& loaded, std::expected<std::unique_ptr<UI::Font>, std::string> font,
                                  std::string_view name) {
        if (!font) {
            Log::Warning("police {}", font.error());
            return;
        }
        const Math::Vector2i size = (*font)->GetAtlasSize();
        auto atlas = m_device.CreateTexture(RHI::Format::RGBA8Unorm,
                                            {static_cast<std::uint32_t>(size.x), static_cast<std::uint32_t>(size.y)},
                                            (*font)->GetAtlasPixels());
        if (!atlas) {
            Log::Error("police {} : {}", name, atlas.error());
            return;
        }
        RHI::BindGroup* group = AddGroup(loaded.id, {{static_cast<float>(size.x), static_cast<float>(size.y)},
                                                     (*font)->GetDistanceRange(), 0.0f}, name);
        if (!group) {
            return;
        }
        group->SetTexture(0, **atlas, *m_sampler);
        loaded.font = std::move(*font);
        loaded.atlas = std::move(*atlas);
    }

    std::optional<UI::TextureInfo> OverlayRenderer::CreateTexture(const ImageData& image) {
        if (image.size.x <= 0 || image.size.y <= 0
            || image.rgba.size() != static_cast<std::size_t>(image.size.x) * static_cast<std::size_t>(image.size.y) * 4) {
            return std::nullopt;
        }
        Texture& texture = *m_created.emplace_back(std::make_unique<Texture>());
        Store(image, texture, "en mémoire");
        if (texture.id == UI::FontTexture) {
            m_created.pop_back();
            return std::nullopt;
        }
        return UI::TextureInfo{texture.id, texture.size};
    }

    bool OverlayRenderer::UpdateTexture(UI::TextureId id, const ImageData& image) {
        if (id == UI::FontTexture || image.size.x <= 0 || image.size.y <= 0
            || image.rgba.size() != static_cast<std::size_t>(image.size.x) * static_cast<std::size_t>(image.size.y) * 4) {
            return false;
        }
        const auto found = std::ranges::find_if(m_created, [&](const std::unique_ptr<Texture>& texture) { return texture->id == id; });
        if (found == m_created.end()) {
            return false;
        }
        Store(image, **found, "en mémoire"); // id déjà pris : attend le GPU, puis remplace l'image du groupe
        return true;
    }

    std::optional<UI::TextureInfo> OverlayRenderer::LoadTexture(const std::filesystem::path& path) {
        const auto now = std::chrono::steady_clock::now();
        auto [found, created] = m_textures.try_emplace(Platform::ToGenericUtf8(path.lexically_normal()));
        Texture& texture = found->second;
        if (created || now - texture.checked >= TextureCheckInterval) {
            texture.checked = now;
            std::error_code error;
            const std::filesystem::file_time_type writeTime = std::filesystem::last_write_time(path, error);
            // Fichier absent : essayé une fois (pour le signaler), puis de nouveau quand il apparaît.
            if (created || (!error && writeTime != texture.writeTime)) {
                texture.writeTime = error ? std::filesystem::file_time_type{} : writeTime;
                Reload(path, texture);
            }
        }
        if (texture.id == UI::FontTexture) {
            return std::nullopt;
        }
        return UI::TextureInfo{texture.id, texture.size};
    }

    bool OverlayRenderer::Upload(std::uint32_t frameIndex) {
        const std::span<const UI::Vertex> vertices = m_drawList->GetVertices();
        m_vertexCount = static_cast<std::uint32_t>(vertices.size());
        if (vertices.empty()) {
            return true;
        }
        const std::uint64_t bytes = vertices.size_bytes();
        std::unique_ptr<RHI::Buffer>& buffer = m_buffers[frameIndex];
        if (!buffer || buffer->GetSize() < bytes) {
            auto grown = m_device.CreateBuffer({std::bit_ceil(std::max(bytes, MinBufferSize)), RHI::BufferUsage::Vertex,
                                                RHI::MemoryType::Upload});
            if (!grown) {
                Log::Error("{}", grown.error());
                return false;
            }
            buffer = std::move(*grown);
        }
        buffer->Write(vertices.data(), bytes);
        return true;
    }

    void OverlayRenderer::Draw(RHI::CommandList& commands, std::uint32_t frameIndex, RHI::Extent extent) const {
        if (m_vertexCount == 0) {
            return;
        }
        DrawCommands(commands, *m_pipeline, *m_buffers[frameIndex], 0, *m_drawList, extent);
    }

    void OverlayRenderer::DrawScreen(RHI::CommandList& commands, const RHI::Buffer& vertices, std::uint32_t firstVertex,
                                     const UI::DrawList& list, RHI::Extent extent) const {
        DrawCommands(commands, *m_screenPipeline, vertices, firstVertex, list, extent);
    }

    void OverlayRenderer::DrawCommands(RHI::CommandList& commands, const RHI::Pipeline& pipeline, const RHI::Buffer& vertices,
                                       std::uint32_t firstVertex, const UI::DrawList& list, RHI::Extent extent) const {
        OverlayParams params{{static_cast<float>(extent.width), static_cast<float>(extent.height)}, {0.0f, 0.0f}, 0.0f, 0.0f};

        // L'interface couvre toute la cible (fenêtre ou écran), la scène seulement sa zone.
        commands.SetViewport({0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height)});
        commands.SetScissor({0, 0, extent.width, extent.height});
        commands.BindPipeline(pipeline);
        const RHI::Buffer* vertexBuffer = &vertices;
        commands.BindVertexBuffers(0, {&vertexBuffer, 1});
        // Un appel par suite de sommets de même texture, dans l'ordre de la liste (le dernier par-dessus).
        UI::TextureId bound = 0;
        bool anyBound = false;
        for (const UI::DrawCommand& command : list.GetCommands()) {
            if (command.texture >= m_groups.size()) {
                continue; // identifiant inconnu (liste remplie à la main) : ignoré plutôt qu'un plantage GPU
            }
            if (!anyBound || command.texture != bound) {
                bound = command.texture;
                anyBound = true;
                const GroupParams& group = m_params[bound];
                params.atlasSize[0] = group.atlasSize.x;
                params.atlasSize[1] = group.atlasSize.y;
                params.distanceRange = group.distanceRange;
                params.mode = group.mode;
                commands.SetBindGroup(0, *m_groups[bound]);
                commands.PushConstants(&params, sizeof(params));
            }
            commands.Draw(command.vertexCount, firstVertex + command.firstVertex);
        }
    }
}
