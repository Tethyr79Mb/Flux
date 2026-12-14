#pragma once

#include "Flux/Export.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace Flux {
    // Préparation des textures compressées sur le CPU (sol des planètes, images des modèles) : niveaux de mip, que le
    // GPU ne sait pas réduire dans un format compressé, puis compression BC7 (bc7enc) ou BC5 (rgbcx).

    // Nombre de niveaux jusqu'à 1 x 1.
    FLUX_API std::uint32_t MipLevelCount(std::uint32_t size);
    FLUX_API std::uint32_t MipLevelCount(std::uint32_t width, std::uint32_t height);
    // Octets de tous les niveaux d'une image RGBA8.
    FLUX_API std::size_t MipChainSize(std::uint32_t width, std::uint32_t height);

    // Tous les niveaux d'une image RGBA8 de width x height, à la suite (niveau 0 compris, recopié), chacun moitié du
    // précédent arrondi en dessous, comme Vulkan les range. Chaque pixel est la moyenne de 2 x 2 pixels du niveau
    // précédent ; srgb : moyenne des couleurs en linéaire (comme le GPU sur une image sRGB), l'alpha reste linéaire.
    FLUX_API std::vector<std::uint8_t> BuildMips(std::span<const std::uint8_t> rgba, std::uint32_t width, std::uint32_t height,
                                                 bool srgb);

    // Octets d'une image width x height en BC7 : un bloc de 16 octets par carré de 4 x 4 (bords complétés). Même
    // taille en BC5.
    FLUX_API std::size_t BC7Size(std::uint32_t width, std::uint32_t height);
    // Les mêmes pour `levels` niveaux de mip à la suite.
    FLUX_API std::size_t BC7MipsSize(std::uint32_t width, std::uint32_t height, std::uint32_t levels);
    // Compresse une image RGBA8 en BC7 dans out (BC7Size octets). perceptual : erreur mesurée comme l'œil la voit
    // (couleurs) ; sinon chaque canal compte autant (normales, données). Plusieurs fils peuvent compresser à la fois.
    FLUX_API void CompressBC7(std::span<const std::uint8_t> rgba, std::uint32_t width, std::uint32_t height, bool perceptual,
                              std::span<std::uint8_t> out);
    enum class BlockFormat : std::uint8_t {
        BC7Color, // erreur pesée comme l'œil la voit
        BC7Data, // chaque canal compte autant
        BC5, // rouge et vert seuls, chacun sur 8 octets : normales (z recalculé par le shader)
    };
    // Compresse `levels` niveaux à la suite (BuildMips) sur `threads` fils, celui-ci compris ; BC7MipsSize octets
    // rendus, vide si mips est trop court.
    FLUX_API std::vector<std::uint8_t> CompressMips(std::span<const std::uint8_t> mips, std::uint32_t width,
                                                    std::uint32_t height, std::uint32_t levels, BlockFormat format,
                                                    unsigned threads);
}
