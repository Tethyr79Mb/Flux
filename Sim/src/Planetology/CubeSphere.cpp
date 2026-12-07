#include "Flux/Planetology/CubeSphere.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace Flux::Planetology {
    namespace {
        constexpr double QuarterPi = 0.25 * std::numbers::pi;
    }

    Math::Vector3d GetFaceAxisS(std::uint32_t face) {
        return CubeFaces[face % 6].s;
    }

    Math::Vector3d GetFaceAxisT(std::uint32_t face) {
        return CubeFaces[face % 6].t;
    }

    Math::Vector3d GetFaceNormal(std::uint32_t face) {
        return CubeFaces[face % 6].normal;
    }

    Math::Vector3d DirectionFromFace(std::uint32_t face, double s, double t) {
        const CubeFace& f = CubeFaces[face % 6];
        const double a = std::tan(s * QuarterPi);
        const double b = std::tan(t * QuarterPi);
        return Math::Normalize(f.normal + f.s * a + f.t * b);
    }

    void FaceFromDirection(const Math::Vector3d& direction, std::uint32_t& face, double& s, double& t) {
        const double ax = std::abs(direction.x);
        const double ay = std::abs(direction.y);
        const double az = std::abs(direction.z);
        if (ax >= ay && ax >= az) {
            face = direction.x >= 0.0 ? 0 : 1;
        } else if (ay >= az) {
            face = direction.y >= 0.0 ? 2 : 3;
        } else {
            face = direction.z >= 0.0 ? 4 : 5;
        }
        const CubeFace& f = CubeFaces[face];
        const double along = Math::Dot(direction, f.normal);
        if (along <= 0.0) {
            s = t = 0.0; // direction nulle
            return;
        }
        const Math::Vector3d onCube = direction / along;
        s = std::atan(Math::Dot(onCube, f.s)) / QuarterPi;
        t = std::atan(Math::Dot(onCube, f.t)) / QuarterPi;
    }

    Math::Vector3d DirectionInTile(TileKey key, double u, double v) {
        const CubeFace& f = CubeFaces[key.face % 6];
        const auto tangent = [&](std::uint32_t first, double at) {
            const std::uint32_t cell = std::min(static_cast<std::uint32_t>(std::max(at, 0.0)), TileQuads - 1);
            const auto index = static_cast<std::int64_t>(first) * TileQuads + cell;
            const double a = std::tan(GridToFace(index, key.level) * QuarterPi);
            const double b = std::tan(GridToFace(index + 1, key.level) * QuarterPi);
            return a + (b - a) * (at - static_cast<double>(cell));
        };
        return Math::Normalize(f.normal + f.s * tangent(key.x, u) + f.t * tangent(key.y, v));
    }

    TileKey FindTile(const Math::Vector3d& direction, std::uint32_t level) {
        std::uint32_t face = 0;
        double s = 0.0;
        double t = 0.0;
        FaceFromDirection(direction, face, s, t);
        const double tiles = static_cast<double>(std::uint64_t{1} << level);
        const auto cell = [&](double value) {
            return static_cast<std::uint32_t>(std::clamp(std::floor((value + 1.0) * 0.5 * tiles), 0.0, tiles - 1.0));
        };
        return {static_cast<std::uint8_t>(face), static_cast<std::uint8_t>(level), cell(s), cell(t)};
    }

    std::vector<std::uint32_t> BuildTileIndices(std::uint32_t step) {
        // Rangés par quart (ceux de l'enfant 0, puis 1, 2, 3) : un quart se dessine seul (PlanetRenderer::VisitNode).
        constexpr std::uint32_t Half = TileQuads / 2;
        const auto quarter = [](double i, double j) { return (i < Half ? 0u : 1u) + (j < Half ? 0u : 2u); };
        std::array<std::vector<std::uint32_t>, 4> quarters;
        for (std::uint32_t j = 0; j < TileQuads; j += step) {
            for (std::uint32_t i = 0; i < TileQuads; i += step) {
                const std::uint32_t a = j * TileSide + i;
                const std::uint32_t b = a + step;
                const std::uint32_t c = a + step * TileSide + step;
                const std::uint32_t d = a + step * TileSide;
                quarters[quarter(i, j)].insert(quarters[quarter(i, j)].end(), {a, b, c, a, c, d});
            }
        }
        // Le bord de la grille, dans l'ordre des jupes (BuildTile).
        const auto border = [](std::uint32_t edge, std::uint32_t k) {
            switch (edge) {
                case 0: return k;                                               // bas, s croissant
                case 1: return k * TileSide + TileQuads;                        // droite, t croissant
                case 2: return TileQuads * TileSide + (TileQuads - k);          // haut, s décroissant
                default: return (TileQuads - k) * TileSide;                     // gauche, t décroissant
            }
        };
        for (std::uint32_t edge = 0; edge < 4; ++edge) {
            const std::uint32_t first = TileSide * TileSide + edge * TileSide;
            for (std::uint32_t k = 0; k < TileQuads; k += step) {
                const std::uint32_t top0 = border(edge, k);
                const std::uint32_t top1 = border(edge, k + step);
                const std::uint32_t low0 = first + k;
                const std::uint32_t low1 = first + k + step;
                // Au quart qui contient le milieu de ce bout de bord.
                std::vector<std::uint32_t>& to = quarters[quarter(0.5 * (top0 % TileSide + top1 % TileSide),
                                                                  0.5 * (top0 / TileSide + top1 / TileSide))];
                // Tournée vers l'extérieur de la tuile : (bord, jupe, bord suivant) puis (bord suivant, jupe, jupe suivante).
                to.insert(to.end(), {top0, low0, top1, top1, low0, low1});
            }
        }
        std::vector<std::uint32_t> indices;
        indices.reserve(4 * TileQuarterIndexCount(step));
        for (const std::vector<std::uint32_t>& part : quarters) {
            indices.insert(indices.end(), part.begin(), part.end());
        }
        return indices;
    }
}
