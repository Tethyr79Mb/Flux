#include "Check.hpp"
#include "Flux/Assets/Image.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"
#include "Flux/UI/Perspective.hpp"
#include "Renderer/OverlayRenderer.hpp"
#include "Renderer/WorldScreenRenderer.hpp"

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

// Ombres portée et intérieure du shader de l'interface : la première ne passe pas sous la forme (cartes translucides), la
// seconde part du bord haut et s'éteint avant le centre.
bool RunOverlayShadowTests() {
    auto device = RHI::Device::CreateHeadless();
    if (!device) {
        return GpuMissing("ombres de l'interface", device.error().c_str());
    }
    auto overlay = OverlayRenderer::Create(**device, RHI::Format::BGRA8Srgb, RHI::Format::D32Float);
    if (!overlay) {
        std::printf("ÉCHEC %s\n", overlay.error().c_str());
        return false;
    }
    UI::DrawList& list = (*overlay)->GetDrawList();
    const Math::LinearColor black{0.0f, 0.0f, 0.0f, 1.0f};
    list.AddDropShadow({16.0f, 16.0f}, {48.0f, 48.0f}, black, 4.0f, 8.0f, 4.0f);
    list.AddRoundedRect({60.0f, 16.0f}, {76.0f, 48.0f}, black, -6.0f); // coins coupés
    list.AddInnerShadow({80.0f, 16.0f}, {112.0f, 48.0f}, black, 4.0f, 8.0f, 2.0f);
    // Incliné autour de son bord gauche : le droit s'éloigne, donc se rapproche du point de fuite et rapetisse.
    const std::size_t first = list.GetVertices().size();
    list.AddRoundedRect({116.0f, 8.0f}, {126.0f, 56.0f}, black, -2.0f);
    list.ApplyPerspective(first, UI::Perspective({116.0f, 32.0f}, {.yaw = 0.8f}, {120.0f, 32.0f}, 20.0f));

    constexpr RHI::Extent Size{128, 64};
    const std::span<const UI::Vertex> vertices = list.GetVertices();
    auto target = (**device).CreateRenderTarget(WorldScreenRenderer::Format, Size, true, false, 1, true);
    auto buffer = (**device).CreateBuffer({vertices.size_bytes(), RHI::BufferUsage::Vertex, RHI::MemoryType::Upload});
    auto result = (**device).CreateBuffer({.size = Size.width * Size.height * 4, .usage = RHI::BufferUsage::Storage, .memory = RHI::MemoryType::Readback});
    if (!target || !buffer || !result) {
        std::printf("ÉCHEC cible ou buffers des ombres de l'interface\n");
        return false;
    }
    (*buffer)->Write(vertices.data(), vertices.size_bytes(), 0);
    CHECK((**device).Submit([&](RHI::CommandList& commands) {
        commands.Use(**target, RHI::TextureAccess::ColorTarget, true);
        commands.BeginRenderPass({.clearColor = {1.0f, 1.0f, 1.0f, 1.0f}, .colorTarget = target->get()});
        (*overlay)->DrawScreen(commands, **buffer, 0, list, Size);
        commands.EndRenderPass();
        commands.Use(**target, RHI::TextureAccess::Sampled);
        commands.CopyTextureToBuffer(**target, **result);
    }));
    std::vector<std::uint8_t> pixels(Size.width * Size.height * 4);
    (*result)->Read(pixels.data(), pixels.size());
    const auto red = [&](std::uint32_t x, std::uint32_t y) { return static_cast<int>(pixels[(y * Size.width + x) * 4]); };
    CHECK(red(32, 32) == 255 && red(32, 45) == 255); // rien sous la forme
    CHECK(red(32, 50) < 200 && red(32, 50) < red(32, 13)); // l'ombre tombe vers le bas
    CHECK(red(61, 17) == 255 && red(68, 17) == 0 && red(61, 32) == 0);
    CHECK(red(96, 17) < 40 && red(96, 32) == 255);         // creux : noir en haut, rien au centre
    CHECK(red(117, 32) == 0 && red(117, 11) == 0 && red(120, 11) == 255 && red(124, 32) == 255);
    CHECK(red(96, 12) == 255 && red(96, 46) > red(96, 17)); // rien dehors, moins d'ombre en bas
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
