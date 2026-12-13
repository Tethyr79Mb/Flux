#pragma once

#include "Flux/Assets/Model.hpp"
#include "Flux/Planetology/Planet.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>

namespace Flux::Planetology {
    // Sommet compact d'une tuile de planète, 32 octets au lieu de 60 (ModelVertex + MorphVertex) : le même que
    // shaders/TileVertex.slang, qui dit la disposition des mots. Écrit par le GPU pour les tuiles (PlanetTile.slang), par
    // le CPU pour les rubans des rivières (RiverRenderer) ; relu par les tests (PlanetTileCompute::ReadTile).
    struct PackedTileVertex
    {
        std::array<std::uint32_t, 8> words;
    };
    static_assert(sizeof(PackedTileVertex) == 32);

    // Doit correspondre à TileBox dans shaders/TileVertex.slang (deux float4) : position = low + q * step, glissement =
    // s * morphStep. morphStep négatif (FloatTileBox) : position en float, sans glissement (rubans des rivières).
    struct TileBox
    {
        Math::Vector3f low;
        float morphStep = 0.0f;
        Math::Vector3f step;
        float unused = 0.0f;
    };
    static_assert(sizeof(TileBox) == 32);

    // Boîte de positions entre low et high, et de glissements jusqu'à morphLength (m).
    inline TileBox MakeTileBox(const Math::Vector3f& low, const Math::Vector3f& high, float morphLength) {
        return {low, morphLength * (1.0f / 32767.0f), (high - low) * (1.0f / 65535.0f), 0.0f};
    }

    inline constexpr TileBox FloatTileBox{{}, -1.0f, {}, 0.0f};

    namespace TileVertexDetail {
        inline std::uint32_t PackNormal(const Math::Vector3f& normal) {
            Math::Vector3f n = normal * (1.0f / (std::abs(normal.x) + std::abs(normal.y) + std::abs(normal.z)));
            float ex = n.x;
            float ey = n.y;
            if (n.z < 0.0f) {
                ex = (1.0f - std::abs(n.y)) * (n.x >= 0.0f ? 1.0f : -1.0f);
                ey = (1.0f - std::abs(n.x)) * (n.y >= 0.0f ? 1.0f : -1.0f);
            }
            const auto quantize = [](float e) {
                return static_cast<std::uint32_t>(std::round(std::clamp(e * 0.5f + 0.5f, 0.0f, 1.0f) * 65535.0f));
            };
            return quantize(ex) | (quantize(ey) << 16);
        }

        inline Math::Vector3f UnpackNormal(std::uint32_t packed) {
            const float ex = static_cast<float>(packed & 0xFFFFu) * (2.0f / 65535.0f) - 1.0f;
            const float ey = static_cast<float>(packed >> 16) * (2.0f / 65535.0f) - 1.0f;
            Math::Vector3f n{ex, ey, 1.0f - std::abs(ex) - std::abs(ey)};
            const float fold = std::clamp(-n.z, 0.0f, 1.0f);
            n.x += n.x >= 0.0f ? -fold : fold;
            n.y += n.y >= 0.0f ? -fold : fold;
            return Math::Normalize(n);
        }

        inline std::uint32_t Quantize(float value, float step, float lowest, float highest) {
            return static_cast<std::uint32_t>(std::clamp(std::round(value / std::max(step, 1.0e-30f)), lowest, highest) - lowest);
        }
    }

    inline PackedTileVertex PackTileVertex(const TileBox& box, const ModelVertex& vertex, const MorphVertex& morph) {
        using namespace TileVertexDetail;
        const Math::Vector3f p = vertex.position - box.low;
        const std::uint32_t px = Quantize(p.x, box.step.x, 0.0f, 65535.0f);
        const std::uint32_t py = Quantize(p.y, box.step.y, 0.0f, 65535.0f);
        const std::uint32_t pz = Quantize(p.z, box.step.z, 0.0f, 65535.0f);
        const std::uint32_t mx = Quantize(morph.offset.x, box.morphStep, -32767.0f, 32767.0f);
        const std::uint32_t my = Quantize(morph.offset.y, box.morphStep, -32767.0f, 32767.0f);
        const std::uint32_t mz = Quantize(morph.offset.z, box.morphStep, -32767.0f, 32767.0f);
        if (box.morphStep < 0.0f) {
            return {{std::bit_cast<std::uint32_t>(vertex.position.x), std::bit_cast<std::uint32_t>(vertex.position.y),
                     std::bit_cast<std::uint32_t>(vertex.position.z), PackNormal(vertex.normal), PackNormal(morph.normal),
                     std::bit_cast<std::uint32_t>(vertex.uv.x), std::bit_cast<std::uint32_t>(vertex.uv.y),
                     std::bit_cast<std::uint32_t>(morph.lake)}};
        }
        return {{px | (py << 16), pz | (mx << 16), my | (mz << 16), PackNormal(vertex.normal), PackNormal(morph.normal),
                 std::bit_cast<std::uint32_t>(vertex.uv.x), std::bit_cast<std::uint32_t>(vertex.uv.y),
                 std::bit_cast<std::uint32_t>(morph.lake)}};
    }

    inline void UnpackTileVertex(const TileBox& box, const PackedTileVertex& packed, ModelVertex& vertex, MorphVertex& morph) {
        using namespace TileVertexDetail;
        const auto& w = packed.words;
        const auto low = [](std::uint32_t word) { return static_cast<float>(word & 0xFFFFu); };
        const auto high = [](std::uint32_t word) { return static_cast<float>(word >> 16); };
        const bool floats = box.morphStep < 0.0f;
        vertex.position = floats ? Math::Vector3f{std::bit_cast<float>(w[0]), std::bit_cast<float>(w[1]), std::bit_cast<float>(w[2])}
                                 : box.low + Math::Vector3f{low(w[0]) * box.step.x, high(w[0]) * box.step.y, low(w[1]) * box.step.z};
        vertex.normal = UnpackNormal(w[3]);
        vertex.uv = {std::bit_cast<float>(w[5]), std::bit_cast<float>(w[6])};
        morph.offset = floats ? Math::Vector3f{} : Math::Vector3f{high(w[1]) - 32767.0f, low(w[2]) - 32767.0f, high(w[2]) - 32767.0f} * box.morphStep;
        morph.normal = UnpackNormal(w[4]);
        morph.lake = std::bit_cast<float>(w[7]);
    }
}
