#include "Ship/CockpitScreens.hpp"

#include "Ship/FlightInfo.hpp"
#include "GameSim.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/UI/DrawList.hpp>
#include <Flux/UI/HudText.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <format>
#include <numbers>
#include <string>
#include <string_view>

namespace Game {
    namespace {
        using namespace Flux;

        constexpr const char* HorizonDrawing = "Cockpit : horizon";
        constexpr const char* MapDrawing = "Cockpit : carte";
        constexpr const char* DestinationValue = "Navigation : destination";
        constexpr const char* DistanceValue = "Navigation : distance";
        constexpr const char* StateValue = "Navigation : état";

        constexpr float Radians = std::numbers::pi_v<float> / 180.0f;
        constexpr Math::LinearColor LineColor{0.9f, 0.97f, 1.0f, 1.0f};
        constexpr Math::LinearColor ScaleColor{0.55f, 0.85f, 1.0f, 0.35f};
        constexpr Math::LinearColor DestinationColor{0.55f, 0.85f, 1.0f, 1.0f};
        constexpr Math::LinearColor AimColor{1.0f, 0.6f, 0.15f, 1.0f};

        void AddCenteredText(UI::DrawList& list, Math::Vector2f center, std::string_view text, float size, Math::LinearColor color) {
            list.AddText(center - list.MeasureText(text, size) * 0.5f, text, size, color);
        }

        // Partie du rectangle du côté de la ligne (point, normal) où pointe normal, en triangles entiers : AddTriangle
        // écarte un triangle qui dépasse, il ne le découpe pas.
        void FillSide(UI::DrawList& list, Math::Vector2f min, Math::Vector2f max, Math::Vector2f point, Math::Vector2f normal,
                      Math::LinearColor color) {
            const std::array<Math::Vector2f, 4> corners{min, {max.x, min.y}, max, {min.x, max.y}};
            std::array<Math::Vector2f, 6> polygon;
            std::size_t count = 0;
            const auto side = [&](Math::Vector2f p) { return (p.x - point.x) * normal.x + (p.y - point.y) * normal.y; };
            for (std::size_t i = 0; i < corners.size(); ++i) {
                const Math::Vector2f a = corners[i];
                const Math::Vector2f b = corners[(i + 1) % corners.size()];
                const float da = side(a);
                const float db = side(b);
                if (da >= 0.0f) {
                    polygon[count++] = a;
                }
                if ((da >= 0.0f) != (db >= 0.0f)) {
                    const Math::Vector2f cut = a + (b - a) * (da / (da - db));
                    polygon[count++] = {std::clamp(cut.x, min.x, max.x), std::clamp(cut.y, min.y, max.y)};
                }
            }
            for (std::size_t i = 2; i < count; ++i) {
                list.AddTriangle(polygon[0], polygon[i - 1], polygon[i], color);
            }
        }

        void PaintHorizon(UI::DrawList& list, Math::Vector2f min, Math::Vector2f max, float scale) {
            const FlightInfo::Readout& readout = FlightInfo::GetReadout();
            if (readout.piloting && readout.nearPlanet) {
                DrawHorizon(list, min, max, scale, readout.pitch, readout.roll);
            } else if (readout.piloting) {
                // Loin des planètes, il n'y a ni haut ni bas.
                AddCenteredText(list, (min + max) * 0.5f, "ESPACE : PAS D'HORIZON", 46.0f * scale, ScaleColor);
            }
        }

        const NavigationState* FindNavigation(Engine& engine) {
            if (!FlightInfo::GetReadout().piloting) {
                return nullptr;
            }
            const PlayerStateComponent* player = FindPlayerState(engine.GetScene(), engine.GetPlayer());
            return player ? &player->navigation : nullptr;
        }

        const WarpDriveComponent* FindActiveWarp(Engine& engine) {
            const Entity ship = FlightInfo::GetReadout().ship;
            const Scene& scene = engine.GetScene();
            const auto* drive = ship != NullEntity && scene.IsValid(ship) ? scene.TryGet<WarpDriveComponent>(ship) : nullptr;
            return drive && drive->stage != WarpStage::Off ? drive : nullptr;
        }

        const Warp::Destination* FindAimed(const NavigationState& state) {
            return state.aim >= 0 && state.aim < static_cast<int>(state.destinations.size())
                       ? &state.destinations[static_cast<std::size_t>(state.aim)]
                       : nullptr;
        }

        // Destinations vues de dessus, le nez du vaisseau vers le haut. L'éloignement du centre suit le logarithme de la
        // distance : une station à 10 km et une planète à des millions de km tiennent sur la même carte.
        void PaintMap(Engine& engine, UI::DrawList& list, Math::Vector2f min, Math::Vector2f max, float scale) {
            const Math::Vector2f center = (min + max) * 0.5f;
            const float reach = std::min(max.x - min.x, max.y - min.y) * 0.5f - 12.0f * scale;
            constexpr double NearLog = 3.0; // 1 km au centre
            constexpr double FarLog = 12.0; // 1 milliard de km au bord
            struct Ring { float radius; std::string_view label; };
            for (const Ring& ring : {Ring{1.0f / 3.0f, "1 000 km"}, Ring{2.0f / 3.0f, "1 million km"}, Ring{1.0f, "1 milliard km"}}) {
                list.AddCircleOutline(center, reach * ring.radius, ScaleColor, 2.5f * scale);
                list.AddText(center + Math::Vector2f{8.0f * scale, reach * ring.radius - 40.0f * scale}, ring.label, 30.0f * scale, ScaleColor);
            }
            list.AddLine(center - Math::Vector2f{0.0f, reach}, center - Math::Vector2f{0.0f, 40.0f * scale}, ScaleColor, 2.5f * scale);
            const float mark = 22.0f * scale;
            list.AddTriangle(center + Math::Vector2f{0.0f, -mark * 1.3f}, center + Math::Vector2f{mark * 0.8f, mark},
                             center + Math::Vector2f{-mark * 0.8f, mark}, LineColor);

            const NavigationState* state = FindNavigation(engine);
            const Scene& scene = engine.GetScene();
            const Entity ship = FlightInfo::GetReadout().ship;
            if (!state || !scene.IsValid(ship)) {
                return;
            }
            const WarpDriveComponent* warp = FindActiveWarp(engine);
            const Warp::Destination* aimed = FindAimed(*state);
            const Math::WorldPosition origin = scene.GetWorldPosition(ship);
            const Math::Quaternionf toShip = scene.GetWorldRotation(ship).Conjugate();
            for (const Warp::Destination& destination : state->destinations) {
                const Math::Vector3d offset = Math::Delta(origin, destination.position);
                const double distance = Math::Length(offset);
                if (distance < 1.0) {
                    continue;
                }
                const Math::Vector3f local = toShip.Rotate(Math::Vector3f(offset / distance));
                const float flat = std::hypot(local.x, local.z);
                const Math::Vector2f direction = flat > 1.0e-3f ? Math::Vector2f{local.x / flat, local.z / flat} : Math::Vector2f{0.0f, -1.0f};
                const float level = static_cast<float>(std::clamp((std::log10(distance) - NearLog) / (FarLog - NearLog), 0.08, 1.0));
                const Math::Vector2f point = center + direction * (reach * level);
                const bool chosen = warp ? destination.position == warp->target : &destination == aimed;
                if (chosen) {
                    list.AddLine(center, point, {AimColor.r, AimColor.g, AimColor.b, 0.5f}, 3.0f * scale);
                    list.AddCircleOutline(point, 24.0f * scale, AimColor, 4.0f * scale);
                }
                list.AddCircle(point, 11.0f * scale, chosen ? AimColor : DestinationColor);
            }
        }

        std::string GetDestinationText(Engine& engine) {
            const NavigationState* state = FindNavigation(engine);
            if (!state) {
                return "-";
            }
            if (FindActiveWarp(engine)) {
                return state->warpName;
            }
            const Warp::Destination* aimed = FindAimed(*state);
            return aimed ? Navigation::GetDestinationName(engine.GetScene(), *state, *aimed) : std::string("Aucune visée");
        }

        std::string GetDistanceText(Engine& engine) {
            const NavigationState* state = FindNavigation(engine);
            const Entity ship = FlightInfo::GetReadout().ship;
            const Scene& scene = engine.GetScene();
            if (!state || !scene.IsValid(ship)) {
                return "-";
            }
            if (const WarpDriveComponent* warp = FindActiveWarp(engine)) {
                return FormatDistance(Math::Length(Math::Delta(scene.GetWorldPosition(ship), warp->target)));
            }
            const Warp::Destination* aimed = FindAimed(*state);
            return aimed ? FormatDistance(Math::Length(Math::Delta(scene.GetWorldPosition(ship), aimed->position))) : std::string("-");
        }

        std::string GetStateText(Engine& engine) {
            const NavigationState* state = FindNavigation(engine);
            if (!state) {
                return "-";
            }
            if (const WarpDriveComponent* warp = FindActiveWarp(engine)) {
                return warp->stage == WarpStage::Charging
                           ? std::format("Warp : charge {:.0f} %", std::min(warp->charge / Warp::ChargeTime, 1.0f) * 100.0f)
                           : std::string("En warp");
            }
            return FindAimed(*state) ? "Destination visée" : "Viser avec le nez";
        }
    }

    void DrawHorizon(UI::DrawList& list, Math::Vector2f min, Math::Vector2f max, float scale, float pitch, float roll) {
        const Math::Vector2f center = (min + max) * 0.5f;
        const float perDegree = (max.y - min.y) / 60.0f; // 60° de haut en bas
        // Penché à droite, le pilote voit l'horizon tourner à gauche. L'écran a son y vers le bas.
        const Math::Vector2f across{std::cos(roll), -std::sin(roll)};
        const Math::Vector2f sky{-std::sin(roll), -std::cos(roll)};
        const float pitchDegrees = pitch / Radians;
        const Math::Vector2f horizon = center - sky * (pitchDegrees * perDegree);
        FillSide(list, min, max, horizon, sky, {0.02f, 0.16f, 0.42f, 1.0f});
        FillSide(list, min, max, horizon, sky * -1.0f, {0.16f, 0.07f, 0.025f, 1.0f});
        const float length = (max.x - min.x) + (max.y - min.y);
        list.AddLine(horizon - across * length, horizon + across * length, LineColor, 5.0f * scale);

        // Barreaux tous les 10°, ceux de la partie visible.
        std::array<char, 8> label;
        for (int degrees = -80; degrees <= 80; degrees += 10) {
            const float offset = static_cast<float>(degrees) - pitchDegrees;
            if (degrees == 0 || std::abs(offset) > 24.0f) {
                continue;
            }
            const Math::Vector2f middle = center + sky * (offset * perDegree);
            const float half = (degrees % 20 == 0 ? 130.0f : 80.0f) * scale;
            list.AddLine(middle - across * half, middle + across * half, LineColor, 3.5f * scale);
            const auto end = std::format_to_n(label.begin(), static_cast<std::ptrdiff_t>(label.size()), "{}", std::abs(degrees)).out;
            const std::string_view text(label.data(), static_cast<std::size_t>(end - label.begin()));
            AddCenteredText(list, middle + across * (half + 40.0f * scale), text, 34.0f * scale, LineColor);
        }

        // Maquette du vaisseau, fixe : deux ailes et le nez.
        const float wing = 230.0f * scale;
        const float gap = 70.0f * scale;
        const float width = 8.0f * scale;
        list.AddLine(center - Math::Vector2f{wing, 0.0f}, center - Math::Vector2f{gap, 0.0f}, AimColor, width);
        list.AddLine(center + Math::Vector2f{gap, 0.0f}, center + Math::Vector2f{wing, 0.0f}, AimColor, width);
        list.AddLine(center - Math::Vector2f{gap, 0.0f}, center + Math::Vector2f{0.0f, gap * 0.5f}, AimColor, width);
        list.AddLine(center + Math::Vector2f{0.0f, gap * 0.5f}, center + Math::Vector2f{gap, 0.0f}, AimColor, width);
    }

    void RegisterCockpitScreens(Engine& engine) {
        engine.BindInterfaceDrawing(HorizonDrawing, PaintHorizon);
        engine.BindInterfaceDrawing(MapDrawing, [&engine](UI::DrawList& list, Math::Vector2f min, Math::Vector2f max, float scale) {
            PaintMap(engine, list, min, max, scale);
        });
        engine.BindInterfaceText(DestinationValue, [&engine] { return GetDestinationText(engine); });
        engine.BindInterfaceText(DistanceValue, [&engine] { return GetDistanceText(engine); });
        engine.BindInterfaceText(StateValue, [&engine] { return GetStateText(engine); });
    }

    void UnregisterCockpitScreens(Engine& engine) {
        for (const char* name : {HorizonDrawing, MapDrawing, DestinationValue, DistanceValue, StateValue}) {
            engine.UnbindInterfaceValue(name);
        }
    }
}
