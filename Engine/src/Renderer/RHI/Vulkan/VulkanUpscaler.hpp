#pragma once

#include "Flux/Renderer/RHI/RHI.hpp"

#include <expected>
#include <memory>
#include <string>

namespace Flux::Vk {
    class Device;

    // RHI::Upscaler par FSR d'AMD : 4.1 ou 3.1 selon le GPU (amd_fidelityfx_loader_vk.dll et
    // amd_fidelityfx_upscaler_vk.dll, à côté de l'exe, chargées ici).
    std::expected<std::unique_ptr<RHI::Upscaler>, std::string> CreateFsrUpscaler(const Device& device, RHI::Extent outputSize);
}
