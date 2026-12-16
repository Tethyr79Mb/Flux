#include "Hud.hpp"

#include "GameSim.hpp"
#include "Weapons.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Platform/Window.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/Scene/Picking.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/Scene/Ships.hpp>
#include <Flux/UI/DrawList.hpp>
#include <Flux/UI/HudText.hpp>

#include <algorithm>
#include <format>
#include <string>

namespace Game {
    namespace {
        using namespace Flux;

        // Barre de vie : fond sombre, part restante de la couleur donnée.
        void DrawBar(UI::DrawList& list, Math::Vector2f topLeft, Math::Vector2f size, float fraction, Math::LinearColor color) {
            list.AddRect(topLeft, topLeft + size, {0.0f, 0.0f, 0.0f, 0.55f});
            list.AddRect(topLeft, topLeft + Math::Vector2f{size.x * std::clamp(fraction, 0.0f, 1.0f), size.y}, color);
        }

        float GetFraction(const HealthComponent& health) {
            const float max = GetMaxHealth(health);
            return max > 0.0f ? health.health / max : 0.0f;
        }

        // Coque du vaisseau piloté, en bas au centre : rouge sous un quart.
        void DrawHull(Engine& engine, const HudView& view) {
            const Scene& scene = engine.GetScene();
            const Entity ship = Ships::GetPilotedShip(scene, engine.GetPlayer());
            const auto* health = ship != NullEntity ? scene.TryGet<HealthComponent>(ship) : nullptr;
            if (!health) {
                return;
            }
            UI::DrawList& list = engine.GetRenderer().GetOverlay();
            const float fraction = GetFraction(*health);
            constexpr Math::Vector2f Size{220.0f, 8.0f};
            const Math::Vector2f topLeft{view.GetCenter().x - Size.x * 0.5f, view.max.y - 60.0f};
            const Math::LinearColor color = fraction < 0.25f ? Math::LinearColor{1.0f, 0.25f, 0.2f, 0.95f}
                                                             : Math::LinearColor{0.45f, 0.85f, 1.0f, 0.95f};
            DrawBar(list, topLeft, Size, fraction, color);
            const std::string label = std::format("Coque {:.0f} %", 100.0f * std::clamp(fraction, 0.0f, 1.0f));
            constexpr float LabelSize = 14.0f;
            const Math::Vector2f extent = list.MeasureText(label, LabelSize);
            list.AddText({view.GetCenter().x - extent.x * 0.5f, topLeft.y - extent.y - 4.0f}, label, LabelSize, color);
        }

        // Cible verrouillée : quatre coins autour d'elle, sa distance et sa barre de vie.
        void DrawLock(Engine& engine, double) {
            DrawHull(engine, engine.GetHudView());
            const Scene& scene = engine.GetScene();
            const PilotWeaponsComponent* state = PlayerWeapons::FindState(scene, engine.GetPlayer());
            const Entity lockTarget = state ? state->lockTarget : NullEntity;
            if (lockTarget == NullEntity || !scene.IsValid(lockTarget)) {
                return;
            }
            const Camera& camera = engine.GetCamera();
            const HudView view = engine.GetHudView();
            const Math::Vector3d offset = Math::Delta(camera.position, scene.GetWorldPosition(lockTarget));
            const auto point = ScreenProjection(camera, view.min, view.max).ToScreen(offset);
            if (!point) {
                return;
            }
            UI::DrawList& list = engine.GetRenderer().GetOverlay();
            constexpr float Half = 22.0f;
            constexpr float Corner = 9.0f;
            constexpr Math::LinearColor LockColor{1.0f, 0.35f, 0.2f, 0.95f};
            for (const float sx : {-1.0f, 1.0f}) {
                for (const float sy : {-1.0f, 1.0f}) {
                    const Math::Vector2f tip{point->x + sx * Half, point->y + sy * Half};
                    list.AddLine(tip, {tip.x - sx * Corner, tip.y}, LockColor, 2.0f);
                    list.AddLine(tip, {tip.x, tip.y - sy * Corner}, LockColor, 2.0f);
                }
            }
            const std::string label = FormatDistance(Math::Length(offset));
            constexpr float LabelSize = 15.0f;
            const Math::Vector2f labelExtent = list.MeasureText(label, LabelSize);
            list.AddText({point->x - labelExtent.x * 0.5f, point->y + Half + 4.0f}, label, LabelSize, LockColor);
            if (const auto* health = scene.TryGet<HealthComponent>(lockTarget)) {
                DrawBar(list, {point->x - Half, point->y - Half - 10.0f}, {2.0f * Half, 4.0f}, GetFraction(*health), LockColor);
            }
        }

        constexpr const char* HudSystem = "Armes du joueur : affichage";
    }

    void RegisterPlayerWeaponsHud(Engine& engine) {
        engine.AddGameSystem(Engine::GameStage::Hud, HudSystem, DrawLock);
    }

    void UnregisterPlayerWeaponsHud(Engine& engine) {
        engine.RemoveGameSystem(HudSystem);
    }
}
