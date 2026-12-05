// Érosion à la demande par tuile (TileErosion) : même relief avec 1 fil ou 4, une tuile calculée seule égale au bit
// près la même zone de la surface entière, l'érosion ne s'efface pas aux raccords (fenêtres qui se recouvrent), alors
// qu'elle s'y efface avec les bords ramenés au relief grossier, et elle creuse bien les flancs ; les motifs calculés
// une fois se raccordent sur eux-mêmes et creusent les flancs.
#include "Check.hpp"

#include "Flux/Planetology/TileErosion.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace Flux::Planetology;

namespace {
    // Érosion moyenne (|fine - grossier|) près des bords des tuiles (4 mailles au plus) / loin d'eux (16 et plus) :
    // proche de 1 si les raccords ne se voient pas.
    double BorderErosionRatio(const TileErosion& erosion, const std::vector<float>& fine,
                              const std::vector<float>& coarse) {
        const std::uint32_t size = erosion.GetSize(), cells = erosion.GetSettings().tileCells;
        double border = 0.0, inside = 0.0;
        std::size_t borderCount = 0, insideCount = 0;
        for (std::uint32_t j = 0; j < size; ++j) {
            for (std::uint32_t i = 0; i < size; ++i) {
                const std::uint32_t di = std::min(i % cells, cells - i % cells);
                const std::uint32_t dj = std::min(j % cells, cells - j % cells);
                const double change = std::abs(fine[j * size + i] - coarse[j * size + i]);
                if (std::min(di, dj) <= 4) {
                    border += change;
                    ++borderCount;
                } else if (std::min(di, dj) >= 16) {
                    inside += change;
                    ++insideCount;
                }
            }
        }
        return (border / borderCount) / (inside / insideCount);
    }
}

bool RunTileErosionTests() {
    TileErosionSettings settings;
    settings.tiles = 4;
    settings.tileCells = 64;
    const TileErosion erosion(settings);
    const std::uint32_t size = erosion.GetSize();
    CHECK(size == 257);

    const std::vector<float> one = erosion.Build(TileErosionView::Tiles, 1);
    const std::vector<float> four = erosion.Build(TileErosionView::Tiles, 4);
    CHECK(one.size() == std::size_t{size} * size);
    CHECK(std::memcmp(one.data(), four.data(), one.size() * sizeof(float)) == 0);

    // Une tuile seule, au bord et au milieu : ce que ferait une tuile de planète chargée sans ses voisines.
    for (const auto& [tileX, tileY] : {std::pair{0u, 0u}, std::pair{2u, 1u}, std::pair{3u, 3u}}) {
        const std::vector<float> tile = erosion.BuildTile(tileX, tileY);
        const std::uint32_t side = settings.tileCells + 1;
        CHECK(tile.size() == std::size_t{side} * side);
        bool same = true;
        for (std::uint32_t j = 0; j < side; ++j) {
            const std::size_t row = std::size_t{tileY * settings.tileCells + j} * size + tileX * settings.tileCells;
            same = same && std::memcmp(&tile[std::size_t{j} * side], &one[row], side * sizeof(float)) == 0;
        }
        CHECK(same);
    }

    // L'érosion creuse : écart moyen de quelques mètres, aucun creux sans fin (borne de creusement des gouttes).
    const std::vector<float> coarse = erosion.Build(TileErosionView::Coarse, 4);
    double change = 0.0, deepest = 0.0;
    for (std::size_t k = 0; k < one.size(); ++k) {
        change += std::abs(one[k] - coarse[k]);
        deepest = std::max(deepest, static_cast<double>(coarse[k] - one[k]));
    }
    change /= static_cast<double>(one.size());
    std::printf("  érosion fine : %.2f m en moyenne, %.1f m au plus profond\n", change, deepest);
    CHECK(change > 0.5);
    CHECK(deepest < settings.height);

    // Raccords : avec les fenêtres qui se recouvrent, l'érosion reste la même près des bords ; ramenée au relief
    // grossier, elle s'y efface (le défaut que la scène montre).
    const double overlap = BorderErosionRatio(erosion, one, coarse);
    TileErosionSettings fading = settings;
    fading.seam = TileSeam::Coarse;
    const TileErosion faded(fading);
    const double coarseSeam = BorderErosionRatio(faded, faded.Build(TileErosionView::Tiles, 4), coarse);
    std::printf("  érosion près des raccords / loin : %.2f (fenêtres), %.2f (bords ramenés)\n", overlap, coarseSeam);
    CHECK(overlap > 0.8 && overlap < 1.25);
    CHECK(coarseSeam < 0.3);

    // Raccords ramenés au grossier : les bords des tuiles sont exactement le relief grossier.
    const std::vector<float> fadedHeights = faded.Build(TileErosionView::Tiles, 4);
    for (std::uint32_t i = 0; i < size; ++i) {
        const std::size_t k = std::size_t{settings.tileCells} * size + i; // une ligne de bords
        CHECK(std::abs(fadedHeights[k] - coarse[k]) < 1.0e-3f);
    }

    // Motifs : raccordés sur eux-mêmes (pas d'écart plus grand entre la dernière colonne et la première qu'ailleurs),
    // et posés sur les flancs.
    CHECK(erosion.GetMotifCount() == settings.motifs);
    const std::uint32_t n = settings.motifCells;
    for (std::uint32_t index = 0; index < erosion.GetMotifCount(); ++index) {
        const std::vector<float>& motif = erosion.GetMotif(index);
        CHECK(motif.size() == std::size_t{n} * n);
        double inside = 0.0, wrap = 0.0;
        for (std::uint32_t j = 0; j < n; ++j) {
            const float* row = &motif[std::size_t{j} * n];
            for (std::uint32_t i = 1; i < n; ++i) {
                inside += std::abs(row[i] - row[i - 1]);
            }
            wrap += std::abs(row[0] - row[n - 1]);
        }
        const double ratio = (wrap / n) / (inside / (static_cast<double>(n) * (n - 1)));
        std::printf("  motif %u : écart au raccord / ailleurs : %.2f\n", index, ratio);
        CHECK(ratio > 0.5 && ratio < 1.6);
    }
    const std::vector<float> motifs = erosion.Build(TileErosionView::Motifs, 4);
    double motifChange = 0.0;
    for (std::size_t k = 0; k < motifs.size(); ++k) {
        motifChange += std::abs(motifs[k] - coarse[k]);
    }
    motifChange /= static_cast<double>(motifs.size());
    std::printf("  motifs posés : %.2f m en moyenne\n", motifChange);
    CHECK(motifChange > 0.3);
    return true;
}
