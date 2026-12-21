#include "Check.hpp"
#include "Flux/Assets/Image.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"
#include "Renderer/OverlayRenderer.hpp"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace Flux;

namespace {
    ImageData Plain(int width, int height) {
        ImageData image;
        image.size = {width, height};
        image.rgba.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4, 200);
        return image;
    }
}

// Images de l'interface créées en mémoire et réécrites (planche des vignettes de l'éditeur).
bool RunOverlayGpuTests() {
    auto device = RHI::Device::CreateHeadless();
    if (!device) {
        return GpuMissing("images de l'interface", device.error().c_str());
    }
    auto overlay = OverlayRenderer::Create(**device, RHI::Format::BGRA8Srgb, RHI::Format::D32Float);
    if (!overlay) {
        std::printf("ÉCHEC %s\n", overlay.error().c_str());
        return false;
    }
    const std::optional<UI::TextureInfo> created = (*overlay)->CreateTexture(Plain(64, 32));
    CHECK(created && created->id != UI::FontTexture && created->size == Math::Vector2i(64, 32));
    // Réécrite, à une autre taille : même id, l'interface n'a rien à changer.
    CHECK((*overlay)->UpdateTexture(created->id, Plain(128, 128)));
    // Refusées : l'atlas de la police, un id jamais donné, une image incomplète.
    CHECK(!(*overlay)->UpdateTexture(UI::FontTexture, Plain(8, 8)));
    CHECK(!(*overlay)->UpdateTexture(created->id + 100, Plain(8, 8)));
    ImageData broken = Plain(8, 8);
    broken.rgba.resize(10);
    CHECK(!(*overlay)->UpdateTexture(created->id, broken));
    return true;
}

// Pixels d'une cible de rendu relus par le CPU (vignettes des modèles : Renderer::ReadViewImage).
bool RunTextureReadTests() {
    auto device = RHI::Device::CreateHeadless();
    if (!device) {
        return GpuMissing("lecture d'une texture", device.error().c_str());
    }
    auto target = (**device).CreateRenderTarget(RHI::Format::RGBA8Unorm, {8, 4}, true, false, 1, true);
    auto buffer = (**device).CreateBuffer({.size = 8 * 4 * 4, .usage = RHI::BufferUsage::Storage, .memory = RHI::MemoryType::Readback});
    if (!target || !buffer) {
        std::printf("ÉCHEC %s\n", !target ? target.error().c_str() : buffer.error().c_str());
        return false;
    }
    CHECK((**device).Submit([&](RHI::CommandList& commands) {
        commands.Use(**target, RHI::TextureAccess::ColorTarget, true);
        commands.BeginRenderPass({.clearColor = {1.0f, 0.5f, 0.0f}, .colorTarget = target->get()});
        commands.EndRenderPass();
        commands.Use(**target, RHI::TextureAccess::Sampled);
        commands.CopyTextureToBuffer(**target, **buffer);
    }));
    std::vector<std::uint8_t> pixels(8 * 4 * 4);
    (*buffer)->Read(pixels.data(), pixels.size());
    // Toute l'image, dans l'ordre RGBA du format : rouge plein, vert à moitié (UNORM : 128 ou 127), bleu nul.
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
        CHECK(pixels[i] == 255 && std::abs(static_cast<int>(pixels[i + 1]) - 128) <= 1 && pixels[i + 2] == 0);
    }
    // La texture garde son usage : de nouveau lisible par les shaders, copiable encore.
    CHECK((**device).Submit([&](RHI::CommandList& commands) { commands.CopyTextureToBuffer(**target, **buffer); }));
    return true;
}
