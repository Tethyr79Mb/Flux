#pragma once

// Graphiques du panneau « Moteur » : la durée des images des 10 dernières secondes, et des barres pour comparer les passes.

#include "Flux/Export.hpp"

#include <array>
#include <cstddef>
#include <string_view>

namespace Flux {
    namespace UI {
        class Context;
    }

    // Durées d'une image, ou les pires d'un instant de l'historique ; négatives si inconnues.
    struct FrameSample
    {
        double total = -1.0;
        double cpu = -1.0; // travail du CPU, sans ses attentes
        double gpu = -1.0;
    };

    // Les 10 dernières secondes par instants de 50 ms, chacun gardant ses images les plus longues : un à-coup d'une seule
    // image reste visible, et la courbe coûte pareil à 30 et à 500 images par seconde.
    class FLUX_API FrameHistory {
        public:
        static constexpr std::size_t SlotCount = 200;
        static constexpr double SlotMilliseconds = 50.0;

        void Add(const FrameSample& frame);

        std::size_t GetCount() const { return m_count; }
        // age 0 : le dernier instant fini ; au plus GetCount() - 1.
        const FrameSample& Get(std::size_t age) const;
        // Haut du graphique, en millisecondes. Un à-coup isolé de plus de 40 ms en sort, au lieu d'écraser le reste.
        double GetScale() const;

        private:
        std::array<FrameSample, SlotCount> m_slots{};
        std::size_t m_next = 0;
        std::size_t m_count = 0;
        FrameSample m_current;
        double m_elapsed = 0.0;
    };

    enum class CostKind { Cpu, Gpu };

    // averages : valeurs de la légende, remplacées par celles de l'instant survolé.
    FLUX_API void DrawFrameChart(UI::Context& ui, const FrameHistory& history, const FrameSample& averages);
    // Une ligne : nom, barre (pleine à longest), durée.
    FLUX_API void DrawCostBar(UI::Context& ui, std::string_view label, double milliseconds, double longest, CostKind kind,
                              int decimals = 2);
}
