#include "Renderer/ReflectionDenoiser.hpp"

#include "Flux/Core/Log.hpp"
#include "Flux/Platform/Filesystem.hpp"
#include "Renderer/TemporalView.hpp"

#include <NRD.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

namespace Flux {
    namespace {
        // Doit correspondre à DenoiseParams dans shaders/ReflectionDenoise.slang.
        struct DenoiseParams
        {
            std::array<float, 4> right;
            std::array<float, 4> up;
            std::array<float, 4> forward;
            std::array<float, 4> previousX;
            std::array<float, 4> previousY;
            std::array<float, 4> previousW;
            std::array<float, 4> exposure;
        };
        static_assert(sizeof(DenoiseParams) == 112);

        constexpr std::uint32_t GroupSize = 8; // comme dans ReflectionDenoise.slang
        // Liaisons des shaders de NRD (cmake/nrd/CMakeLists.txt) : groupe 0, les textures ; groupe 1, les constantes et
        // les samplers.
        constexpr std::uint32_t FirstStorageSlot = 3;
        constexpr std::uint32_t FirstTextureSlot = 20;
        constexpr std::uint32_t FirstSamplerSlot = 0;
        constexpr std::uint32_t ConstantSlot = 2;
        // Calculs de NRD par image : 7, et 17 de plus quand il efface ses textures (historique perdu).
        constexpr std::uint32_t MaxDispatches = 40;
        // Du même programme (effacements) par image, au plus.
        constexpr std::uint32_t MaxPipelineDispatches = 24;
        constexpr std::uint32_t MaxResources = 32; // textures d'un calcul
        // Un pixel plus loin est ignoré (sans reflet en rayon : NoReflection dans le shader).
        constexpr float DenoisingRange = 1.0e5f;
        // Exposition qui s'éloigne de plus que cela de celle de l'historique : on repart (les 16 bits n'ont pas assez
        // d'étendue pour suivre du plein soleil à l'ombre d'une station).
        constexpr float MaxExposureDrift = 16.0f;
        constexpr nrd::Identifier DenoiserId = 0;

        struct InstanceDeleter
        {
            void operator()(nrd::Instance* instance) const { nrd::DestroyInstance(*instance); }
        };

        std::optional<RHI::Format> ToRhi(nrd::Format format) {
            switch (format) {
                case nrd::Format::R8_UNORM: return RHI::Format::R8Unorm;
                case nrd::Format::R16_UINT: return RHI::Format::R16Uint;
                case nrd::Format::R16_SFLOAT: return RHI::Format::R16Float;
                case nrd::Format::RG16_SFLOAT: return RHI::Format::RG16Float;
                case nrd::Format::RGBA16_SFLOAT: return RHI::Format::RGBA16Float;
                case nrd::Format::R32_UINT: return RHI::Format::R32Uint;
                case nrd::Format::R32_SFLOAT: return RHI::Format::R32Float;
                case nrd::Format::R10_G10_B10_A2_UNORM: return RHI::Format::RGB10A2Unorm;
                default: return std::nullopt;
            }
        }

        // « REBLUR_Blur.cs.hlsl|A=1|B=2 » : shaders/nrd/REBLUR_Blur_A_1_B_2.spv (cmake/nrd/CMakeLists.txt fait de même).
        std::filesystem::path ShaderPath(std::string_view identifier) {
            constexpr std::string_view extension = ".cs.hlsl";
            std::string name(identifier);
            if (const std::size_t at = name.find(extension); at != std::string::npos) {
                name.erase(at, extension.size());
            }
            std::ranges::replace(name, '|', '_');
            std::ranges::replace(name, '=', '_');
            return Platform::GetExecutableDirectory() / "shaders" / "nrd" / (name + ".spv");
        }

        float Length(const std::array<float, 4>& v) {
            return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        }

        // Caméra au format de NRD : matrices par colonnes, axe y de l'écran vers le haut, sans décalage de sous-pixel.
        struct NrdCamera
        {
            std::array<float, 16> rotation{}; // relatif à la caméra -> caméra (elle regarde vers -z)
            std::array<float, 16> projection{};
            std::array<float, 2> jitter{}; // pixels
        };

        NrdCamera MakeCamera(const MeshRenderer::RayShadowView& view, RHI::Extent extent) {
            // Axes à l'échelle du champ : leur longueur est la tangente du demi-angle.
            const float tanX = Length(view.right);
            const float tanY = Length(view.up);
            NrdCamera camera;
            for (std::size_t axis = 0; axis < 3; ++axis) {
                camera.rotation[4 * axis] = view.right[axis] / tanX;
                camera.rotation[4 * axis + 1] = view.up[axis] / tanY;
                camera.rotation[4 * axis + 2] = -view.forward[axis];
            }
            camera.rotation[15] = 1.0f;
            camera.projection[0] = 1.0f / tanX;
            camera.projection[5] = 1.0f / tanY;
            camera.projection[11] = -1.0f;             // w = -z
            camera.projection[14] = view.forward[3];   // reverse-Z sans plan lointain
            // Le pixel voit le point de clip moins le décalage : autant de pixels, y vers le bas des deux côtés.
            camera.jitter = {std::clamp(-0.5f * view.right[3] * static_cast<float>(extent.width), -0.5f, 0.5f),
                             std::clamp(-0.5f * view.up[3] * static_cast<float>(extent.height), -0.5f, 0.5f)};
            return camera;
        }
    }

    struct ReflectionDenoiser::Impl
    {
        // Un programme de NRD et ses groupes de textures, réécrits à chaque image (ses historiques s'échangent) :
        // chaque image en vol a les siens.
        struct Program
        {
            std::string identifier;
            std::unique_ptr<RHI::BindGroupLayout> layout;
            std::unique_ptr<RHI::Pipeline> pipeline;
            std::array<std::vector<std::unique_ptr<RHI::BindGroup>>, RHI::FramesInFlight> groups;
            std::uint32_t used = 0; // groupes pris à cette image
        };

        RHI::Device& device;
        std::unique_ptr<nrd::Instance, InstanceDeleter> instance;
        std::vector<Program> programs;            // sans doublon
        std::vector<std::uint32_t> programOf;     // indice de programme de NRD -> programs
        std::unique_ptr<RHI::Sampler> pointSampler;
        std::unique_ptr<RHI::Sampler> linearSampler;
        std::unique_ptr<RHI::Texture> blank;      // image de 1 pixel : porte les samplers seuls (constantLayout)
        std::unique_ptr<RHI::BindGroupLayout> constantLayout;
        std::uint64_t constantStride = 0;
        std::array<std::unique_ptr<RHI::Buffer>, RHI::FramesInFlight> constants;
        std::array<std::vector<std::unique_ptr<RHI::BindGroup>>, RHI::FramesInFlight> constantGroups;

        std::unique_ptr<RHI::BindGroupLayout> prepareLayout;
        std::unique_ptr<RHI::BindGroupLayout> composeLayout;
        std::unique_ptr<RHI::BindGroup> prepareGroup;
        std::unique_ptr<RHI::BindGroup> composeGroup;
        std::unique_ptr<RHI::Pipeline> prepare;
        std::unique_ptr<RHI::Pipeline> compose;

        // Textures à la taille de rendu : entrées et sortie de NRD, puis les siennes (gardées d'une image à l'autre, ou
        // de travail).
        RHI::Extent extent{};
        std::unique_ptr<RHI::Texture> viewZ;
        std::unique_ptr<RHI::Texture> normalRoughness;
        std::unique_ptr<RHI::Texture> motion;
        std::unique_ptr<RHI::Texture> radiance;
        std::unique_ptr<RHI::Texture> output;
        std::vector<std::unique_ptr<RHI::Texture>> permanentPool;
        std::vector<std::unique_ptr<RHI::Texture>> transientPool;

        std::uint32_t frameNumber = 0;
        bool historyValid = false;
        bool failed = false; // NRD a refusé une image : dit une fois
        float historyExposure = 1.0f; // exposition à laquelle l'historique est rangé
        NrdCamera previousCamera;

        explicit Impl(RHI::Device& gpu) : device(gpu) {}

        std::expected<void, std::string> CreatePrograms();
        std::expected<void, std::string> CreateConstants();
        std::expected<void, std::string> CreateOwnPasses();
        const RHI::Texture* GetTexture(const nrd::ResourceDesc& resource) const;
        bool SetFrame(const NrdCamera& camera, const TemporalView& temporal);
        void RunNrd(RHI::CommandList& commands, std::uint32_t frameIndex);
    };

    std::expected<void, std::string> ReflectionDenoiser::Impl::CreatePrograms() {
        const nrd::InstanceDesc& desc = *nrd::GetInstanceDesc(*instance);
        const nrd::SPIRVBindingOffsets& offsets = nrd::GetLibraryDesc()->spirvBindingOffsets;
        if (offsets.textureOffset != FirstTextureSlot || offsets.storageTextureAndBufferOffset != FirstStorageSlot
            || offsets.constantBufferOffset + desc.constantBufferRegisterIndex != ConstantSlot
            || offsets.samplerOffset + desc.samplersBaseRegisterIndex != FirstSamplerSlot || desc.resourcesSpaceIndex != 0
            || desc.constantBufferAndSamplersSpaceIndex != 1) {
            return std::unexpected("NRD : liaisons des shaders inattendues");
        }
        for (std::uint32_t i = 0; i < desc.pipelinesNum; ++i) {
            const nrd::PipelineDesc& source = desc.pipelines[i];
            const std::string_view identifier = source.shaderIdentifier;
            // Le même programme revient plusieurs fois, avec d'autres textures.
            const auto known = std::ranges::find(programs, identifier, &Program::identifier);
            programOf.push_back(static_cast<std::uint32_t>(known - programs.begin()));
            if (known != programs.end()) {
                continue;
            }
            Program& program = programs.emplace_back();
            program.identifier = identifier;
            const std::filesystem::path path = ShaderPath(identifier);
            std::error_code error;
            if (!std::filesystem::exists(path, error)) {
                continue; // étape jamais lancée avec nos réglages, pas compilée ; RunNrd le dirait
            }
            std::vector<RHI::Binding> bindings;
            for (std::uint32_t r = 0; r < source.resourceRangesNum; ++r) {
                const nrd::ResourceRangeDesc& range = source.resourceRanges[r];
                const bool storage = range.descriptorType == nrd::DescriptorType::STORAGE_TEXTURE;
                for (std::uint32_t k = 0; k < range.descriptorsNum; ++k) {
                    bindings.push_back({(storage ? FirstStorageSlot : FirstTextureSlot) + k,
                                        storage ? RHI::BindingType::StorageTexture : RHI::BindingType::Texture,
                                        RHI::ShaderStage::Compute});
                }
            }
            if (bindings.size() > MaxResources) {
                return std::unexpected("NRD : trop de textures pour un calcul");
            }
            auto layout = device.CreateBindGroupLayout({.bindings = bindings, .maxGroups = RHI::FramesInFlight * MaxPipelineDispatches});
            if (!layout) {
                return std::unexpected(layout.error());
            }
            program.layout = std::move(*layout);
            const std::array<const RHI::BindGroupLayout*, 2> layouts{program.layout.get(), constantLayout.get()};
            auto pipeline = device.CreateComputePipeline({path, desc.shaderEntryPoint, layouts, 0});
            if (!pipeline) {
                return std::unexpected(pipeline.error());
            }
            program.pipeline = std::move(*pipeline);
        }
        return {};
    }

    std::expected<void, std::string> ReflectionDenoiser::Impl::CreateConstants() {
        auto point = device.CreateSampler({.filter = RHI::Filter::Nearest, .mipFilter = RHI::Filter::Nearest,
                                           .address = RHI::AddressMode::ClampToEdge});
        auto linear = device.CreateSampler({.filter = RHI::Filter::Linear, .mipFilter = RHI::Filter::Nearest,
                                            .address = RHI::AddressMode::ClampToEdge});
        if (!point || !linear) {
            return std::unexpected(!point ? point.error() : linear.error());
        }
        pointSampler = std::move(*point);
        linearSampler = std::move(*linear);
        constexpr std::array<std::uint8_t, 4> black{};
        auto pixel = device.CreateTexture(RHI::Format::RGBA8Unorm, {1, 1}, black);
        if (!pixel) {
            return std::unexpected(pixel.error());
        }
        blank = std::move(*pixel);

        // NRD veut ses samplers à part des textures : une liaison « texture et sampler » de Vulkan sert aussi de
        // sampler seul, l'image n'est pas lue.
        constexpr RHI::ShaderStage compute = RHI::ShaderStage::Compute;
        constexpr std::array bindings{
            RHI::Binding{FirstSamplerSlot, RHI::BindingType::Texture, compute},
            RHI::Binding{FirstSamplerSlot + 1, RHI::BindingType::Texture, compute},
            RHI::Binding{ConstantSlot, RHI::BindingType::UniformBuffer, compute},
        };
        auto layout = device.CreateBindGroupLayout({.bindings = bindings, .maxGroups = RHI::FramesInFlight * MaxDispatches});
        if (!layout) {
            return std::unexpected(layout.error());
        }
        constantLayout = std::move(*layout);
        const nrd::InstanceDesc& desc = *nrd::GetInstanceDesc(*instance);
        constexpr std::uint64_t alignment = RHI::BindGroup::UniformAlignment;
        constantStride = (desc.constantBufferMaxDataSize + alignment - 1) / alignment * alignment;
        for (std::uint32_t frame = 0; frame < RHI::FramesInFlight; ++frame) {
            auto buffer = device.CreateBuffer({constantStride * MaxDispatches, RHI::BufferUsage::Uniform, RHI::MemoryType::Upload});
            if (!buffer) {
                return std::unexpected(buffer.error());
            }
            constants[frame] = std::move(*buffer);
            for (std::uint32_t i = 0; i < MaxDispatches; ++i) {
                auto group = device.CreateBindGroup(*constantLayout);
                if (!group) {
                    return std::unexpected("allocation des constantes de NRD");
                }
                for (std::uint32_t s = 0; s < desc.samplersNum; ++s) {
                    group->SetTexture(FirstSamplerSlot + s, *blank,
                                      desc.samplers[s] == nrd::Sampler::LINEAR_CLAMP ? *linearSampler : *pointSampler);
                }
                group->SetUniformBuffer(ConstantSlot, *constants[frame], i * constantStride, constantStride);
                constantGroups[frame].push_back(std::move(group));
            }
        }
        return {};
    }

    std::expected<void, std::string> ReflectionDenoiser::Impl::CreateOwnPasses() {
        constexpr RHI::ShaderStage compute = RHI::ShaderStage::Compute;
        constexpr RHI::BindingType read = RHI::BindingType::Texture;
        constexpr RHI::BindingType write = RHI::BindingType::StorageTexture;
        constexpr std::array prepareBindings{
            RHI::Binding{0, read, compute},  RHI::Binding{1, read, compute},  RHI::Binding{2, read, compute},
            RHI::Binding{3, read, compute},  RHI::Binding{4, read, compute},  RHI::Binding{5, write, compute},
            RHI::Binding{6, write, compute}, RHI::Binding{7, write, compute}, RHI::Binding{8, write, compute},
        };
        constexpr std::array composeBindings{
            RHI::Binding{0, read, compute}, RHI::Binding{1, read, compute}, RHI::Binding{2, write, compute},
        };
        auto first = device.CreateBindGroupLayout({.bindings = prepareBindings, .maxGroups = 1});
        auto second = device.CreateBindGroupLayout({.bindings = composeBindings, .maxGroups = 1});
        if (!first || !second) {
            return std::unexpected(!first ? first.error() : second.error());
        }
        prepareLayout = std::move(*first);
        composeLayout = std::move(*second);
        prepareGroup = device.CreateBindGroup(*prepareLayout);
        composeGroup = device.CreateBindGroup(*composeLayout);
        if (!prepareGroup || !composeGroup) {
            return std::unexpected("allocation des groupes du débruiteur des reflets");
        }
        const std::array<const RHI::BindGroupLayout*, 2> layouts{prepareLayout.get(), composeLayout.get()};
        const auto shader = Platform::GetExecutableDirectory() / "shaders" / "ReflectionDenoise.spv";
        auto preparing = device.CreateComputePipeline({shader, "computeReflectionPrepare", layouts, sizeof(DenoiseParams)});
        auto composing = device.CreateComputePipeline({shader, "computeReflectionCompose", layouts, sizeof(DenoiseParams)});
        if (!preparing || !composing) {
            return std::unexpected(!preparing ? preparing.error() : composing.error());
        }
        prepare = std::move(*preparing);
        compose = std::move(*composing);
        return {};
    }

    const RHI::Texture* ReflectionDenoiser::Impl::GetTexture(const nrd::ResourceDesc& resource) const {
        switch (resource.type) {
            case nrd::ResourceType::IN_MV: return motion.get();
            case nrd::ResourceType::IN_NORMAL_ROUGHNESS: return normalRoughness.get();
            case nrd::ResourceType::IN_VIEWZ: return viewZ.get();
            case nrd::ResourceType::IN_SPEC_RADIANCE_HITDIST: return radiance.get();
            case nrd::ResourceType::OUT_SPEC_RADIANCE_HITDIST: return output.get();
            case nrd::ResourceType::PERMANENT_POOL: return permanentPool[resource.indexInPool].get();
            case nrd::ResourceType::TRANSIENT_POOL: return transientPool[resource.indexInPool].get();
            default: return nullptr;
        }
    }

    // Caméra et réglages de cette image. false : NRD les refuse.
    bool ReflectionDenoiser::Impl::SetFrame(const NrdCamera& camera, const TemporalView& temporal) {
        const NrdCamera& before = historyValid ? previousCamera : camera;
        nrd::CommonSettings settings;
        std::ranges::copy(camera.projection, settings.viewToClipMatrix);
        std::ranges::copy(before.projection, settings.viewToClipMatrixPrev);
        std::ranges::copy(camera.rotation, settings.worldToViewMatrix);
        std::ranges::copy(before.rotation, settings.worldToViewMatrixPrev);
        if (historyValid) {
            // Le repère suit la caméra : un point d'aujourd'hui, plus ce qu'elle a parcouru, est relatif à l'ancienne.
            const Math::Vector3f& delta = temporal.cameraDelta;
            for (std::size_t row = 0; row < 3; ++row) {
                settings.worldToViewMatrixPrev[12 + row] = before.rotation[row] * delta.x + before.rotation[4 + row] * delta.y
                                                         + before.rotation[8 + row] * delta.z;
            }
        }
        std::ranges::copy(camera.jitter, settings.cameraJitter);
        std::ranges::copy(before.jitter, settings.cameraJitterPrev);
        const std::array<std::uint16_t, 2> size{static_cast<std::uint16_t>(extent.width), static_cast<std::uint16_t>(extent.height)};
        std::ranges::copy(size, settings.resourceSize);
        std::ranges::copy(size, settings.resourceSizePrev);
        std::ranges::copy(size, settings.rectSize);
        std::ranges::copy(size, settings.rectSizePrev);
        settings.denoisingRange = DenoisingRange;
        settings.frameIndex = frameNumber++;
        // Historique perdu : textures effacées aussi, celles qui viennent d'être créées n'ont pas de contenu.
        settings.accumulationMode = historyValid ? nrd::AccumulationMode::CONTINUE : nrd::AccumulationMode::CLEAR_AND_RESTART;

        nrd::ReblurSettings reblur; // réglages conseillés par NVIDIA
        reblur.hitDistanceParameters = {.A = 3.0f, .B = 0.1f, .C = 20.0f}; // comme dans ReflectionDenoise.slang
        reblur.minMaterialForSpecular = 0.0f; // relief des joints à part (ReliefMaterial)
        reblur.minMaterialForDiffuse = 0.0f;  // le plus petit des deux sert à l'historique
        return nrd::SetCommonSettings(*instance, settings) == nrd::Result::SUCCESS
               && nrd::SetDenoiserSettings(*instance, DenoiserId, &reblur) == nrd::Result::SUCCESS;
    }

    void ReflectionDenoiser::Impl::RunNrd(RHI::CommandList& commands, std::uint32_t frameIndex) {
        const nrd::DispatchDesc* dispatches = nullptr;
        std::uint32_t count = 0;
        if (nrd::GetComputeDispatches(*instance, &DenoiserId, 1, dispatches, count) != nrd::Result::SUCCESS || count > MaxDispatches) {
            failed = true;
            Log::Error("NRD : calculs refusés ({} à lancer)", count);
            return;
        }
        for (Program& program : programs) {
            program.used = 0;
        }
        for (std::uint32_t d = 0; d < count; ++d) {
            const nrd::DispatchDesc& dispatch = dispatches[d];
            Program& program = programs[programOf[dispatch.pipelineIndex]];
            auto& groups = program.groups[frameIndex];
            if (program.pipeline && program.used == groups.size()) {
                groups.push_back(device.CreateBindGroup(*program.layout)); // les premières images seulement
            }
            if (!program.pipeline || !groups[program.used]) {
                failed = true;
                Log::Error("NRD : {} ne peut pas être lancé", program.identifier);
                return;
            }
            RHI::BindGroup& group = *groups[program.used++];
            std::array<RHI::TextureUse, MaxResources> uses;
            std::uint32_t textureSlot = FirstTextureSlot;
            std::uint32_t storageSlot = FirstStorageSlot;
            for (std::uint32_t r = 0; r < dispatch.resourcesNum; ++r) {
                const nrd::ResourceDesc& resource = dispatch.resources[r];
                const RHI::Texture* texture = GetTexture(resource);
                if (!texture) {
                    failed = true;
                    Log::Error("NRD : {} demande une texture inconnue ({})", program.identifier, static_cast<int>(resource.type));
                    return;
                }
                const bool storage = resource.descriptorType == nrd::DescriptorType::STORAGE_TEXTURE;
                if (storage) {
                    group.SetStorageTexture(storageSlot++, *texture);
                } else {
                    group.SetTexture(textureSlot++, *texture, *pointSampler);
                }
                uses[r] = {texture, storage ? RHI::TextureAccess::Storage : RHI::TextureAccess::Sampled, false, {}};
            }
            constants[frameIndex]->Write(dispatch.constantBufferData, dispatch.constantBufferDataSize, d * constantStride);
            commands.UseTextures({uses.data(), dispatch.resourcesNum});
            commands.BindPipeline(*program.pipeline);
            commands.SetBindGroup(0, group);
            commands.SetBindGroup(1, *constantGroups[frameIndex][d]);
            commands.Dispatch(dispatch.gridWidth, dispatch.gridHeight);
        }
    }

    ReflectionDenoiser::ReflectionDenoiser(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
    ReflectionDenoiser::~ReflectionDenoiser() = default;

    std::expected<std::unique_ptr<ReflectionDenoiser>, std::string> ReflectionDenoiser::Create(RHI::Device& device) {
        if (!device.HasDenoiserShaders()) {
            return std::unexpected("fonctions de shaders absentes de ce GPU");
        }
        auto impl = std::make_unique<Impl>(device);
        const nrd::DenoiserDesc denoiser{DenoiserId, nrd::Denoiser::REBLUR_SPECULAR};
        nrd::InstanceCreationDesc creation{};
        creation.denoisers = &denoiser;
        creation.denoisersNum = 1;
        nrd::Instance* instance = nullptr;
        if (nrd::CreateInstance(creation, instance) != nrd::Result::SUCCESS || !instance) {
            return std::unexpected("création de NRD refusée");
        }
        impl->instance.reset(instance);
        auto made = impl->CreateConstants()
                        .and_then([&] { return impl->CreatePrograms(); })
                        .and_then([&] { return impl->CreateOwnPasses(); });
        if (!made) {
            return std::unexpected(made.error());
        }
        return std::unique_ptr<ReflectionDenoiser>(new ReflectionDenoiser(std::move(impl)));
    }

    std::expected<void, std::string> ReflectionDenoiser::Bind(const Targets& targets) {
        Impl& d = *m_impl;
        d.extent = targets.depth->GetExtent();
        d.historyValid = false;
        std::string error;
        const auto create = [&](RHI::Format format, std::uint32_t divisor = 1) -> std::unique_ptr<RHI::Texture> {
            const RHI::Extent size{(d.extent.width + divisor - 1) / divisor, (d.extent.height + divisor - 1) / divisor};
            auto texture = d.device.CreateRenderTarget(format, size, true, true);
            if (!texture) {
                error = texture.error();
                return nullptr;
            }
            return std::move(*texture);
        };
        // Les anciennes d'abord : la mémoire des deux jeux ne sert jamais en même temps.
        d.permanentPool.clear();
        d.transientPool.clear();
        d.viewZ = create(RHI::Format::R32Float);
        d.normalRoughness = create(RHI::Format::RGB10A2Unorm);
        d.motion = create(RHI::Format::RG16Float);
        d.radiance = create(RHI::Format::RGBA16Float);
        d.output = create(RHI::Format::RGBA16Float);
        const nrd::InstanceDesc& desc = *nrd::GetInstanceDesc(*d.instance);
        const auto fill = [&](std::vector<std::unique_ptr<RHI::Texture>>& pool, const nrd::TextureDesc* textures, std::uint32_t count) {
            for (std::uint32_t i = 0; i < count; ++i) {
                const std::optional<RHI::Format> format = ToRhi(textures[i].format);
                if (!format) {
                    error = "NRD : format de texture inconnu du RHI";
                }
                pool.push_back(format ? create(*format, textures[i].downsampleFactor) : nullptr);
            }
        };
        fill(d.permanentPool, desc.permanentPool, desc.permanentPoolSize);
        fill(d.transientPool, desc.transientPool, desc.transientPoolSize);
        if (!error.empty()) {
            d.failed = true;
            return std::unexpected(error);
        }

        const std::array<const RHI::Texture*, 5> inputs{targets.depth, targets.normals, targets.motion, targets.rays, targets.weight};
        for (std::uint32_t slot = 0; slot < inputs.size(); ++slot) {
            d.prepareGroup->SetTexture(slot, *inputs[slot], *d.pointSampler);
        }
        d.prepareGroup->SetStorageTexture(5, *d.viewZ);
        d.prepareGroup->SetStorageTexture(6, *d.normalRoughness);
        d.prepareGroup->SetStorageTexture(7, *d.motion);
        d.prepareGroup->SetStorageTexture(8, *d.radiance);
        d.composeGroup->SetTexture(0, *targets.weight, *d.pointSampler);
        d.composeGroup->SetTexture(1, *d.output, *d.pointSampler);
        d.composeGroup->SetStorageTexture(2, *targets.color);
        return {};
    }

    void ReflectionDenoiser::Denoise(RHI::CommandList& commands, std::uint32_t frameIndex, const MeshRenderer::RayShadowView& view,
                                     const TemporalView& temporal, float preExposure) {
        Impl& d = *m_impl;
        // L'historique garde l'exposition de sa première image : NRD ne voit pas la lumière changer quand l'œil
        // s'adapte.
        const float drift = preExposure / d.historyExposure;
        if (!d.historyValid || drift > MaxExposureDrift || drift < 1.0f / MaxExposureDrift) {
            d.historyValid = false;
            d.historyExposure = preExposure;
        }
        const NrdCamera camera = MakeCamera(view, d.extent);
        if (!d.SetFrame(camera, temporal)) {
            d.failed = true;
            Log::Error("NRD : réglages de l'image refusés");
            return;
        }

        // Un point relatif à cette caméra, plus son parcours, dans le clip de l'image précédente : lignes de la matrice.
        const auto row = [&](std::size_t r) {
            const auto& c = temporal.previousViewProjection.columns;
            const Math::Vector3f& delta = temporal.cameraDelta;
            return std::array{c[0][r], c[1][r], c[2][r], c[0][r] * delta.x + c[1][r] * delta.y + c[2][r] * delta.z + c[3][r]};
        };
        const DenoiseParams params{view.right, view.up, view.forward, row(0), row(1), row(3),
                                   {d.historyExposure / preExposure, preExposure / d.historyExposure, 0.0f, 0.0f}};
        const std::uint32_t groupsX = (d.extent.width + GroupSize - 1) / GroupSize;
        const std::uint32_t groupsY = (d.extent.height + GroupSize - 1) / GroupSize;

        constexpr RHI::TextureAccess storage = RHI::TextureAccess::Storage;
        const std::array<RHI::TextureUse, 4> written{{{d.viewZ.get(), storage, true, {}},
                                                      {d.normalRoughness.get(), storage, true, {}},
                                                      {d.motion.get(), storage, true, {}},
                                                      {d.radiance.get(), storage, true, {}}}};
        commands.UseTextures(written);
        commands.BindPipeline(*d.prepare);
        commands.SetBindGroup(0, *d.prepareGroup);
        commands.PushConstants(&params, sizeof(params));
        commands.Dispatch(groupsX, groupsY);

        d.RunNrd(commands, frameIndex);
        if (d.failed) {
            return;
        }

        commands.Use(*d.output, RHI::TextureAccess::Sampled);
        commands.BindPipeline(*d.compose);
        commands.SetBindGroup(1, *d.composeGroup);
        commands.PushConstants(&params, sizeof(params));
        commands.Dispatch(groupsX, groupsY);
        d.previousCamera = camera;
        d.historyValid = true;
    }

    void ReflectionDenoiser::ResetHistory() {
        m_impl->historyValid = false;
    }

    bool ReflectionDenoiser::HasFailed() const {
        return m_impl->failed;
    }
}
