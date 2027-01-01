#pragma once

#include <cstdint>

namespace Flux::Vk {
    // Une heure du GPU (tics) ramenée à l'horloge du CPU, d'après un instant lu sur les deux.
    struct TimestampClock
    {
        std::uint64_t ticks = 0;    // instant commun, horloge du GPU
        double milliseconds = 0.0;  // le même, horloge du CPU
        double period = 0.0;        // nanosecondes par tic
        std::uint32_t validBits = 64; // au-delà, les heures des files repartent de zéro

        double ToMilliseconds(std::uint64_t stamp) const {
            // Écart signé sur les bits utiles : juste avant comme après l'instant commun, même si le compteur a fait le tour.
            const std::uint32_t unused = 64 - validBits;
            const auto delta = static_cast<std::int64_t>((stamp - ticks) << unused) >> unused;
            return milliseconds + static_cast<double>(delta) * period * 1.0e-6;
        }
    };
}
