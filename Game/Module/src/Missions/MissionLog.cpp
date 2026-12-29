#include "Hud.hpp"

#include "GameSim.hpp"
#include "HoloStyle.hpp"
#include "Missions/MissionGiver.hpp"
#include "Missions/MissionHistory.hpp"
#include "Missions/MissionMap.hpp"
#include "Missions/MissionNodes.hpp"
#include "Player/Wallet.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/Scene/Picking.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/UI/Context.hpp>
#include <Flux/UI/DrawList.hpp>
#include <Flux/UI/HudText.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

// Fenêtre des missions : un onglet par mission du joueur, puis le détail de celle qu'il choisit (carte, ordre de
// mission, étapes faites, en cours et à venir, récompense, ennemis, donneur), avec « Suivre » et « Abandonner ».
namespace Game {
    namespace {
        using namespace Flux;
        using Status = MissionStepState::Status;

        constexpr float Width = 1240.0f;
        constexpr float Height = 824.0f;
        constexpr float SideWidth = 430.0f; // sections, à droite de la carte
        constexpr float MapMinWidth = 420.0f; // fenêtre plus étroite (petite vue) : sans la carte
        constexpr float FooterHeight = 50.0f;
        constexpr const char* LogSystem = "Missions : fenêtre";
        constexpr const char* KeySystem = "Missions : touche";
        constexpr const char* RemoteKeySystem = "Missions : touche, monde répliqué";

        struct MissionLog
        {
            bool open = false;
            bool history = false; // page « Accomplies »
            HoloStyle holo;
            MissionMap map;
            ModelHolograms holograms;
            double seconds = 0.0; // pour ce qui bouge sur la carte et l'onde de la transmission
            std::uint32_t selected = 0; // ActiveMission::id montrée à droite ; finie : la suivie la remplace
        };

        std::string NameOf(const Scene& scene, Entity entity) {
            const auto* name = scene.IsValid(entity) ? scene.TryGet<NameComponent>(entity) : nullptr;
            return name ? name->name : std::string("inconnu");
        }

        void DrawSteps(Engine& engine, const ActiveMission& mission) {
            UI::Context& ui = engine.GetUi();
            const MissionGraph& graph = *mission.graph;
            const Math::WorldPosition eye = engine.GetCamera().position;
            for (const int index : graph.GetOrder()) {
                const MissionNode& node = *graph.steps[static_cast<std::size_t>(index)].node;
                const MissionStepState& state = mission.steps[static_cast<std::size_t>(index)];
                // Une étape sans résumé (payer, attendre...) ne regarde pas le joueur.
                const std::string summary = node.Summarize(graph);
                using Task = UI::Context::TaskState;
                if (state.status == Status::Active) {
                    if (auto objective = node.Describe(engine.GetScene(), mission, state, eye); objective && !objective->text.empty()) {
                        char& first = objective->text[0]; // « atteindre le point »
                        first = static_cast<char>(std::toupper(static_cast<unsigned char>(first)));
                        ui.TaskRow(objective->text, objective->marker ? FormatDistance(objective->distance) : std::string{}, Task::Active,
                                   HoloStyle::Amber());
                        if (!summary.empty()) {
                            ui.HelpText(summary);
                        }
                    } else if (!summary.empty()) {
                        ui.TaskRow(summary, {}, Task::Active, HoloStyle::Amber());
                    }
                } else if (!summary.empty() && state.status != Status::Stopped) {
                    ui.TaskRow(summary, {}, state.status == Status::Done ? Task::Done : Task::Pending, HoloStyle::Amber());
                }
            }
        }

        // Emblème de la faction, titre de la mission, et d'où elle vient dessous.
        void DrawTitle(UI::Context& ui, std::string_view title, std::string_view origin) {
            const UI::Style& style = ui.GetStyle();
            constexpr float Side = 56.0f;
            UI::Rect area;
            UI::DrawList* list = ui.Canvas({0.0f, Side}, area);
            if (!list) {
                return;
            }
            HoloStyle::DrawEmblem(*list, {area.min, area.min + Math::Vector2f{Side, Side}}, style.checkMark);
            const Math::Vector2f text = area.min + Math::Vector2f{Side + 14.0f, 0.0f};
            list->PushClipRect(area.min, area.max);
            const UI::FontRef font = style.titleFont.font ? style.titleFont : UI::FontRef{&list->GetFont()};
            list->AddText(font, text, title, 27.0f, style.checkMark);
            list->AddText(text + Math::Vector2f{0.0f, 33.0f}, origin, style.fontSize, style.textDisabled);
            list->PopClipRect();
        }

        // Le donneur qui « appelle » : portrait (l'emblème en attendant), nom, lieu et onde. La voix viendra peut-être plus tard ;
        // l'onde n'est qu'un décor.
        void DrawTransmission(UI::Context& ui, std::string_view giver, std::string_view place,
                              const std::optional<UI::TextureInfo>& portrait, double seconds) {
            const UI::Style& style = ui.GetStyle();
            constexpr float Side = 114.0f;
            UI::Rect area;
            UI::DrawList* list = ui.Canvas({0.0f, Side}, area);
            if (!list) {
                return;
            }
            const UI::Rect picture{area.min, area.min + Math::Vector2f{Side, Side}};
            list->AddRect(picture.min, picture.max, style.frame);
            if (portrait) {
                list->AddImage(picture.min, picture.max, portrait->id);
                for (float y = picture.min.y; y < picture.max.y; y += 3.0f) { // lignes d'un écran, comme sur la carte
                    list->AddRect({picture.min.x, y}, {picture.max.x, y + 1.0f}, {0.0f, 0.02f, 0.03f, 0.3f});
                }
                // Une bande claire descend lentement : la liaison est en direct.
                const float sweep = picture.min.y + Side * static_cast<float>(std::fmod(seconds * 0.28, 1.0));
                Math::LinearColor band = style.checkMark;
                band.a = 0.06f;
                list->PushClipRect(picture.min, picture.max);
                list->AddRect({picture.min.x, sweep}, {picture.max.x, sweep + 9.0f}, band);
                list->PopClipRect();
            } else {
                const Math::Vector2f inset{26.0f, 26.0f};
                HoloStyle::DrawEmblem(*list, {picture.min + inset, picture.max - inset}, style.checkMark);
            }
            list->AddRectOutline(picture.min, picture.max, style.relief.outline);
            const float x = picture.max.x + 14.0f;
            list->PushClipRect(area.min, area.max);
            list->AddText({x, area.min.y + 4.0f}, giver, 18.0f, style.text);
            list->AddText({x, area.min.y + 28.0f}, place, 14.0f, style.textDisabled);
            list->PopClipRect();
            const float base = area.max.y - 24.0f;
            const int bars = std::max(0, static_cast<int>((area.max.x - x) / 6.0f));
            for (int i = 0; i < bars; ++i) {
                const float t = static_cast<float>(seconds);
                const float wave = std::sin(static_cast<float>(i) * 0.9f + t * 5.0f) * std::sin(static_cast<float>(i) * 0.37f - t * 2.3f);
                const float half = 1.5f + 17.0f * std::abs(wave);
                const float left = x + static_cast<float>(i) * 6.0f;
                list->AddRect({left, base - half}, {left + 2.0f, base + half}, style.checkMark);
            }
        }

        void DrawDetails(Engine& engine, MissionState& missions, const ActiveMission& mission, MissionLog& log) {
            UI::Context& ui = engine.GetUi();
            const Scene& scene = engine.GetScene();
            const Entity station = scene.IsValid(mission.giver) ? Missions::GetStation(scene, mission.giver) : Entity{NullEntity};
            const std::string place = NameOf(scene, station);
            const bool tracked = missions.tracked == mission.id;

            DrawTitle(ui, mission.graph->title, std::format("La Concorde · {}{}", place, tracked ? " · Mission suivie" : ""));

            // Demandé avant ceux de la carte : les portraits se font un à un, et on regarde d'abord qui parle.
            const std::optional<UI::TextureInfo> portrait = log.holograms.Get(engine, mission.giver, ModelHolograms::Framing::Face);
            const float height = ui.GetAvailableHeight() - FooterHeight;
            const float mapWidth = ui.GetAvailableWidth() - SideWidth;
            if (mapWidth >= MapMinWidth && station != NullEntity) {
                UI::Rect area;
                if (UI::DrawList* list = ui.Canvas({mapWidth, height}, area)) {
                    log.map.Draw(engine, *list, area, ui.GetStyle(), mission, station, log.holograms, log.seconds);
                }
                ui.SameLine();
            }
            ui.BeginChild("sections", 0.0f, height, false);
            ui.BeginSection("RÉSUMÉ");
            ui.Paragraph(mission.graph->briefing);
            ui.EndSection();
            ui.BeginSection("OBJECTIFS");
            DrawSteps(engine, mission);
            ui.EndSection();
            // Récompense et danger côte à côte : la transmission reste visible sans faire défiler.
            const std::int32_t enemies = Missions::CountEnemies(*mission.graph);
            const float cards = mission.paid > 0 ? 124.0f : 94.0f;
            ui.BeginChild("récompense", enemies > 0 ? 0.5f * (ui.GetAvailableWidth() - ui.GetStyle().itemSpacing) : 0.0f, cards, false);
            ui.BeginSection("RÉCOMPENSE");
            const std::optional<std::int32_t> reward = Missions::GetReward(*mission.graph);
            ui.Stat("À gagner", reward ? Wallet::Format(*reward) : std::string("variable"), HoloStyle::Amber());
            if (mission.paid > 0) {
                ui.Stat("Déjà versé", Wallet::Format(mission.paid), HoloStyle::Amber());
            }
            ui.EndSection();
            ui.EndChild();
            if (enemies > 0) {
                ui.SameLine();
                ui.BeginChild("danger", 0.0f, cards, false);
                ui.BeginSection("DANGER", HoloStyle::Danger());
                ui.Stat("Ennemis", std::to_string(enemies), HoloStyle::Danger());
                ui.EndSection();
                ui.EndChild();
            }
            ui.BeginSection("TRANSMISSION");
            DrawTransmission(ui, NameOf(scene, mission.giver), place, portrait, log.seconds);
            ui.EndSection();
            ui.EndChild();

            ui.BeginDisabled(tracked);
            if (ui.AccentButton(tracked ? "Mission suivie" : "Suivre")) {
                missions.request = {MissionRequest::Kind::Track, mission.id}; // fait au pas suivant, ici ou sur le serveur
            }
            ui.EndDisabled();
            ui.SameLine();
            if (ui.TintedButton("Abandonner", HoloStyle::Danger())) {
                missions.request = {MissionRequest::Kind::Abandon, mission.id};
            }
        }

        void DrawTabs(UI::Context& ui, const MissionState& missions, std::uint32_t& selected) {
            const float right = ui.GetAvailableWidth();
            float used = 0.0f;
            for (const ActiveMission& mission : missions.active) {
                // L'œil marque la mission suivie, celle dont l'écran montre les objectifs.
                const UI::Icon icon = mission.id == missions.tracked ? UI::Icon::Eye : UI::Icon::None;
                const float width = ui.MeasureText(mission.graph->title).x + 60.0f; // titre, marges et œil
                if (used > 0.0f && used + width <= right) {
                    ui.SameLine();
                } else {
                    used = 0.0f; // à la ligne
                }
                if (ui.Tab(std::format("{}###{}", mission.graph->title, mission.id), icon, mission.id == selected)) {
                    selected = mission.id;
                }
                used += ui.GetItemRect().GetSize().x + ui.GetStyle().itemSpacing;
            }
        }

        void Draw(Engine& engine, MissionLog& log) {
            const UI::Style& style = log.holo.Get(engine); // même fenêtre fermée : la police se charge d'avance
            PlayerStateComponent* state = log.open ? FindPlayerState(engine.GetScene(), engine.GetPlayer()) : nullptr;
            if (!state) {
                return;
            }
            MissionState& missions = state->missions;
            const HudView view = engine.GetHudView();
            // Petite vue (jouer dans l'éditeur) : la fenêtre y tient quand même.
            const Math::Vector2f size{std::min(Width, view.GetSize().x), std::min(Height, view.GetSize().y)};
            const Math::Vector2f corner = view.GetCenter() - size * 0.5f;
            UI::Context& ui = engine.GetUi();
            ui.PushStyle(style);
            if (ui.BeginPanel("MISSIONS###journal", corner, size.x, size.y, &log.open)) {
                if (ui.Tab("En cours###page en cours", UI::Icon::None, !log.history)) {
                    log.history = false;
                }
                ui.SameLine();
                if (ui.Tab("Accomplies###page accomplies", UI::Icon::None, log.history)) {
                    log.history = true;
                }
                if (log.history) {
                    DrawMissionHistory(ui, missions);
                } else if (missions.active.empty()) {
                    ui.Text("Aucune mission en cours.");
                    ui.TextDisabled("Parlez à un donneur de missions (F près de lui).");
                } else {
                    if (!missions.Find(log.selected)) {
                        log.selected = missions.tracked;
                    }
                    DrawTabs(ui, missions, log.selected);
                    if (const ActiveMission* mission = missions.Find(log.selected)) {
                        DrawDetails(engine, missions, *mission, log);
                    }
                }
            }
            ui.EndPanel();
            ui.PopStyle();
        }
    }

    void RegisterMissionLog(Engine& engine, InputActionId toggle) {
        auto log = std::make_shared<MissionLog>();
        engine.AddGameSystem(Engine::GameStage::Hud, LogSystem, [log](Engine& e, double deltaSeconds) {
            log->seconds += deltaSeconds;
            Draw(e, *log);
            log->holograms.Update(e);
        });
        // Un pas joué ici passe par Interaction, un pas chez le client d'un serveur par Replication : jamais les deux.
        const auto listen = [log, toggle](Engine& e, double) {
            if (e.GetPlayerCommand(e.GetPlayer()).WasPressed(toggle)) {
                log->open = !log->open;
            }
        };
        engine.AddGameSystem(Engine::GameStage::Interaction, KeySystem, listen);
        engine.AddGameSystem(Engine::GameStage::Replication, RemoteKeySystem, listen);
    }

    void UnregisterMissionLog(Engine& engine) {
        for (const char* system : {LogSystem, KeySystem, RemoteKeySystem}) {
            engine.RemoveGameSystem(system);
        }
    }
}
