#pragma once

#include "Flux/SimExport.hpp"
#include "Flux/Math/Vector3.hpp"

#include <array>
#include <cstdint>
#include <vector>

// Cube-sphère : un cube dont chaque face est une grille, poussée sur la sphère. Chaque face est un arbre de tuiles
// (quadtree) : une tuile de niveau n se coupe en 4 de niveau n + 1, de plus en plus fines près de la caméra. Ce fichier
// ne connaît que la géométrie (faces, projection, tuiles, indices) ; le relief qui la déforme est Terrain (Planet.hpp).
// Recherche et choix : /mnt/project-files/Recherche/cube-sphere-planetes.md.
namespace Flux::Planetology {
    // Quadrillage d'une tuile (de côté), le même à tous les niveaux.
    constexpr std::uint32_t TileQuads = 32;
    constexpr std::uint32_t TileSide = TileQuads + 1;
    // Sommets d'une tuile : la grille, puis une jupe (copie de chaque sommet du bord, descendue sous le terrain) qui
    // cache les fentes avec une voisine d'un autre niveau.
    constexpr std::uint32_t TileVertexCount = TileSide * TileSide + 4 * TileSide;
    // Paquets d'une tuile pour les mesh shaders (shaders/PlanetMesh.slang) : 4 x 4 carrés de 8 x 8 mailles, chacun
    // avec ses bouts de jupe ; un quart de tuile (TileKey::Child) en couvre 2 x 2.
    constexpr std::uint32_t TileMeshletQuads = 8;
    constexpr std::uint32_t TileMeshletSide = TileQuads / TileMeshletQuads;
    constexpr std::uint32_t TileMeshletCount = TileMeshletSide * TileMeshletSide;
    // Niveau le plus fin possible (au-delà, les coordonnées de la grille ne tiennent plus sur 32 bits).
    constexpr std::uint32_t MaxLevel = 24;
    // Fraction de la distance de coupe de la parente où une tuile commence à glisser vers la forme de sa parente.
    constexpr double MorphStart = 0.7;

    // Une tuile : sa face (0 à 5 : +X, -X, +Y, -Y, +Z, -Z), son niveau, sa place dans la face (0 à 2^niveau - 1).
    struct TileKey
    {
        std::uint8_t face = 0;
        std::uint8_t level = 0;
        std::uint32_t x = 0;
        std::uint32_t y = 0;

        constexpr bool operator==(const TileKey&) const = default;
        // Clé unique (5 bits de niveau, 3 de face, 28 + 28 de position).
        constexpr std::uint64_t Pack() const {
            return (static_cast<std::uint64_t>(level) << 59) | (static_cast<std::uint64_t>(face) << 56)
                 | (static_cast<std::uint64_t>(x) << 28) | static_cast<std::uint64_t>(y);
        }
        static constexpr TileKey Unpack(std::uint64_t packed) {
            return {static_cast<std::uint8_t>((packed >> 56) & 7u), static_cast<std::uint8_t>(packed >> 59),
                    static_cast<std::uint32_t>((packed >> 28) & 0xFFFFFFFu), static_cast<std::uint32_t>(packed & 0xFFFFFFFu)};
        }
        // Enfant 0 à 3 : (x, y) puis (x + 1, y), (x, y + 1), (x + 1, y + 1) au niveau suivant.
        constexpr TileKey Child(std::uint32_t index) const {
            return {face, static_cast<std::uint8_t>(level + 1), 2 * x + (index & 1u), 2 * y + (index >> 1)};
        }
    };

    // Direction (unitaire) du point (s, t) de la face, s et t de -1 à 1. Projection « ajustement tangent » : le point
    // du cube est (tan(s.π/4), tan(t.π/4)), ce qui égalise les mailles (au plus 20 % d'écart d'aire, contre 70 % en
    // normalisant le cube tel quel) et garde un inverse exact (FaceFromDirection).
    FLUX_SIM_API Math::Vector3d DirectionFromFace(std::uint32_t face, double s, double t);
    // Axe s d'une face (le sens des colonnes de ses tuiles).
    FLUX_SIM_API Math::Vector3d GetFaceAxisS(std::uint32_t face);
    // Axe t et normale d'une face (DirectionFromFace = normale + s.tan(s.π/4) + t.tan(t.π/4), normalisé).
    FLUX_SIM_API Math::Vector3d GetFaceAxisT(std::uint32_t face);
    FLUX_SIM_API Math::Vector3d GetFaceNormal(std::uint32_t face);
    // Inverse : la face où tombe la direction et ses coordonnées (s, t) de -1 à 1.
    FLUX_SIM_API void FaceFromDirection(const Math::Vector3d& direction, std::uint32_t& face, double& s, double& t);

    // Repère de chaque face : sa normale et ses axes s et t, avec s x t = normale (sommets dans le sens
    // trigonométrique vu de dehors, comme le cube du moteur).
    struct CubeFace
    {
        Math::Vector3d normal;
        Math::Vector3d s;
        Math::Vector3d t;
    };
    inline constexpr std::array<CubeFace, 6> CubeFaces{{
        {{1, 0, 0}, {0, 0, -1}, {0, 1, 0}},
        {{-1, 0, 0}, {0, 0, 1}, {0, 1, 0}},
        {{0, 1, 0}, {1, 0, 0}, {0, 0, -1}},
        {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}},
        {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}},
        {{0, 0, -1}, {-1, 0, 0}, {0, 1, 0}},
    }};

    // Coordonnée de la grille de toute la face (de 0 à TileQuads x 2^niveau) en s ou t de -1 à 1 : calculée depuis
    // un entier, donc identique pour un sommet partagé par deux tuiles voisines.
    inline double GridToFace(std::int64_t index, std::uint32_t level) {
        const double cells = static_cast<double>(TileQuads) * static_cast<double>(std::uint64_t{1} << level);
        return -1.0 + 2.0 * static_cast<double>(index) / cells;
    }

    // Direction (unitaire) du point (u, v) de la grille d'une tuile (de 0 à TileQuads), les tangentes de la face
    // interpolées entre deux colonnes et deux lignes, comme TreeDelta (shaders/PlanetTrees.slang) : là où le GPU sème
    // les arbres.
    FLUX_SIM_API Math::Vector3d DirectionInTile(TileKey key, double u, double v);
    // Tuile de ce niveau où tombe une direction (unitaire).
    FLUX_SIM_API TileKey FindTile(const Math::Vector3d& direction, std::uint32_t level);
    // Indices communs à toutes les tuiles, dans le sens trigonométrique vu de dehors, rangés par quart de tuile : ceux de
    // l'enfant 0 (sa part de la grille, puis de ses jupes), puis de l'enfant 1, 2, 3 (TileKey::Child). Chaque quart en
    // compte TileQuarterIndices. Avec `step` (diviseur de TileQuads / 2), un sommet sur `step` dans chaque sens : la
    // même tuile en step² fois moins de triangles, pour les cartes d'ombre du relief où un texel couvre plusieurs
    // sommets.
    constexpr std::uint32_t TileQuarterIndexCount(std::uint32_t step) {
        return 6 * (TileQuads / 2 / step) * (TileQuads / 2 / step) + 2 * 6 * (TileQuads / 2 / step);
    }
    constexpr std::uint32_t TileQuarterIndices = TileQuarterIndexCount(1);
    FLUX_SIM_API std::vector<std::uint32_t> BuildTileIndices(std::uint32_t step = 1);
}
