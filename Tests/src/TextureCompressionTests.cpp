// Textures compressées du sol des planètes et des modèles : mips calculés sur le CPU, compression BC7 (bc7enc) et BC5
// (rgbcx), relues par leurs décodeurs, et cache disque des images des modèles.
#include "Check.hpp"

#include "Assets/TextureCache.hpp"
#include "Assets/TextureCompression.hpp"

#include <bc7decomp.h>
#include <rgbcx.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <vector>

using namespace Flux;

bool RunTextureCompressionTests() {
    CHECK(MipLevelCount(2048) == 12 && MipLevelCount(1) == 1 && MipLevelCount(4) == 3);
    CHECK(BC7Size(2048, 2048) == 512u * 512u * 16u && BC7Size(2, 1) == 16 && BC7Size(5, 4) == 32);

    // 2 x 2 : noir et blanc en damier, alpha 0 et 255. Moyenne linéaire (128), ou en lumière pour le sRGB (188).
    const std::vector<std::uint8_t> checker{0, 0, 0, 0, 255, 255, 255, 255, 255, 255, 255, 255, 0, 0, 0, 0};
    const std::vector<std::uint8_t> linear = BuildMips(checker, 2, 2, false);
    CHECK(linear.size() == (4 + 1) * 4);
    CHECK(linear[16] == 128 && linear[19] == 128);
    const std::vector<std::uint8_t> srgb = BuildMips(checker, 2, 2, true);
    CHECK(srgb[16] == 188 && srgb[17] == 188 && srgb[19] == 128); // l'alpha reste linéaire

    // Image de 16 x 16 en dégradés et bruit (comme une texture de sol) : relue à moins de 3 niveaux d'écart en moyenne.
    constexpr std::uint32_t Size = 16;
    std::vector<std::uint8_t> image(Size * Size * 4);
    std::uint32_t seed = 12345;
    for (std::uint32_t i = 0; i < Size * Size; ++i) {
        seed = seed * 1664525u + 1013904223u;
        const std::uint32_t noise = (seed >> 24) % 24;
        image[i * 4] = static_cast<std::uint8_t>(80 + (i % Size) * 6 + noise);
        image[i * 4 + 1] = static_cast<std::uint8_t>(60 + (i / Size) * 5 + noise);
        image[i * 4 + 2] = static_cast<std::uint8_t>(40 + noise);
        image[i * 4 + 3] = static_cast<std::uint8_t>(120 + (i % Size) * 4);
    }
    std::vector<std::uint8_t> blocks(BC7Size(Size, Size));
    CompressBC7(image, Size, Size, true, blocks);
    double error = 0.0;
    for (std::uint32_t by = 0; by < Size / 4; ++by) {
        for (std::uint32_t bx = 0; bx < Size / 4; ++bx) {
            bc7decomp::color_rgba pixels[16];
            CHECK(bc7decomp::unpack_bc7(blocks.data() + (by * (Size / 4) + bx) * 16, pixels));
            for (std::uint32_t p = 0; p < 16; ++p) {
                const std::uint32_t at = ((by * 4 + p / 4) * Size + bx * 4 + p % 4) * 4;
                for (std::uint32_t c = 0; c < 4; ++c) {
                    error += std::abs(static_cast<int>(pixels[p].m_comps[c]) - static_cast<int>(image[at + c]));
                }
            }
        }
    }
    CHECK(error / (Size * Size * 4) < 3.0);

    // Plus petite que 4 x 4 (derniers mips) : un bloc entier, les pixels qui manquent répètent le bord.
    const std::vector<std::uint8_t> tiny{200, 100, 50, 255};
    std::vector<std::uint8_t> block(BC7Size(1, 1));
    CompressBC7(tiny, 1, 1, true, block);
    bc7decomp::color_rgba pixels[16];
    CHECK(bc7decomp::unpack_bc7(block.data(), pixels));
    CHECK(std::abs(pixels[15].m_comps[0] - 200) <= 2 && std::abs(pixels[15].m_comps[2] - 50) <= 2);

    // Image rectangulaire (images des modèles) : 4 x 2, puis 2 x 1, puis 1 x 1, comme Vulkan range les niveaux.
    CHECK(MipLevelCount(4, 2) == 3 && MipChainSize(4, 2) == (8 + 2 + 1) * 4u);
    CHECK(BC7MipsSize(4, 2, 3) == 3 * 16u && BC7MipsSize(16, 8, 5) == (8 + 2 + 1 + 1 + 1) * 16u);
    std::vector<std::uint8_t> wide(4 * 2 * 4);
    for (std::size_t i = 0; i < wide.size(); i += 4) {
        wide[i] = static_cast<std::uint8_t>(i < 16 ? 0 : 200); // rangée du haut noire, du bas à 200
        wide[i + 3] = 255;
    }
    const std::vector<std::uint8_t> wideMips = BuildMips(wide, 4, 2, false);
    CHECK(wideMips.size() == MipChainSize(4, 2));
    CHECK(wideMips[32] == 100 && wideMips[36] == 100 && wideMips[40] == 100 && wideMips[43] == 255);

    // Compression des niveaux sur plusieurs fils : mêmes blocs que niveau par niveau sur un seul.
    std::vector<std::uint8_t> big(64 * 32 * 4);
    for (std::size_t i = 0; i < big.size(); ++i) {
        seed = seed * 1664525u + 1013904223u;
        big[i] = static_cast<std::uint8_t>((i * 7) % 256 ^ (seed >> 28));
    }
    const std::uint32_t bigLevels = MipLevelCount(64, 32);
    const std::vector<std::uint8_t> bigMips = BuildMips(big, 64, 32, true);
    const std::vector<std::uint8_t> parallel = CompressMips(bigMips, 64, 32, bigLevels, BlockFormat::BC7Color, 3);
    CHECK(parallel.size() == BC7MipsSize(64, 32, bigLevels));
    std::vector<std::uint8_t> serial(parallel.size());
    std::size_t pixelAt = 0;
    std::size_t blockAt = 0;
    for (std::uint32_t level = 0; level < bigLevels; ++level) {
        const std::uint32_t w = std::max(64u >> level, 1u);
        const std::uint32_t h = std::max(32u >> level, 1u);
        CompressBC7(std::span(bigMips).subspan(pixelAt, w * h * 4), w, h, true, std::span(serial).subspan(blockAt, BC7Size(w, h)));
        pixelAt += w * h * 4;
        blockAt += BC7Size(w, h);
    }
    CHECK(parallel == serial);
    CHECK(CompressMips(std::span(bigMips).first(100), 64, 32, bigLevels, BlockFormat::BC7Color, 1).empty()); // trop court

    // Cache disque : la première fois compressée et écrite, ensuite relue telle quelle ; un autre usage (données) ou
    // une autre image a son propre fichier.
    const std::filesystem::path cache = std::filesystem::temp_directory_path() / "FluxTests-TextureCache";
    std::error_code fileError;
    std::filesystem::remove_all(cache, fileError);
    ImageData source;
    source.size = {64, 32};
    source.rgba = big;
    const CompressedTexture first = CompressTexture(source, TextureUse::Color, 0.0f, cache, 2);
    CHECK(first.levels == bigLevels && first.blocks == parallel);
    const auto files = [&] {
        std::size_t count = 0;
        for (const auto& entry : std::filesystem::directory_iterator(cache, fileError)) {
            count += entry.path().extension() == ".bc7" ? 1 : 0;
        }
        return count;
    };
    CHECK(files() == 1);
    const CompressedTexture again = CompressTexture(source, TextureUse::Color, 0.0f, cache, 1);
    CHECK(again.levels == first.levels && again.blocks == first.blocks && files() == 1);
    const CompressedTexture data = CompressTexture(source, TextureUse::Data, 0.0f, cache, 1);
    CHECK(data.levels == bigLevels && data.blocks.size() == first.blocks.size() && files() == 2);
    source.rgba[5] ^= 0xFF;
    CHECK(!CompressTexture(source, TextureUse::Color, 0.0f, cache, 1).blocks.empty() && files() == 3);
    // Carte de normales en BC5 : rouge et vert gardés à 1 niveau près, chaque bloc décodé ; propre fichier de cache.
    ImageData normals;
    normals.size = {16, 16};
    normals.rgba.resize(16 * 16 * 4);
    for (std::size_t p = 0; p < 16 * 16; ++p) {
        normals.rgba[p * 4] = static_cast<std::uint8_t>(96 + (p % 16) * 4);
        normals.rgba[p * 4 + 1] = static_cast<std::uint8_t>(160 - (p / 16) * 3);
        normals.rgba[p * 4 + 2] = 230;
        normals.rgba[p * 4 + 3] = 255;
    }
    const CompressedTexture bc5 = CompressTexture(normals, TextureUse::Normal, 0.0f, cache, 2);
    CHECK(bc5.levels == 5 && bc5.blocks.size() == BC7MipsSize(16, 16, 5) && files() == 4);
    int worst = 0;
    for (std::uint32_t b = 0; b < 16; ++b) {
        std::uint8_t decoded[16 * 4]{};
        rgbcx::unpack_bc5(bc5.blocks.data() + b * 16, decoded);
        for (std::uint32_t p = 0; p < 16; ++p) {
            const std::uint32_t at = (((b / 4) * 4 + p / 4) * 16 + (b % 4) * 4 + p % 4) * 4;
            for (std::uint32_t c = 0; c < 2; ++c) {
                worst = std::max(worst, std::abs(decoded[p * 4 + c] - normals.rgba[at + c]));
            }
        }
    }
    CHECK(worst <= 2);

    // Sans cache, ou image invalide.
    CHECK(CompressTexture(source, TextureUse::Color, 0.0f, {}, 1).levels == bigLevels && files() == 4);
    source.rgba.resize(10);
    CHECK(CompressTexture(source, TextureUse::Color, 0.0f, cache, 1).blocks.empty());
    std::filesystem::remove_all(cache, fileError);
    return true;
}
