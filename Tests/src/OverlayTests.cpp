#include "Check.hpp"
#include "Flux/Assets/Image.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"
#include "Renderer/OverlayRenderer.hpp"

#include <cstdio>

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
