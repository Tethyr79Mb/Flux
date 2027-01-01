// À-coups écrits dans le journal (Core/HitchLog) : rien à cadence stable sauf la ligne des 30 s, une ligne par à-coup avec la
// passe du GPU en cause même si ses heures arrivent deux images plus tard, et pas plus de deux lignes par seconde.
#include "Check.hpp"

#include "Core/HitchLog.hpp"

#include <array>
#include <string>

using namespace Flux;

bool RunHitchLogTests() {
    HitchLog log;
    std::array<RenderPassTiming, 3> passes{{{"ombres", 1.0, false}, {"G-buffer", 3.0, false}, {"scène", 2.0, false}}};
    // Les heures des passes n'arrivent que si le journal les a demandées, comme dans le moteur (-1 sinon).
    int asked = 0;
    GpuIdleTimes idle;
    const auto frame = [&](double total) {
        const std::array<RenderPassTiming, 3> known = passes;
        if (log.WantsPasses()) {
            ++asked;
        } else {
            for (RenderPassTiming& pass : passes) {
                pass.milliseconds = -1.0;
            }
        }
        const std::string line = log.Add({.total = total, .update = 1.0, .game = 0.5, .gpu = 6.0, .idle = idle, .passes = passes, .steps = 1, .computedTiles = 4});
        passes = known;
        return line;
    };

    // Au lancement, une image longue ne compte pas : la durée habituelle n'est pas encore connue.
    CHECK(frame(200.0).empty());
    log.Reset();
    for (int i = 0; i < 300; ++i) {
        CHECK(frame(16.7).empty());
    }
    CHECK(asked > 0 && asked < 30); // elles ralentissent le GPU : pas à chaque image

    // L'image longue, puis les heures du GPU deux images après.
    CHECK(frame(33.4).empty());
    CHECK(frame(16.7).empty());
    passes[0].milliseconds = 14.0;
    idle = {.total = 9.0, .causes = {7.0, 0.0, 0.2, 1.8, 0.0, 0.0, 0.0}};
    CHECK(frame(16.7).empty());
    passes[0].milliseconds = 1.0;
    idle = {};
    CHECK(frame(16.7).empty());
    CHECK(frame(16.7).empty());
    const std::string line = frame(16.7);
    CHECK(line.starts_with("À-coup : 33.4 ms"));
    CHECK(line.contains("ombres 14.0 au lieu de 1.0"));
    CHECK(line.contains("4 tuiles"));
    CHECK(line.contains("à l'arrêt 9.0 (CPU : mise à jour 7.0, Écran (V-Sync) 1.8)"));

    // Juste après : compté, mais pas écrit.
    for (int i = 0; i < 10; ++i) {
        CHECK(frame(i == 2 ? 33.4 : 16.7).empty());
    }

    // La cadence, une fois en 30 s, avec les deux à-coups.
    int summaries = 0;
    for (int i = 0; i < 1800; ++i) {
        const std::string text = frame(16.7);
        if (!text.empty()) {
            CHECK(text.starts_with("Cadence sur 30 s : 60 images/s"));
            CHECK(text.contains("2 à-coups"));
            CHECK(text.contains("GPU en moyenne : G-buffer 3.0"));
            ++summaries;
        }
    }
    CHECK(summaries == 1);
    return true;
}
