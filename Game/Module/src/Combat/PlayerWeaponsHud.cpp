#include "Hud.hpp"

#include "Combat/CombatAI.hpp"
#include "Combat/GroundCombat.hpp"
#include "GameSim.hpp"
#include "HudBar.hpp"
#include "Combat/Weapons.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Platform/Window.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/Scene/Components/Character.hpp>
#include <Flux/Scene/Components/Ship.hpp>
#include <Flux/Scene/Picking.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/Scene/Ships.hpp>
#include <Flux/UI/DrawList.hpp>
#include <Flux/UI/HudText.hpp>

#include <algorithm>
#include <cmath>
#include <string>

namespace Game {
    namespace {
        using namespace Flux;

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
            const float fraction = GetFraction(*health);
            DrawBottomBar(engine, view, "Coque", fraction, fraction < 0.25f);
        }

        // Vaisseaux ennemis proches, aux commandes : à 1 km, un chasseur ne fait qu'une trentaine de pixels. Un triangle et
        // sa distance au-dessus de chacun ; hors de la vue, une flèche autour du centre, du côté où tourner.
        void DrawEnemies(Engine& engine, const HudView& view, Entity lockTarget) {
            constexpr double Range = 6000.0; // m, la portée de vue des ennemis par défaut (CombatAIComponent)
            constexpr Math::LinearColor EnemyColor{1.0f, 0.45f, 0.3f, 0.85f};
            constexpr float LabelSize = 13.0f;
            const Scene& scene = engine.GetScene();
            if (Ships::GetPilotedShip(scene, engine.GetPlayer()) == NullEntity) {
                return;
            }
            const Camera& camera = engine.GetCamera();
            const ScreenProjection projection(camera, view.min, view.max);
            UI::DrawList& list = engine.GetRenderer().GetOverlay();
            for (const auto [entity, ai, ship] : scene.GetRegistry().view<const CombatAIComponent, const ShipComponent>().each()) {
                const Math::Vector3d offset = Math::Delta(camera.position, scene.GetWorldPosition(entity));
                const double distance = Math::Length(offset);
                if (entity == lockTarget || distance > Range || distance < 1.0) {
                    continue; // la cible verrouillée a déjà ses coins et sa distance
                }
                const auto point = projection.ToScreen(offset);
                if (point && point->x > view.min.x && point->x < view.max.x && point->y > view.min.y && point->y < view.max.y) {
                    const Math::Vector2f tip{point->x, point->y - 12.0f};
                    list.AddLine(tip, {tip.x - 6.0f, tip.y - 9.0f}, EnemyColor, 2.0f);
                    list.AddLine({tip.x - 6.0f, tip.y - 9.0f}, {tip.x + 6.0f, tip.y - 9.0f}, EnemyColor, 2.0f);
                    list.AddLine({tip.x + 6.0f, tip.y - 9.0f}, tip, EnemyColor, 2.0f);
                    const std::string label = FormatDistance(distance);
                    const Math::Vector2f extent = list.MeasureText(label, LabelSize);
                    list.AddText({tip.x - extent.x * 0.5f, tip.y - 12.0f - extent.y}, label, LabelSize, EnemyColor);
                    continue;
                }
                const Math::Vector3f direction(offset / distance);
                Math::Vector2f side{Math::Dot(direction, camera.GetRight()), -Math::Dot(direction, camera.GetUp())};
                const float length = std::hypot(side.x, side.y);
                side = length > 1.0e-3f ? side * (1.0f / length) : Math::Vector2f{0.0f, 1.0f}; // droit derrière
                const Math::Vector2f across{-side.y, side.x};
                const Math::Vector2f tip = view.GetCenter() + side * (0.36f * std::min(view.GetSize().x, view.GetSize().y));
                list.AddLine(tip, tip - side * 14.0f + across * 9.0f, EnemyColor, 2.5f);
                list.AddLine(tip, tip - side * 14.0f - across * 9.0f, EnemyColor, 2.5f);
            }
        }

        // À pied : barre de vie au-dessus des pillards proches, et santé du joueur en bas au centre (au-dessus du souffle)
        // quand il y a des pillards ou qu'il est blessé.
        void DrawVitals(Engine& engine, const HudView& view) {
            const Scene& scene = engine.GetScene();
            const Entity player = engine.GetPlayer();
            const auto* character = player != NullEntity && scene.IsValid(player) ? scene.TryGet<CharacterComponent>(player) : nullptr;
            const auto* health = character && character->seat == NullEntity ? scene.TryGet<HealthComponent>(player) : nullptr;
            if (!health) {
                return;
            }
            constexpr double RaiderBarDistance = 120.0; // m
            constexpr Math::LinearColor RaiderColor{1.0f, 0.35f, 0.25f, 0.95f};
            UI::DrawList& list = engine.GetRenderer().GetOverlay();
            const Camera& camera = engine.GetCamera();
            const ScreenProjection projection(camera, view.min, view.max);
            bool danger = false;
            for (const auto [entity, raider, raiderHealth] : scene.GetRegistry().view<const RaiderComponent, const HealthComponent>().each()) {
                Math::WorldPosition head = scene.GetWorldPosition(entity);
                head += Math::Vector3d(scene.GetWorldRotation(entity).Rotate(Math::Vector3f{0.0f, 2.1f, 0.0f}));
                const Math::Vector3d offset = Math::Delta(camera.position, head);
                if (Math::Length(offset) > RaiderBarDistance) {
                    continue;
                }
                danger = true;
                if (const auto point = projection.ToScreen(offset)) {
                    DrawBar(list, {point->x - 20.0f, point->y - 3.0f}, {40.0f, 4.0f}, GetFraction(raiderHealth), RaiderColor);
                }
            }
            const float fraction = GetFraction(*health);
            if (danger || fraction < 1.0f) {
                DrawBottomBar(engine, view, "Santé", fraction, fraction < 0.25f, 1);
            }
        }

        // Cible verrouillée : quatre coins autour d'elle, sa distance et sa barre de vie.
        void DrawLock(Engine& engine, double) {
            DrawHull(engine, engine.GetHudView());
            DrawVitals(engine, engine.GetHudView());
            const Scene& scene = engine.GetScene();
            const PilotWeaponsComponent* state = PlayerWeapons::FindState(scene, engine.GetPlayer());
            const Entity lockTarget = state ? state->lockTarget : NullEntity;
            DrawEnemies(engine, engine.GetHudView(), lockTarget);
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
