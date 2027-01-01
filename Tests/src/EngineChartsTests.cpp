// Graphiques du panneau Moteur (Core/EngineCharts) : l'historique garde les à-coups sans qu'ils écrasent l'échelle, et rien ne
// se dessine hors du panneau.
#include "Check.hpp"

#include "Core/EngineCharts.hpp"

#include "Flux/Graphics/Font.hpp"
#include "Flux/Platform/Filesystem.hpp"
#include "Flux/Platform/Input.hpp"
#include "Flux/UI/Context.hpp"
#include "Flux/UI/DrawList.hpp"

#include <cstdio>
#include <memory>

using namespace Flux;

namespace {
    bool RunHistoryTests() {
        FrameHistory history;
        CHECK(history.GetCount() == 0 && history.GetScale() == 20.0);
        // 100 images de 10 ms : une seconde, soit 20 instants, quelle que soit la cadence.
        for (int i = 0; i < 100; ++i) {
            history.Add({.total = 10.0, .cpu = 3.0, .gpu = i == 97 ? 9.0 : 6.0});
        }
        CHECK(history.GetCount() == 20 && history.GetScale() == 10.0);
        CHECK(history.Get(0).gpu == 9.0 && history.Get(1).gpu == 6.0); // la pire image de l'instant
        CHECK(history.Get(0).cpu == 3.0);

        // Un à-coup de 200 ms occupe 4 instants et se voit sans écraser le reste.
        for (int i = 0; i < 1000; ++i) {
            history.Add({.total = 10.0, .cpu = 3.0, .gpu = -1.0});
        }
        CHECK(history.GetCount() == FrameHistory::SlotCount && history.Get(0).gpu < 0.0);
        history.Add({.total = 200.0, .cpu = 190.0, .gpu = 6.0});
        CHECK(history.Get(0).total == 200.0 && history.Get(3).total == 200.0 && history.Get(4).total == 10.0);
        CHECK(history.GetScale() == 40.0);

        // Toujours lent : l'échelle suit. Une pause énorme ne dépasse pas l'historique.
        history.Add({.total = 1.0e9, .cpu = 70.0, .gpu = 70.0});
        CHECK(history.GetCount() == FrameHistory::SlotCount && history.GetScale() == 160.0);
        for (int i = 0; i < 300; ++i) {
            history.Add({.total = 70.0, .cpu = 60.0, .gpu = 30.0});
        }
        CHECK(history.GetScale() == 80.0);
        return true;
    }

    bool RunDrawingTests(const UI::Font& font) {
        FrameHistory history;
        for (int i = 0; i < 1000; ++i) {
            history.Add({.total = i == 900 ? 300.0 : 16.7, .cpu = 4.0, .gpu = 11.0});
        }
        UI::Context ui(font);
        UI::DrawList output(font);
        Input input;
        const UI::Rect chart{{120.0f, 145.0f}, {300.0f, 180.0f}};
        bool over = false;
        const auto frame = [&](Math::Vector2f mouse) {
            input.BeginFrame();
            input.SetMousePosition(mouse);
            output.Clear();
            ui.BeginFrame(input, {1280.0f, 720.0f}, 1.0 / 60.0);
            if (ui.BeginPanel("Moteur", {100.0f, 100.0f}, 360.0f)) {
                DrawFrameChart(ui, history, {.total = 16.7, .cpu = 4.0, .gpu = -1.0});
                over = ui.GetMouseOver(chart).has_value();
                DrawCostBar(ui, "Une passe au nom bien trop long pour sa colonne", 50.0, 10.0, CostKind::Gpu);
                DrawCostBar(ui, "Inconnue", -1.0, 0.0, CostKind::Cpu, 3);
            }
            ui.EndPanel();
            ui.EndFrame(output);
            return output.GetVertices().size();
        };
        frame({900.0f, 600.0f});
        frame({900.0f, 600.0f});
        CHECK(!over);
        for (const UI::Vertex& vertex : output.GetVertices()) { // marge : l'ombre du panneau
            CHECK(vertex.position.x > 60.0f && vertex.position.x < 500.0f && vertex.position.y > 60.0f);
        }
        frame({200.0f, 160.0f});
        frame({200.0f, 160.0f});
        CHECK(over);
        return true;
    }
}

bool RunEngineChartsTests() {
    auto font = UI::Font::Load(Platform::GetExecutableDirectory() / "assets" / "fonts" / "Arimo.ttf");
    if (!font) {
        std::printf("ÉCHEC : police introuvable (%s)\n", font.error().c_str());
        return false;
    }
    return RunHistoryTests() && RunDrawingTests(**font);
}
