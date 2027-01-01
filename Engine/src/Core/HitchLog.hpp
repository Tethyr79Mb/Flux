#pragma once

// À-coups d'une partie, écrits dans le journal pendant qu'on joue : chaque image bien plus longue que les autres, avec ce
// qui a pris du temps (jeu, sol, GPU et ses passes, attente de l'écran), et toutes les 30 s la cadence. Le relevé des mesures
// (MeasureRecorder) demande un clic au bon moment et le panneau Moteur, que l'éditeur n'a pas ; ici, rien à faire.

#include "Flux/Export.hpp"
#include "Flux/Renderer/Renderer.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace Flux {
    class HitchLog {
        public:
        // Une image du jeu : temps en millisecondes, négatifs s'ils sont inconnus.
        struct Frame
        {
            double total = 0.0;
            double update = -1.0; // CPU : mise à jour, dont le jeu
            double game = -1.0;
            double prepare = 0.0; // CPU : préparation du rendu, dont le sol
            double ground = 0.0;
            double record = 0.0;
            double waitGpu = 0.0;
            double waitImage = 0.0;
            double gpu = -1.0; // image un peu plus ancienne (RenderTimings)
            GpuIdleTimes idle; // même image que gpu
            std::span<const RenderPassTiming> passes;
            int steps = 0;
            std::uint32_t computedTiles = 0;
        };

        // Compte l'image. Rend la ligne à écrire dans le journal, le plus souvent vide (valable jusqu'à l'appel suivant).
        FLUX_API const std::string& Add(const Frame& frame);
        // Faut-il les heures du GPU passe par passe pour l'image à venir ? Elles le ralentissent un peu : une image sur 16, et
        // celles qui suivent un à-coup. Un pic d'une seule image n'y est donc pas : reste la durée totale du GPU.
        FLUX_API bool WantsPasses() const;
        // Jeu arrêté ou en pause : la cadence repart de zéro.
        FLUX_API void Reset();

        private:
        struct Pass
        {
            const char* name = nullptr;
            double average = 0.0;
            double worst = 0.0; // depuis l'à-coup en attente
        };
        static constexpr std::size_t MaxPasses = 96;

        void AddPasses(const Frame& frame);
        void DescribeAverages();
        void DescribeHitch();

        std::string m_line;
        std::array<Pass, MaxPasses> m_passes{};
        std::size_t m_passCount = 0;
        double m_average = 0.0; // durée habituelle d'une image
        int m_frames = 0;       // depuis Reset
        Frame m_hitch;          // en attente des heures du GPU
        double m_hitchGpu = -1.0;
        GpuIdleTimes m_hitchIdle;
        int m_delay = 0;        // images avant d'écrire m_hitch, 0 : aucun à-coup en attente
        double m_quiet = 0.0;   // ms avant de pouvoir écrire un autre à-coup
        // Depuis la dernière ligne de cadence.
        double m_elapsed = 0.0;
        double m_worst = 0.0;
        int m_count = 0;
        int m_hitches = 0;
    };
}
