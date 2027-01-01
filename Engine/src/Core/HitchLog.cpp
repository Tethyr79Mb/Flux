#include "Core/HitchLog.hpp"

#include <algorithm>
#include <format>
#include <iterator>

namespace Flux {
    namespace {
        // À-coup : la moitié en plus d'une image habituelle. En V-Sync, une seule image d'écran manquée compte.
        constexpr double HitchRatio = 1.5;
        constexpr int WarmUpFrames = 60;       // le temps de connaître la durée habituelle, après le lancement
        constexpr int GpuDelay = 6;            // images après un à-coup dont les heures du GPU sont demandées et relues
        constexpr int PassSampling = 16;       // une image sur 16 donne la durée habituelle des passes
        constexpr double QuietTime = 500.0;    // ms : au plus deux lignes par seconde, une série d'à-coups ne noie pas le journal
        constexpr double SummaryTime = 30000.0; // ms
        constexpr double Smoothing = 0.02;
        constexpr double PassSmoothing = 0.1; // peu d'images les donnent
        constexpr std::size_t ShownPasses = 3;
        constexpr double MinIdle = 0.5; // ms : un arrêt du GPU plus court ne fait pas un à-coup
    }

    void HitchLog::Reset() {
        m_line.clear();
        m_passCount = 0;
        m_average = 0.0;
        m_frames = 0;
        m_delay = 0;
        m_quiet = 0.0;
        m_elapsed = 0.0;
        m_worst = 0.0;
        m_count = 0;
        m_hitches = 0;
    }

    void HitchLog::AddPasses(const Frame& frame) {
        const std::size_t count = std::min(frame.passes.size(), MaxPasses);
        for (std::size_t i = 0; i < count; ++i) {
            Pass& pass = m_passes[i];
            const double value = frame.passes[i].milliseconds;
            if (i >= m_passCount || pass.name != frame.passes[i].name) {
                pass = {frame.passes[i].name, std::max(value, 0.0), 0.0};
            }
            if (value < 0.0) {
                continue; // heures pas demandées pour cette image
            }
            if (m_delay > 0) {
                pass.worst = std::max(pass.worst, value);
            } else {
                pass.average += (value - pass.average) * PassSmoothing;
            }
        }
        if (count > 0) {
            m_passCount = count;
        }
    }

    bool HitchLog::WantsPasses() const {
        return m_delay > 0 || m_frames % PassSampling == 0;
    }

    const std::string& HitchLog::Add(const Frame& frame) {
        m_line.clear();
        ++m_frames;
        if (m_frames <= WarmUpFrames) {
            m_average += (frame.total - m_average) / m_frames;
            AddPasses(frame);
            return m_line;
        }
        m_elapsed += frame.total;
        m_worst = std::max(m_worst, frame.total);
        ++m_count;
        m_quiet = std::max(m_quiet - frame.total, 0.0);

        const bool hitch = frame.total > HitchRatio * m_average;
        m_hitches += hitch ? 1 : 0;
        if (hitch && m_delay == 0 && m_quiet <= 0.0) {
            m_hitch = frame;
            m_hitch.passes = {}; // ne vit que jusqu'à l'image suivante
            m_hitchGpu = frame.gpu;
            m_hitchIdle = {}; // celui de l'à-coup arrive deux images plus tard
            m_delay = GpuDelay;
            for (Pass& pass : m_passes) {
                pass.worst = 0.0;
            }
        }
        // Borné : un à-coup ne fausse pas la durée habituelle, mais une vraie baisse de cadence finit par la changer.
        m_average += (std::min(frame.total, 2.0 * m_average) - m_average) * Smoothing;
        AddPasses(frame);
        if (m_delay > 0) {
            m_hitchGpu = std::max(m_hitchGpu, frame.gpu);
            if (m_delay < GpuDelay && frame.idle.total > m_hitchIdle.total) {
                m_hitchIdle = frame.idle;
            }
            if (--m_delay == 0) {
                DescribeHitch();
                m_quiet = QuietTime;
                return m_line;
            }
        }
        if (m_elapsed >= SummaryTime && m_delay == 0) {
            m_line = std::format("Cadence sur {:.0f} s : {:.0f} images/s, pire image {:.1f} ms, {} à-coup{}", m_elapsed * 0.001,
                                 1000.0 * m_count / m_elapsed, m_worst, m_hitches, m_hitches > 1 ? "s" : "");
            DescribeAverages();
            m_elapsed = 0.0;
            m_worst = 0.0;
            m_count = 0;
            m_hitches = 0;
        }
        return m_line;
    }

    // Les passes du GPU les plus longues en moyenne : une image toujours lente ne fait pas d'à-coup.
    void HitchLog::DescribeAverages() {
        std::array<std::size_t, MaxPasses> order{};
        for (std::size_t i = 0; i < m_passCount; ++i) {
            order[i] = i;
        }
        const std::size_t shown = std::min(ShownPasses, m_passCount);
        std::partial_sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(shown), order.begin() + static_cast<std::ptrdiff_t>(m_passCount),
                          [&](std::size_t a, std::size_t b) { return m_passes[a].average > m_passes[b].average; });
        for (std::size_t i = 0; i < shown; ++i) {
            const Pass& pass = m_passes[order[i]];
            std::format_to(std::back_inserter(m_line), "{}{} {:.1f}", i == 0 ? " | GPU en moyenne : " : ", ", pass.name, pass.average);
        }
    }

    void HitchLog::DescribeHitch() {
        auto out = std::back_inserter(m_line);
        std::format_to(out, "À-coup : {:.1f} ms au lieu de {:.1f} | mise à jour {:.1f} (jeu {:.1f}, {} pas) | rendu {:.1f} (sol {:.1f}, {} tuiles) "
                            "+ commandes {:.1f} | attente GPU {:.1f}, écran {:.1f} | GPU {:.1f}",
                       m_hitch.total, m_average, m_hitch.update, m_hitch.game, m_hitch.steps, m_hitch.prepare, m_hitch.ground,
                       m_hitch.computedTiles, m_hitch.record, m_hitch.waitGpu, m_hitch.waitImage, m_hitchGpu);
        // Ses deux plus longs arrêts : « GPU 6 ms » seul ne dit pas ce qu'il attendait le reste du temps.
        if (m_hitchIdle.total >= MinIdle) {
            std::format_to(out, ", à l'arrêt {:.1f}", m_hitchIdle.total);
            GpuIdleTimes rest = m_hitchIdle;
            for (int i = 0; i < 2; ++i) {
                const std::size_t cause = rest.GetMainCause();
                if (rest.causes[cause] < MinIdle) {
                    break;
                }
                std::format_to(out, "{}{} {:.1f}", i == 0 ? " (" : ", ", GpuIdleCauseLabels[cause], rest.causes[cause]);
                rest.causes[cause] = 0.0;
            }
            m_line += ')';
        }
        // Les passes du GPU qui ont le plus dépassé leur durée habituelle.
        std::array<std::size_t, MaxPasses> order{};
        for (std::size_t i = 0; i < m_passCount; ++i) {
            order[i] = i;
        }
        const auto excess = [this](std::size_t i) { return m_passes[i].worst - m_passes[i].average; };
        const std::size_t shown = std::min(ShownPasses, m_passCount);
        std::partial_sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(shown), order.begin() + static_cast<std::ptrdiff_t>(m_passCount),
                          [&](std::size_t a, std::size_t b) { return excess(a) > excess(b); });
        for (std::size_t i = 0; i < shown; ++i) {
            const Pass& pass = m_passes[order[i]];
            std::format_to(out, "{}{} {:.1f} au lieu de {:.1f}", i == 0 ? " : " : ", ", pass.name, pass.worst, pass.average);
        }
    }
}
