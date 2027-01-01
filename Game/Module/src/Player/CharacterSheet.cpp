#include "Hud.hpp"

#include "HoloStyle.hpp"
#include "Player/Attributes.hpp"
#include "Player/Wallet.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/UI/Context.hpp>
#include <Flux/UI/DrawList.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <memory>
#include <string_view>

// Feuille du personnage : faction, crédits et attributs du joueur.
namespace Game {
    namespace {
        using namespace Flux;

        constexpr float Width = 520.0f;
        constexpr float Height = 500.0f;
        constexpr const char* SheetSystem = "Personnage : fenêtre";

        struct CharacterSheet
        {
            bool open = false;
            HoloStyle holo;
        };

        void DrawAttribute(UI::Context& ui, std::string_view name, std::string_view effect, float rating) {
            ui.Stat(name, std::format("{:.0f} / {:.0f}", std::floor(rating), Attributes::Max));
            ui.ProgressBar(rating / Attributes::Max); // la part après la virgule se voit : le point suivant approche
            ui.HelpText(effect);
        }

        void Draw(Engine& engine, CharacterSheet& sheet) {
            const HudView view = engine.GetHudView();
            const UI::Style& style = sheet.holo.Get(engine, view.GetTextScale()); // même fenêtre fermée : la police se charge d'avance
            const Scene& scene = engine.GetScene();
            const Entity player = engine.GetPlayer();
            if (!sheet.open || !scene.IsValid(player)) {
                return;
            }
            const float scale = view.GetTextScale();
            const Math::Vector2f size{std::min(Width * scale, view.GetSize().x), std::min(Height * scale, view.GetSize().y)};
            const Math::Vector2f corner = view.GetCenter() - size * 0.5f;
            UI::Context& ui = engine.GetUi();
            ui.PushStyle(style);
            if (ui.BeginPanel("PERSONNAGE###personnage", corner, size.x, size.y, &sheet.open)) {
                ui.BeginSection("IDENTITÉ");
                const float side = 56.0f * scale;
                UI::Rect area;
                if (UI::DrawList* list = ui.Canvas({0.0f, side}, area)) {
                    HoloStyle::DrawEmblem(*list, {area.min, area.min + Math::Vector2f{side, side}}, style.checkMark);
                    const Math::Vector2f text = area.min + Math::Vector2f{side + 14.0f * scale, 6.0f * scale};
                    list->AddText(text, "La Concorde", style.fontSize, style.text);
                    list->AddText(text + Math::Vector2f{0.0f, 23.0f * scale}, "Faction", 14.0f * scale, style.textDisabled);
                }
                ui.Stat("Crédits", Wallet::Format(Wallet::GetCredits(scene, player)), HoloStyle::Amber());
                ui.EndSection();
                ui.BeginSection("ATTRIBUTS");
                if (const auto* attributes = scene.TryGet<AttributesComponent>(player)) {
                    DrawAttribute(ui, "Force", "Hauteur du saut", attributes->strength);
                    DrawAttribute(ui, "Agilité", "Vitesse de course, démarrages et arrêts", attributes->agility);
                    DrawAttribute(ui, "Endurance", "Durée de course", attributes->endurance);
                } else {
                    ui.TextDisabled("Aucun attribut.");
                }
                ui.EndSection();
            }
            ui.EndPanel();
            ui.PopStyle();
        }
    }

    std::shared_ptr<bool> RegisterCharacterSheet(Engine& engine) {
        auto sheet = std::make_shared<CharacterSheet>();
        engine.AddGameSystem(Engine::GameStage::Hud, SheetSystem, [sheet](Engine& e, double) { Draw(e, *sheet); });
        return {sheet, &sheet->open};
    }

    void UnregisterCharacterSheet(Engine& engine) {
        engine.RemoveGameSystem(SheetSystem);
    }
}
