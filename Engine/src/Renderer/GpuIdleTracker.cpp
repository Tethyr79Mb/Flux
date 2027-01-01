#include "Renderer/GpuIdleTracker.hpp"

#include <algorithm>
#include <array>
#include <span>

namespace Flux {
    namespace {
        double Overlap(double startA, double endA, double startB, double endB) {
            return std::max(std::min(endA, endB) - std::max(startA, startB), 0.0);
        }
    }

    GpuIdleTimes GpuIdleTracker::Add(const RHI::FrameTimeline& frame, double recordStart, bool vsync) {
        GpuIdleTimes result;
        if (frame.count == 0) {
            m_serial = 0;
            return result;
        }
        const auto spans = std::span(frame.spans).first(frame.count);
        const double start = spans.front().start; // le premier morceau précède tous les autres
        double end = start;
        double graphicsEnd = start;
        double inside = 0.0;       // aucune file ne travaille, au milieu de l'image
        double graphicsGaps = 0.0; // la file graphique seule
        for (const RHI::FrameTimeline::Span& span : spans) {
            // Les morceaux commencent dans l'ordre de leur envoi, à peu de chose près : un seul passage suffit.
            inside += std::max(span.start - end, 0.0);
            end = std::max(end, span.end);
            if (!span.compute) {
                graphicsGaps += std::max(span.start - graphicsEnd, 0.0);
                graphicsEnd = std::max(graphicsEnd, span.end);
            }
        }

        if (m_serial != 0 && frame.serial == m_serial + 1) {
            result.causes.fill(0.0);
            const auto add = [&result](GpuIdleCause cause, double milliseconds) {
                result.causes[static_cast<std::size_t>(cause)] += milliseconds;
            };
            const double from = m_gpuEnd;
            const double to = std::max(start, from);
            if (frame.otherWork) {
                add(GpuIdleCause::Unknown, to - from); // le GPU faisait peut-être cet autre travail
            } else {
                // Le CPU depuis l'envoi de l'image d'avant : ces tranches se suivent sans trou jusqu'à l'envoi de celle-ci.
                struct Slice
                {
                    GpuIdleCause cause;
                    double end;
                };
                const std::array<Slice, 7> slices{{{GpuIdleCause::Screen, m_presentEnd},
                                                   {GpuIdleCause::Update, frame.begin},
                                                   {GpuIdleCause::Unknown, frame.waitEnd}, // le CPU n'a pas encore vu que le GPU a fini
                                                   {GpuIdleCause::Prepare, frame.acquireBegin},
                                                   {GpuIdleCause::Screen, frame.acquireEnd},
                                                   {GpuIdleCause::Prepare, recordStart},
                                                   {GpuIdleCause::Record, frame.submitted}}};
                double previous = m_submitted;
                for (const Slice& slice : slices) {
                    add(slice.cause, Overlap(from, to, previous, slice.end));
                    previous = slice.end;
                }
                // Image envoyée, GPU toujours arrêté : il attend les copies, puis l'image de la fenêtre.
                double waiting = std::max(from, frame.submitted);
                if (frame.copies) {
                    const double copied = frame.copiesEnd >= 0.0 ? std::clamp(frame.copiesEnd, waiting, std::max(to, waiting)) : to;
                    add(GpuIdleCause::Copies, std::max(copied - waiting, 0.0));
                    waiting = std::max(copied, waiting);
                }
                // Avec des textures à préparer, ce reste est du travail du GPU que rien ne borne : compté avec les copies.
                const GpuIdleCause rest = frame.preparesImages ? GpuIdleCause::Copies
                                          : vsync              ? GpuIdleCause::Screen
                                                               : GpuIdleCause::Unknown;
                add(rest, std::max(to - waiting, 0.0));
            }
            add(GpuIdleCause::Queues, inside);
            result.total = to - from + inside;
            result.graphicsWait = std::max(graphicsGaps - inside, 0.0);
            result.period = std::max(end - from, 0.0);
            result.clockError = frame.clockError;
        }
        m_serial = frame.serial;
        m_gpuEnd = end;
        m_submitted = frame.submitted;
        m_presentEnd = frame.presentEnd;
        return result;
    }
}
