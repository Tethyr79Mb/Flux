#include "Assets/TextureCompression.hpp"

#include <bc7enc.h>
#include <rgbcx.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <mutex>
#include <thread>

namespace Flux {
    namespace {
        // sRGB vers linéaire sur 16 bits (précision gardée pour les sombres), et retour par recherche.
        struct SrgbTables
        {
            std::array<std::uint16_t, 256> toLinear{};
            SrgbTables() {
                for (int i = 0; i < 256; ++i) {
                    const float c = static_cast<float>(i) / 255.0f;
                    const float linear = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
                    toLinear[i] = static_cast<std::uint16_t>(std::lround(linear * 65535.0f));
                }
            }
            std::uint8_t ToSrgb(std::uint32_t linear) const {
                // La valeur sRGB dont le linéaire est le plus proche (tableau croissant).
                const auto upper = std::lower_bound(toLinear.begin(), toLinear.end(), linear);
                if (upper == toLinear.begin()) {
                    return 0;
                }
                if (upper == toLinear.end()) {
                    return 255;
                }
                const auto lower = upper - 1;
                return static_cast<std::uint8_t>((linear - *lower <= *upper - linear ? lower : upper) - toLinear.begin());
            }
        };

        const SrgbTables& Tables() {
            static const SrgbTables tables;
            return tables;
        }

        // Moitié d'une image (côtés arrondis en dessous, jamais moins de 1, comme Vulkan range les mips) : moyenne de
        // 2 x 2 pixels ; un côté de 1 répète son pixel, un côté impair perd sa dernière rangée (comme le blit du GPU).
        void Halve(const std::uint8_t* in, std::uint32_t width, std::uint32_t height, std::uint8_t* out, bool srgb) {
            const std::uint32_t halfWidth = std::max(width / 2, 1u);
            const std::uint32_t halfHeight = std::max(height / 2, 1u);
            const SrgbTables& tables = Tables();
            for (std::uint32_t y = 0; y < halfHeight; ++y) {
                const std::uint32_t y0 = std::min(2 * y, height - 1);
                const std::uint32_t y1 = std::min(2 * y + 1, height - 1);
                for (std::uint32_t x = 0; x < halfWidth; ++x) {
                    const std::uint32_t x0 = std::min(2 * x, width - 1);
                    const std::uint32_t x1 = std::min(2 * x + 1, width - 1);
                    const std::uint8_t* p[4] = {in + (static_cast<std::size_t>(y0) * width + x0) * 4,
                                                in + (static_cast<std::size_t>(y0) * width + x1) * 4,
                                                in + (static_cast<std::size_t>(y1) * width + x0) * 4,
                                                in + (static_cast<std::size_t>(y1) * width + x1) * 4};
                    std::uint8_t* o = out + (static_cast<std::size_t>(y) * halfWidth + x) * 4;
                    for (int c = 0; c < 4; ++c) {
                        if (srgb && c < 3) {
                            const std::uint32_t sum = tables.toLinear[p[0][c]] + tables.toLinear[p[1][c]]
                                                    + tables.toLinear[p[2][c]] + tables.toLinear[p[3][c]];
                            o[c] = tables.ToSrgb((sum + 2) / 4);
                        } else {
                            o[c] = static_cast<std::uint8_t>((p[0][c] + p[1][c] + p[2][c] + p[3][c] + 2) / 4);
                        }
                    }
                }
            }
        }

        // Blocs des rangées [firstRow, endRow) (en blocs de 4 pixels) d'une image, à leur place dans out (toute l'image).
        // params : ceux de BC7 ; nul : BC5 (rouge et vert).
        void CompressRows(std::span<const std::uint8_t> rgba, std::uint32_t width, std::uint32_t height,
                          const bc7enc_compress_block_params* params, std::uint32_t firstRow, std::uint32_t endRow,
                          std::span<std::uint8_t> out) {
            const std::uint32_t blocksX = (width + 3) / 4;
            std::uint8_t pixels[16 * 4];
            for (std::uint32_t by = firstRow; by < endRow; ++by) {
                for (std::uint32_t bx = 0; bx < blocksX; ++bx) {
                    // Bords des petits mips (moins de 4 pixels) : le dernier pixel répété.
                    for (std::uint32_t y = 0; y < 4; ++y) {
                        const std::uint32_t sy = std::min(by * 4 + y, height - 1);
                        for (std::uint32_t x = 0; x < 4; ++x) {
                            const std::uint32_t sx = std::min(bx * 4 + x, width - 1);
                            std::memcpy(pixels + (y * 4 + x) * 4, rgba.data() + (static_cast<std::size_t>(sy) * width + sx) * 4, 4);
                        }
                    }
                    std::uint8_t* block = out.data() + (static_cast<std::size_t>(by) * blocksX + bx) * 16;
                    if (params) {
                        bc7enc_compress_block(block, pixels, params);
                    } else {
                        rgbcx::encode_bc5(block, pixels);
                    }
                }
            }
        }

        // Niveau de qualité le plus rapide (uber 0) : les niveaux plus lents coûtent 1,5 à 3 fois plus pour un gain à
        // peine visible, et tout passe par un cache disque (TextureCache, sol des planètes) : refait quand une image change.
        bc7enc_compress_block_params Params(bool perceptual) {
            static std::once_flag initialized;
            std::call_once(initialized, [] { bc7enc_compress_block_init(); });
            bc7enc_compress_block_params params;
            bc7enc_compress_block_params_init(&params);
            if (!perceptual) {
                bc7enc_compress_block_params_init_linear_weights(&params);
            }
            return params;
        }

        void InitBC5() {
            static std::once_flag initialized;
            std::call_once(initialized, [] { rgbcx::init(); });
        }
    }

    std::uint32_t MipLevelCount(std::uint32_t size) {
        return static_cast<std::uint32_t>(std::bit_width(std::max(size, 1u)));
    }

    std::uint32_t MipLevelCount(std::uint32_t width, std::uint32_t height) {
        return MipLevelCount(std::max(width, height));
    }

    std::size_t MipChainSize(std::uint32_t width, std::uint32_t height) {
        std::size_t total = 0;
        for (std::uint32_t level = 0; level < MipLevelCount(width, height); ++level) {
            total += static_cast<std::size_t>(std::max(width >> level, 1u)) * std::max(height >> level, 1u) * 4;
        }
        return total;
    }

    std::vector<std::uint8_t> BuildMips(std::span<const std::uint8_t> rgba, std::uint32_t width, std::uint32_t height, bool srgb) {
        std::vector<std::uint8_t> levels(MipChainSize(width, height));
        std::memcpy(levels.data(), rgba.data(), static_cast<std::size_t>(width) * height * 4);
        std::size_t at = 0;
        for (std::uint32_t level = 0; level + 1 < MipLevelCount(width, height); ++level) {
            const std::uint32_t w = std::max(width >> level, 1u);
            const std::uint32_t h = std::max(height >> level, 1u);
            const std::size_t bytes = static_cast<std::size_t>(w) * h * 4;
            Halve(levels.data() + at, w, h, levels.data() + at + bytes, srgb);
            at += bytes;
        }
        return levels;
    }

    std::size_t BC7Size(std::uint32_t width, std::uint32_t height) {
        return static_cast<std::size_t>((width + 3) / 4) * ((height + 3) / 4) * 16;
    }

    std::size_t BC7MipsSize(std::uint32_t width, std::uint32_t height, std::uint32_t levels) {
        std::size_t total = 0;
        for (std::uint32_t level = 0; level < levels; ++level) {
            total += BC7Size(std::max(width >> level, 1u), std::max(height >> level, 1u));
        }
        return total;
    }

    void CompressBC7(std::span<const std::uint8_t> rgba, std::uint32_t width, std::uint32_t height, bool perceptual,
                     std::span<std::uint8_t> out) {
        const bc7enc_compress_block_params params = Params(perceptual);
        CompressRows(rgba, width, height, &params, 0, (height + 3) / 4, out);
    }

    std::vector<std::uint8_t> CompressMips(std::span<const std::uint8_t> mips, std::uint32_t width, std::uint32_t height,
                                           std::uint32_t levels, BlockFormat format, unsigned threads) {
        // Bandes de 16 rangées de blocs (64 pixels) prises une à une par les fils : une 4096 en fait 64 au niveau 0,
        // assez pour répartir, et chaque bande écrit ses propres blocs.
        constexpr std::uint32_t BandRows = 16;
        struct Band
        {
            std::size_t pixels; // début du niveau dans mips
            std::size_t blocks; // début du niveau dans le résultat
            std::uint32_t width, height, firstRow, endRow;
        };
        std::vector<Band> bands;
        std::size_t pixelAt = 0;
        std::size_t blockAt = 0;
        for (std::uint32_t level = 0; level < levels; ++level) {
            const std::uint32_t w = std::max(width >> level, 1u);
            const std::uint32_t h = std::max(height >> level, 1u);
            const std::uint32_t rows = (h + 3) / 4;
            for (std::uint32_t row = 0; row < rows; row += BandRows) {
                bands.push_back({pixelAt, blockAt, w, h, row, std::min(row + BandRows, rows)});
            }
            pixelAt += static_cast<std::size_t>(w) * h * 4;
            blockAt += BC7Size(w, h);
        }
        if (pixelAt > mips.size()) {
            return {};
        }
        std::vector<std::uint8_t> out(blockAt);
        const bc7enc_compress_block_params params = Params(format == BlockFormat::BC7Color);
        const bc7enc_compress_block_params* bc7 = format == BlockFormat::BC5 ? nullptr : &params;
        if (!bc7) {
            InitBC5();
        }
        std::atomic<std::size_t> next = 0;
        const auto work = [&] {
            for (std::size_t i = next++; i < bands.size(); i = next++) {
                const Band& band = bands[i];
                CompressRows(mips.subspan(band.pixels, static_cast<std::size_t>(band.width) * band.height * 4), band.width,
                             band.height, bc7, band.firstRow, band.endRow,
                             std::span(out).subspan(band.blocks, BC7Size(band.width, band.height)));
            }
        };
        {
            std::vector<std::jthread> workers;
            for (unsigned t = 1; t < std::min<std::size_t>(std::max(threads, 1u), bands.size()); ++t) {
                workers.emplace_back(work);
            }
            work();
        }
        return out;
    }
}
