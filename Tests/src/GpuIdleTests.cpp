// Arrêts du GPU (Renderer/GpuIdleTracker) : chaque trou reçoit la cause qui l'explique, et leur somme fait le total. Heures du
// GPU ramenées à l'horloge du CPU (TimestampClock), même quand le compteur fait le tour.
#include "Check.hpp"

#include "Renderer/GpuIdleTracker.hpp"
#include "Renderer/RHI/Vulkan/TimestampClock.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>

using namespace Flux;

namespace {
    bool Near(double a, double b) { return std::abs(a - b) < 1.0e-6; }
    double Get(const GpuIdleTimes& idle, GpuIdleCause cause) { return idle.causes[static_cast<std::size_t>(cause)]; }

    bool SumsUp(const GpuIdleTimes& idle) {
        double sum = 0.0;
        for (const double cause : idle.causes) {
            sum += cause;
        }
        return Near(sum, idle.total);
    }

    // Image d'avant : envoyée à 10, présentée jusqu'à 11, finie par le GPU à 20.
    GpuIdleTracker AfterFrame() {
        GpuIdleTracker tracker;
        RHI::FrameTimeline frame;
        frame.count = 1;
        frame.serial = 1;
        frame.spans[0] = {false, 10.0, 20.0};
        frame.submitted = 10.0;
        frame.presentEnd = 11.0;
        tracker.Add(frame, 9.0, false);
        return tracker;
    }

    // La suivante : mise à jour jusqu'à 23, préparation 24 à 27, commandes jusqu'à 30.
    RHI::FrameTimeline NextFrame(double start) {
        RHI::FrameTimeline frame;
        frame.count = 1;
        frame.serial = 2;
        frame.spans[0] = {false, start, start + 5.0};
        frame.begin = 23.0;
        frame.waitEnd = 23.0;
        frame.acquireBegin = 23.5;
        frame.acquireEnd = 24.0;
        frame.submitted = 30.0;
        frame.presentEnd = 31.0;
        return frame;
    }
    constexpr double RecordStart = 27.0;

    bool RunTrackerTests() {
        // Première image, ou heures absentes : inconnu, pas zéro.
        CHECK(!GpuIdleTracker().Add(NextFrame(30.0), RecordStart, false).IsKnown());
        {
            GpuIdleTracker tracker = AfterFrame();
            CHECK(!tracker.Add({}, 0.0, false).IsKnown());
            CHECK(!tracker.Add(NextFrame(30.0), RecordStart, false).IsKnown());
        }
        {
            RHI::FrameTimeline later = NextFrame(30.0);
            later.serial = 3; // une image manque entre les deux
            CHECK(!AfterFrame().Add(later, RecordStart, false).IsKnown());
        }

        // Le CPU en retard : chaque tranche à sa place.
        const GpuIdleTimes late = AfterFrame().Add(NextFrame(30.0), RecordStart, false);
        CHECK(Near(late.total, 10.0) && SumsUp(late) && Near(late.period, 15.0));
        CHECK(Near(Get(late, GpuIdleCause::Update), 3.0) && Near(Get(late, GpuIdleCause::Prepare), 3.5));
        CHECK(Near(Get(late, GpuIdleCause::Screen), 0.5) && Near(Get(late, GpuIdleCause::Record), 3.0));
        CHECK(late.GetMainCause() == static_cast<std::size_t>(GpuIdleCause::Prepare));

        // Le GPU qui limite enchaîne sans s'arrêter, même avec un léger écart entre les horloges.
        const GpuIdleTimes busy = AfterFrame().Add(NextFrame(19.99), RecordStart, false);
        CHECK(Near(busy.total, 0.0) && SumsUp(busy));

        // Envoyée à 30, commencée à 36 : l'écran avec la V-Sync, sinon rien ne le dit.
        const GpuIdleTimes screen = AfterFrame().Add(NextFrame(36.0), RecordStart, true);
        CHECK(Near(Get(screen, GpuIdleCause::Screen), 6.5) && SumsUp(screen));
        const GpuIdleTimes unknown = AfterFrame().Add(NextFrame(36.0), RecordStart, false);
        CHECK(Near(Get(unknown, GpuIdleCause::Unknown), 6.0) && SumsUp(unknown));

        // Copies finies à 34, puis l'écran ; fin inconnue, ou textures à préparer : tout aux copies.
        RHI::FrameTimeline copies = NextFrame(36.0);
        copies.copies = true;
        copies.copiesEnd = 34.0;
        const GpuIdleTimes copied = AfterFrame().Add(copies, RecordStart, true);
        CHECK(Near(Get(copied, GpuIdleCause::Copies), 4.0) && Near(Get(copied, GpuIdleCause::Screen), 2.5) && SumsUp(copied));
        copies.copiesEnd = 25.0; // déjà finies à l'envoi
        CHECK(Near(Get(AfterFrame().Add(copies, RecordStart, true), GpuIdleCause::Copies), 0.0));
        copies.copiesEnd = -1.0;
        CHECK(Near(Get(AfterFrame().Add(copies, RecordStart, true), GpuIdleCause::Copies), 6.0));
        copies.copiesEnd = 34.0;
        copies.preparesImages = true;
        CHECK(Near(Get(AfterFrame().Add(copies, RecordStart, true), GpuIdleCause::Copies), 6.0));

        // Un autre envoi entre les deux images : le GPU travaillait peut-être.
        RHI::FrameTimeline other = NextFrame(30.0);
        other.otherWork = true;
        const GpuIdleTimes hidden = AfterFrame().Add(other, RecordStart, false);
        CHECK(Near(Get(hidden, GpuIdleCause::Unknown), 10.0) && SumsUp(hidden));

        // Deux files : calcul 23-29 pendant le dessin 23-26, qui attend le calcul puis reprend à 30 (1 ms sans rien).
        RHI::FrameTimeline queues = NextFrame(20.0);
        queues.count = 4;
        queues.spans[0] = {false, 20.0, 23.0};
        queues.spans[1] = {true, 23.0, 29.0};
        queues.spans[2] = {false, 23.0, 26.0};
        queues.spans[3] = {false, 30.0, 33.0};
        const GpuIdleTimes waits = AfterFrame().Add(queues, RecordStart, false);
        CHECK(Near(waits.total, 1.0) && Near(Get(waits, GpuIdleCause::Queues), 1.0) && Near(waits.graphicsWait, 3.0));
        CHECK(SumsUp(waits) && Near(waits.period, 13.0));
        return true;
    }

    bool RunClockTests() {
        // 10 ns par tic, comme les Radeon.
        const Vk::TimestampClock clock{.ticks = 1'000'000, .milliseconds = 500.0, .period = 10.0, .validBits = 64};
        CHECK(Near(clock.ToMilliseconds(1'100'000), 501.0) && Near(clock.ToMilliseconds(900'000), 499.0));
        // 36 bits : le compteur a fait le tour entre les deux.
        constexpr std::uint64_t Turn = std::uint64_t{1} << 36;
        const Vk::TimestampClock before{.ticks = Turn - 50'000, .milliseconds = 500.0, .period = 10.0, .validBits = 36};
        CHECK(Near(before.ToMilliseconds(50'000), 501.0));
        const Vk::TimestampClock after{.ticks = 50'000, .milliseconds = 500.0, .period = 10.0, .validBits = 36};
        CHECK(Near(after.ToMilliseconds(Turn - 50'000), 499.0));
        return true;
    }
}

bool RunGpuIdleTests() {
    return RunTrackerTests() && RunClockTests();
}
