#pragma once

#include "Flux/Export.hpp"
#include "Flux/Renderer/GpuIdle.hpp"
#include "Flux/Renderer/RHI/Device.hpp"

namespace Flux {
    // Cherche les arrêts du GPU dans les chronologies des images et leur donne une cause, en comparant chaque image à la
    // précédente. Voit les trous entre les morceaux soumis, pas un GPU mal rempli pendant une passe.
    class GpuIdleTracker {
        public:
        // frame : image finie ; recordStart : début de l'enregistrement de ses commandes (même horloge) ; vsync : la fenêtre
        // attend l'écran. Inconnu s'il manque des heures ou l'image d'avant.
        FLUX_API GpuIdleTimes Add(const RHI::FrameTimeline& frame, double recordStart, bool vsync);

        private:
        std::uint64_t m_serial = 0; // 0 : pas d'image d'avant
        double m_gpuEnd = 0.0;
        double m_submitted = 0.0;
        double m_presentEnd = 0.0;
    };
}
