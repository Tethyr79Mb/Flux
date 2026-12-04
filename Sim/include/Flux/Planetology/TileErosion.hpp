#pragma once

#include "Flux/SimExport.hpp"

#include <cstdint>
#include <vector>

// Érosion à la demande, tuile par tuile (expérience, scène Rendu/Erosion) : sur une surface plate, une carte grossière
// érodée en entier fixe les grandes vallées, puis chaque tuile fine fait sa propre érosion par gouttes, sans rien
// stocker ni attendre ses voisines : la même tuile se recalcule seule, à l'identique, depuis la graine (le serveur aurait
// le même relief). Le calcul des gouttes n'utilise que + - * / et des racines, dans un ordre fixe : même résultat
// quel que soit le nombre de fils.
// Raccords : chaque tuile érode une fenêtre un peu plus grande qu'elle (overlap), et chaque point mélange les fenêtres
// qui le couvrent (poids qui font 1 au total) ; ou bien (TileSeam::Coarse) chaque tuile ramène son érosion à zéro sur
// ses bords, qui restent le relief grossier, identique des deux côtés.
// À comparer avec un filtre qui imite les ravines point par point, sans simulation (TileErosionView::Filter), calculable
// à toute distance.
namespace Flux::Planetology {
    enum class TileSeam : std::uint8_t {
        Overlap, // fenêtres qui se recouvrent, mélangées
        Coarse,  // érosion ramenée à zéro sur les bords de chaque tuile
    };

    enum class TileErosionView : std::uint8_t {
        Raw,       // relief de départ (bruit), sans érosion
        Coarse,    // plus la carte grossière érodée (les grandes vallées)
        Tiles,     // plus l'érosion fine, tuile par tuile
        Reference, // plus l'érosion fine calculée d'un bloc sur toute la surface (ce que les tuiles devraient approcher)
        Filter,    // plus le filtre de ravines, sans simulation
    };

    struct TileErosionSettings
    {
        std::uint32_t seed = 1;
        std::uint32_t tiles = 8;       // tuiles par côté
        std::uint32_t tileCells = 128; // mailles par côté d'une tuile
        double cellSize = 2.0;         // m

        // Relief de départ : bruit en octaves, de bosses arrondies (ridges 0) à des crêtes vives (1).
        double height = 800.0; // m, amplitude
        double scale = 1500.0; // m, longueur d'onde de la plus grande octave
        double ridges = 0.7;
        std::uint32_t octaves = 6; // la plus fine vers 50 m : le détail plus fin vient de l'érosion

        // Carte grossière : érodée d'un bloc (comme ErosionMap sur une planète).
        double coarseCell = 32.0;  // m
        double coarseDrops = 3.0;  // gouttes par maille grossière

        // Gouttes (érosion fine et grossière, en mailles : les mêmes réglages à toute finesse).
        double drops = 0.5;        // gouttes par maille
        std::uint32_t life = 64;   // pas d'une goutte au plus
        double inertia = 0.1;      // 0 : suit la pente ; 1 : garde sa direction
        double capacity = 4.0;     // sédiments emportés par unité de pente, de vitesse et d'eau
        double erosion = 0.3;      // part du manque arrachée à chaque pas
        double deposition = 0.1;   // part du surplus déposée à chaque pas
        double evaporation = 0.02; // eau perdue à chaque pas
        double radius = 2.0;       // mailles, rayon du creusement

        TileSeam seam = TileSeam::Overlap;
        double overlap = 0.5; // largeur ajoutée aux fenêtres (part d'une tuile), aussi la bande de fondu des raccords

        // Filtre de ravines : bandes orientées dans la pente, de plus en plus fines (octaves).
        double filterDepth = 6.0;    // m, profondeur des plus grandes ravines
        double filterSpacing = 48.0; // m, écart des plus grandes ravines
        std::uint32_t filterOctaves = 4;

        bool operator==(const TileErosionSettings&) const = default;
    };

    class FLUX_SIM_API TileErosion {
        public:
        // Calcule la carte grossière (quelques millisecondes).
        explicit TileErosion(const TileErosionSettings& settings);

        const TileErosionSettings& GetSettings() const { return m_settings; }
        // Points par côté de la surface : tiles x tileCells + 1 (le point (i, j) est à (i, j) x cellSize mètres).
        std::uint32_t GetSize() const { return m_size; }

        // Hauteurs (m) de toute la surface, ligne par ligne (j puis i), GetSize()² points. threads : 0 = un par cœur.
        std::vector<float> Build(TileErosionView view, unsigned threads = 0) const;
        // Une tuile seule ((tileCells + 1)² points), calculée seulement depuis les fenêtres qui la couvrent : égale, au
        // bit près, à la même zone de Build(Tiles). C'est ce que ferait une tuile de planète à son chargement.
        std::vector<float> BuildTile(std::uint32_t tileX, std::uint32_t tileY) const;

        // Relief de départ (bruit) et relief grossier (plus l'érosion de la carte grossière), en un point (m).
        double GetRaw(double x, double y) const;
        double GetCoarse(double x, double y) const;

        private:
        struct Window
        {
            std::int32_t originX = 0; // premier point de la fenêtre, en points de la surface (peut être négatif)
            std::int32_t originY = 0;
            std::uint32_t size = 0;   // points par côté
            std::vector<double> heights; // m, érodées
            std::vector<double> base;    // m, avant érosion (TileSeam::Coarse)
        };

        TileErosionSettings m_settings;
        std::uint32_t m_size = 0;
        std::uint32_t m_margin = 0; // points ajoutés autour de chaque tuile (overlap / 2)
        // Carte grossière : écart érodé - départ, sur une grille qui déborde d'une tuile autour de la surface.
        std::uint32_t m_coarseSize = 0;
        double m_coarseOrigin = 0.0; // m, position de son premier point (négative)
        double m_coarseStep = 0.0;   // m
        std::vector<double> m_coarseDelta;

        Window ErodeWindow(std::uint32_t tileX, std::uint32_t tileY) const;
        Window ErodeWhole() const;
        double Weight(std::int32_t point, std::uint32_t tile) const;
        double Fade(std::int32_t point, std::uint32_t tile) const;
        float Blend(std::int32_t i, std::int32_t j, const Window* const* windows, std::uint32_t firstX,
                    std::uint32_t firstY, std::uint32_t stride) const;
        double Filter(double x, double y) const;
    };
}
