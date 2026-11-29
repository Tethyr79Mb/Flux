#include "Renderer/DecalRenderer.hpp"

#include "Flux/Assets/Image.hpp"
#include "Flux/Core/Log.hpp"
#include "Flux/Graphics/Camera.hpp"
#include "Flux/Platform/Filesystem.hpp"
#include "Renderer/LightingRenderer.hpp"
#include "Renderer/MeshRenderer.hpp"
#include "Renderer/ModelCache.hpp"

#include <algorithm>
#include <cmath>

namespace Flux {
    namespace {
        // Doit correspondre à DrawParams dans shaders/Mesh.slang, dont Decal.slang lit color.x : plan proche de la caméra.
        struct DecalParams
        {
            std::array<float, 4> color;
            std::array<float, 4> emissive;
            std::array<std::uint32_t, 12> unused; // cascade à draw, et la fin
        };
        static_assert(sizeof(DecalParams) == 80);

        constexpr std::uint32_t DepthSlot = 0;
        constexpr std::uint32_t NormalSlot = 1;
        constexpr std::uint32_t KindSlot = 2;
        constexpr std::uint32_t DecalSlot = 3;
        constexpr std::uint32_t CopyNormalSlot = 0;
        constexpr std::uint32_t CopyBaseSlot = 1;
        constexpr std::uint32_t BoxVertices = 36;
        // Plus petite taille vue (côté de la boîte / distance) dessinée : environ 2 pixels sur un écran de 1080 lignes.
        constexpr float MinAngularSize = 0.0015f;
        constexpr auto ImageCheckInterval = std::chrono::seconds(1);
    }

    std::expected<std::unique_ptr<DecalRenderer>, std::string> DecalRenderer::Create(RHI::Device& device, MeshRenderer& meshes) {
        std::unique_ptr<DecalRenderer> renderer(new DecalRenderer(device, meshes, meshes.GetModels()));
        auto pointSampler = device.CreateSampler({.filter = RHI::Filter::Nearest, .mipFilter = RHI::Filter::Nearest,
                                                  .address = RHI::AddressMode::ClampToEdge});
        if (!pointSampler) {
            return std::unexpected(pointSampler.error());
        }
        renderer->m_pointSampler = std::move(*pointSampler);

        constexpr RHI::ShaderStage fragment = RHI::ShaderStage::Fragment;
        constexpr std::array bindings{
            RHI::Binding{DepthSlot, RHI::BindingType::Texture, fragment},
            RHI::Binding{NormalSlot, RHI::BindingType::Texture, fragment},
            RHI::Binding{KindSlot, RHI::BindingType::Texture, fragment},
            RHI::Binding{DecalSlot, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Vertex | fragment},
        };
        auto layout = device.CreateBindGroupLayout({.bindings = bindings, .maxGroups = RHI::FramesInFlight});
        if (!layout) {
            return std::unexpected(layout.error());
        }
        renderer->m_layout = std::move(*layout);
        constexpr std::array copyBindings{
            RHI::Binding{CopyNormalSlot, RHI::BindingType::Texture, fragment},
            RHI::Binding{CopyBaseSlot, RHI::BindingType::Texture, fragment},
        };
        auto copyLayout = device.CreateBindGroupLayout({.bindings = copyBindings, .maxGroups = 1});
        if (!copyLayout) {
            return std::unexpected(copyLayout.error());
        }
        renderer->m_copyLayout = std::move(*copyLayout);
        renderer->m_copyGroup = device.CreateBindGroup(*renderer->m_copyLayout);
        if (!renderer->m_copyGroup) {
            return std::unexpected("allocation du groupe de copie des décalcomanies");
        }
        for (std::uint32_t i = 0; i < RHI::FramesInFlight; ++i) {
            renderer->m_groups[i] = device.CreateBindGroup(*renderer->m_layout);
            // Un buffer dès le départ : le groupe est complet même sans décalcomanie.
            auto buffer = device.CreateBuffer({16 * sizeof(DecalData), RHI::BufferUsage::Storage, RHI::MemoryType::Upload});
            if (!renderer->m_groups[i] || !buffer) {
                return std::unexpected(buffer ? std::string("allocation du groupe des décalcomanies") : buffer.error());
            }
            renderer->m_buffers[i] = std::move(*buffer);
            renderer->m_groups[i]->SetBuffer(DecalSlot, *renderer->m_buffers[i]);
        }

        const std::array<const RHI::BindGroupLayout*, 3> scene = meshes.GetSceneLayouts();
        const std::array<const RHI::BindGroupLayout*, 4> layouts{scene[0], scene[1], scene[2], renderer->m_layout.get()};
        RHI::PipelineDesc desc;
        // Mêmes variantes *Rays que les shaders de la scène (groupe 1 de même forme).
        desc.shaderPath = Platform::GetExecutableDirectory() / "shaders" / (meshes.HasRayTracing() ? "DecalRays.spv" : "Decal.spv");
        desc.vertexEntryPoint = "vertexDecal";
        desc.fragmentEntryPoint = "fragmentDecal";
        desc.bindGroupLayouts = layouts;
        desc.pushConstantsSize = sizeof(DecalParams);
        desc.colorFormat = LightingRenderer::BaseFormat;
        // Normales remplacées (la copie là où rien n'est posé) ; matière mélangée, sur le métal et la rugosité seuls.
        desc.extraColors[0] = {LightingRenderer::NormalFormat, true, false};
        desc.extraColors[1] = {LightingRenderer::SurfaceFormat, true, true, 0b0011};
        // Faces arrière seulement : chaque pixel une fois, la caméra dans la boîte comprise ; pas de profondeur, le
        // shader lit celle de la scène.
        desc.cullMode = RHI::CullMode::Front;
        desc.blend = RHI::BlendMode::Decal;
        auto pipeline = device.CreatePipeline(desc);
        if (!pipeline) {
            return std::unexpected(pipeline.error());
        }
        renderer->m_pipeline = std::move(*pipeline);

        const std::array<const RHI::BindGroupLayout*, 1> copyLayouts{renderer->m_copyLayout.get()};
        RHI::PipelineDesc copy;
        copy.shaderPath = Platform::GetExecutableDirectory() / "shaders" / "DecalCopy.spv";
        copy.vertexEntryPoint = "vertexDecalCopy";
        copy.fragmentEntryPoint = "fragmentDecalCopy";
        copy.bindGroupLayouts = copyLayouts;
        copy.colorFormat = LightingRenderer::NormalFormat;
        copy.extraColors[0] = {KindFormat, true, false};
        auto copyPipeline = device.CreatePipeline(copy);
        if (!copyPipeline) {
            return std::unexpected(copyPipeline.error());
        }
        renderer->m_copyPipeline = std::move(*copyPipeline);
        return renderer;
    }

    DecalRenderer::~DecalRenderer() {
        // Cases rendues à ModelCache, détruit après : tout de suite, le GPU fini.
        m_device.WaitIdle();
        for (auto& [file, image] : m_images) {
            if (image.slot != 0) {
                m_models.FreeImages(image.slot, 1);
            }
        }
    }

    void DecalRenderer::Bind(const Targets& targets) {
        for (const std::unique_ptr<RHI::BindGroup>& group : m_groups) {
            group->SetTexture(DepthSlot, *targets.depth, *m_pointSampler);
            group->SetTexture(NormalSlot, *targets.normalsCopy, *m_pointSampler);
            group->SetTexture(KindSlot, *targets.kindCopy, *m_pointSampler);
        }
        m_copyGroup->SetTexture(CopyNormalSlot, *targets.normals, *m_pointSampler);
        m_copyGroup->SetTexture(CopyBaseSlot, *targets.base, *m_pointSampler);
    }

    void DecalRenderer::Prepare(std::span<const DecalDraw> decals, const Camera& camera, const std::filesystem::path& assetsDirectory,
                                std::uint32_t frameIndex) {
        m_data.clear();
        m_count = 0;
        const Math::Vector3f forward = camera.GetForward();
        for (const DecalDraw& draw : decals) {
            const DecalComponent& decal = *draw.decal;
            if (!decal.visible || (decal.opacity <= 0.0f && decal.materialOpacity <= 0.0f && decal.normalImage.empty())) {
                continue;
            }
            const RelativeTransform& transform = draw.transform;
            const Math::Vector3f size{decal.size.x * transform.scale.x, decal.size.y * transform.scale.y, decal.size.z * transform.scale.z};
            const float largest = std::max({std::abs(size.x), std::abs(size.y), std::abs(size.z)});
            if (std::abs(size.x) < 1.0e-5f || std::abs(size.y) < 1.0e-5f || std::abs(size.z) < 1.0e-5f) {
                continue;
            }
            // Derrière la caméra (sa sphère en entier), ou trop petite pour se voir.
            const Math::Vector3f center(transform.position);
            const float radius = 0.5f * Math::Length(size);
            const float distance = Math::Length(center);
            if (Math::Dot(center, forward) < -radius || largest < MinAngularSize * distance) {
                continue;
            }
            const std::array<Math::Vector3f, 3> axes{transform.rotation.Rotate(Math::Vector3f{1.0f, 0.0f, 0.0f}),
                                                     transform.rotation.Rotate(Math::Vector3f{0.0f, 1.0f, 0.0f}),
                                                     transform.rotation.Rotate(Math::Vector3f{0.0f, 0.0f, 1.0f})};
            const std::array<float, 3> sizes{size.x, size.y, size.z};
            DecalData data;
            for (int row = 0; row < 3; ++row) {
                const Math::Vector3f& axis = axes[static_cast<std::size_t>(row)];
                const float inverse = 1.0f / sizes[static_cast<std::size_t>(row)];
                data.toBox[static_cast<std::size_t>(row)] = {axis.x * inverse, axis.y * inverse, axis.z * inverse,
                                                             -Math::Dot(axis, center) * inverse};
            }
            const std::array<float, 3> position{center.x, center.y, center.z};
            for (std::size_t row = 0; row < 3; ++row) {
                const auto component = [&](const Math::Vector3f& v) { return row == 0 ? v.x : row == 1 ? v.y : v.z; };
                data.toWorld[row] = {component(axes[0]) * size.x, component(axes[1]) * size.y, component(axes[2]) * size.z, position[row]};
            }
            data.tint = {decal.tint.r, decal.tint.g, decal.tint.b, std::clamp(decal.opacity, 0.0f, 1.0f)};
            data.surface = {std::clamp(decal.metallic, 0.0f, 1.0f), std::clamp(decal.roughness, 0.0f, 1.0f),
                            std::clamp(decal.materialOpacity, 0.0f, 1.0f), std::max(decal.normalStrength, 0.0f)};
            data.colorImage = GetImage(assetsDirectory, decal.image, false);
            data.normalImage = GetImage(assetsDirectory, decal.normalImage, true);
            // Image de couleur demandée mais pas lisible : rien à poser (elle dit où se poser).
            if (!decal.image.empty() && data.colorImage == 0) {
                continue;
            }
            m_data.push_back(data);
            if (m_data.size() >= MaxDecals) {
                break;
            }
        }
        if (m_data.empty()) {
            return;
        }
        std::unique_ptr<RHI::Buffer>& buffer = m_buffers[frameIndex];
        const std::uint64_t bytes = m_data.size() * sizeof(DecalData);
        if (buffer->GetSize() < bytes) {
            auto grown = m_device.CreateBuffer({std::max<std::uint64_t>(2 * bytes, buffer->GetSize()), RHI::BufferUsage::Storage,
                                                RHI::MemoryType::Upload});
            if (!grown) {
                Log::Error("Décalcomanies : {}", grown.error());
                return;
            }
            // Le GPU a fini l'image frameIndex d'avant (BeginFrame) : ce groupe et son buffer ne sont plus lus.
            buffer = std::move(*grown);
            m_groups[frameIndex]->SetBuffer(DecalSlot, *buffer);
        }
        buffer->Write(m_data.data(), bytes);
        m_count = static_cast<std::uint32_t>(m_data.size());
    }

    std::uint32_t DecalRenderer::GetImage(const std::filesystem::path& assetsDirectory, const std::string& file, bool normals) {
        if (file.empty() || assetsDirectory.empty()) {
            return 0;
        }
        const auto now = std::chrono::steady_clock::now();
        auto [found, created] = m_images.try_emplace(normals ? file + "|n" : file);
        Image& image = found->second;
        if (created || now - image.checked >= ImageCheckInterval) {
            image.checked = now;
            const std::filesystem::path path = assetsDirectory / Platform::PathFromUtf8(file);
            std::error_code error;
            const std::filesystem::file_time_type writeTime = std::filesystem::last_write_time(path, error);
            // Absente : essayée une fois (pour le dire), puis de nouveau quand elle apparaît ou change.
            if (created || (!error && writeTime != image.writeTime)) {
                image.writeTime = error ? std::filesystem::file_time_type{} : writeTime;
                Load(path, normals, image);
            }
        }
        return image.slot;
    }

    void DecalRenderer::Load(const std::filesystem::path& path, bool normals, Image& image) {
        Retire(image);
        auto data = LoadImageFile(path);
        if (!data) {
            Log::Warning("Décalcomanie : {} : {}", Platform::ToUtf8(path.filename()), data.error());
            return;
        }
        // Couleurs en sRGB (ramenées en linéaire à la lecture), normales telles quelles ; niveaux de mip pour le lointain.
        const RHI::Format format = normals ? RHI::Format::RGBA8Unorm : RHI::Format::RGBA8Srgb;
        auto texture = m_device.CreateTexture(format, {static_cast<std::uint32_t>(data->size.x), static_cast<std::uint32_t>(data->size.y)},
                                              data->rgba, true);
        const std::optional<std::uint32_t> slot = texture ? m_models.AllocateImages(1) : std::nullopt;
        if (!texture || !slot) {
            Log::Warning("Décalcomanie : {} : {}", Platform::ToUtf8(path.filename()), !texture ? texture.error() : "table des images pleine");
            return;
        }
        image.texture = std::move(*texture);
        image.slot = *slot;
        m_models.SetImage(image.slot, *image.texture);
    }

    void DecalRenderer::Retire(Image& image) {
        if (image.slot == 0) {
            return;
        }
        // Les images en vol lisent peut-être encore cette case : rendue après elles.
        m_device.Retire([models = &m_models, texture = std::move(image.texture), slot = image.slot]() mutable {
            models->FreeImages(slot, 1);
            texture.reset();
        });
        image.slot = 0;
    }

    void DecalRenderer::DrawCopy(RHI::CommandList& commands) const {
        commands.BindPipeline(*m_copyPipeline);
        commands.SetBindGroup(0, *m_copyGroup);
        commands.Draw(3, 0);
    }

    void DecalRenderer::Draw(RHI::CommandList& commands, std::uint32_t frameIndex, float nearPlane) const {
        if (m_count == 0) {
            return;
        }
        commands.BindPipeline(*m_pipeline);
        m_meshes.BindScene(commands, frameIndex);
        commands.SetBindGroup(3, *m_groups[frameIndex]);
        const DecalParams params{{nearPlane, 0.0f, 0.0f, 0.0f}, {}, {}};
        commands.PushConstants(&params, sizeof(params));
        commands.Draw(m_count * BoxVertices, 0);
    }
}
