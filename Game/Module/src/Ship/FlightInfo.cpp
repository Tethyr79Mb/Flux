#include "Ship/FlightInfo.hpp"

#include "Ship/LandingGear.hpp"
#include "Combat/Weapons.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Graphics/Camera.hpp>
#include <Flux/Input/InputActions.hpp>
#include <Flux/Platform/Window.hpp>
#include <Flux/Platform/Input.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/Scene/Components/Ship.hpp>
#include <Flux/Scene/Picking.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/Scene/Seats.hpp>
#include <Flux/Scene/Ships.hpp>
#include <Flux/UI/DrawList.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>
#include <string>
#include <string_view>
#include <vector>

namespace Game {
    namespace {
        using namespace Flux;

        constexpr const char* HudSystem = "Infos de vol : affichage";
        constexpr const char* ResetSystem = "Infos de vol : oubli";
        constexpr double MessageSeconds = 3.0;

        struct Extra
        {
            std::string source;
            std::string text; // garde sa capacité d'une image à l'autre : pas d'allocation
        };

        // Vitesse réellement parcourue par le vaisseau piloté : sa position à l'image d'avant et la vitesse mesurée,
        // lissée.
        Entity g_ship = NullEntity;
        Math::WorldPosition g_position;
        Math::Vector3d g_velocity;
        std::string g_message;
        double g_messageSeconds = 0.0;
        std::vector<Extra> g_extras;
        std::string g_text; // texte affiché, gardé d'une image à l'autre

        // Lues par les interfaces (écrans du cockpit) : valeurs liées « Vol : … ».
        FlightInfo::Readout g_readout;
        constexpr const char* SpeedValue = "Vol : vitesse";
        constexpr const char* AltitudeValue = "Vol : altitude";
        constexpr const char* VerticalValue = "Vol : vitesse verticale";
        constexpr const char* AirValue = "Vol : air";
        constexpr const char* ModeValue = "Vol : mode";
        constexpr const char* TravelValue = "Vol : voyage (0 à 1)";
        constexpr const char* HeadingValue = "Vol : cap";
        constexpr const char* ThrottleText = "Vol : poussée";
        constexpr const char* ThrottleValue = "Vol : poussée (0 à 1)";
        constexpr const char* AirLevelValue = "Vol : air (0 à 1)";
        constexpr const char* HullText = "Vol : coque";
        constexpr const char* GearText = "Vol : train";
        constexpr const char* HullValue = "Vol : coque (0 à 1)";

        // Nombre à la française, en m ou km selon sa taille.
        void AppendDistance(std::string& text, double meters, std::string_view unit) {
            const std::size_t start = text.size();
            if (std::abs(meters) >= 10000.0) {
                std::format_to(std::back_inserter(text), "{:.1f} k{}", meters / 1000.0, unit);
            } else {
                std::format_to(std::back_inserter(text), "{:.0f} {}", meters, unit);
            }
            std::ranges::replace(text.begin() + static_cast<std::ptrdiff_t>(start), text.end(), '.', ',');
        }

        // Anneau du HUD autour du réticule (proposition C choisie par Bruno le 2026-12-07) : vitesse sur l'arc de
        // gauche, altitude (ou mode voyage dans l'espace) sur celui de droite, cap au-dessus ; horizon, vecteur vitesse
        // et aide d'atterrissage posés dans le monde. Tailles en part de la hauteur de la vue.
        // Tailles en fraction de la hauteur de la vue, à Taille du HUD 100 % (HudView::scale). Bruno (2026-12-10) :
        // l'anneau de 0,22 prenait trop de place au centre.
        constexpr float RingRadius = 0.15f;
        constexpr float ArcWidth = 0.005f;
        constexpr float ValueSize = 0.024f;
        constexpr float LabelSize = 0.014f;
        constexpr float StickReach = 0.12f; // bord du cercle du manche, à fond
        constexpr Math::LinearColor HudColor{0.75f, 0.91f, 1.0f, 0.95f};
        constexpr Math::LinearColor TrackColor{0.75f, 0.91f, 1.0f, 0.18f};
        constexpr Math::LinearColor WarningColor{1.0f, 0.71f, 0.28f, 1.0f};
        constexpr Math::LinearColor DangerColor{1.0f, 0.35f, 0.3f, 1.0f};
        constexpr Math::LinearColor ShadowColor{0.0f, 0.0f, 0.0f, 0.6f};
        constexpr double LowAltitude = 100.0;   // m : altitude en orange en dessous
        constexpr double LandingAltitude = 150.0; // m : aide d'atterrissage en dessous
        constexpr double AltitudeDecades = 5.0; // arc d'altitude : de 1 m à 100 km, en échelle logarithmique
        constexpr float Degrees = 180.0f / std::numbers::pi_v<float>;
        constexpr const char* HideHudAction = "Masquer le HUD";

        bool g_hidden = false;
        std::string g_label; // texte du HUD en cours de dessin, gardé d'une image à l'autre

        float ToRadians(float degrees) {
            return degrees / Degrees;
        }

        // Texte avec une ombre portée : lisible sur un ciel clair comme dans l'espace. align : 0 à gauche de at, 1 à droite.
        void AddHudText(UI::DrawList& list, Math::Vector2f at, std::string_view text, float size, Math::LinearColor color, float align = 0.0f) {
            if (align != 0.0f) {
                at.x -= list.MeasureText(text, size).x * align;
            }
            list.AddText(at + Math::Vector2f{1.0f, 1.0f}, text, size, {ShadowColor.r, ShadowColor.g, ShadowColor.b, ShadowColor.a * color.a});
            list.AddText(at, text, size, color);
        }

        void AddTick(UI::DrawList& list, Math::Vector2f center, float radius, float angle, float length, Math::LinearColor color, float thickness) {
            const Math::Vector2f direction{std::cos(angle), std::sin(angle)};
            list.AddLine(center + direction * (radius - length), center + direction * (radius + length), color, thickness);
        }

        // Ligne de l'écran qui passe par la projection de direction, dans le sens de side (deux directions du monde,
        // relatives à la caméra) : horizon et barreaux d'assiette. Dessinée de part et d'autre de l'anneau.
        void AddWorldLine(UI::DrawList& list, const ScreenProjection& projection, Math::Vector2f center, float from, float to,
                          const Math::Vector3d& direction, const Math::Vector3d& side, Math::LinearColor color, float thickness) {
            const auto a = projection.ToScreen(direction * 1000.0);
            const auto b = projection.ToScreen((direction + side * 0.05) * 1000.0);
            if (!a || !b) {
                return;
            }
            Math::Vector2f along = *b - *a;
            const float length = std::sqrt(along.x * along.x + along.y * along.y);
            if (length < 1.0e-3f) {
                return;
            }
            along = along * (1.0f / length);
            // Point de la ligne le plus proche du centre de l'écran.
            const Math::Vector2f toCenter = center - *a;
            const Math::Vector2f middle = *a + along * (toCenter.x * along.x + toCenter.y * along.y);
            list.AddLine(middle - along * to, middle - along * from, color, thickness);
            list.AddLine(middle + along * from, middle + along * to, color, thickness);
        }

        void DrawRing(Engine& engine, Scene& scene, Entity ship, const ShipComponent& component, const FlightState& flight) {
            const HudView view = engine.GetHudView();
            const float height = view.GetSize().y * view.scale;
            const Math::Vector2f center = view.GetCenter();
            const float radius = RingRadius * height;
            const float width = std::max(2.0f, ArcWidth * height);
            const float valueSize = ValueSize * height;
            const float labelSize = LabelSize * height;
            const float margin = 0.025f * height;
            UI::DrawList& list = engine.GetRenderer().GetOverlay();
            const Camera& camera = engine.GetCamera();
            const ScreenProjection projection(camera, view.min, view.max);

            // Vitesse : arc de gauche, de bas en haut (130° à 230°), à l'échelle du boost ou du mode voyage.
            const double speed = Math::Length(g_velocity);
            const float scale = component.maxSpeed * std::max(component.boost, 1.0f + (component.travelFactor - 1.0f) * component.travelLevel);
            const float speedFrom = ToRadians(130.0f);
            const float speedSpan = ToRadians(100.0f);
            list.AddArc(center, radius, speedFrom, speedFrom + speedSpan, TrackColor, width);
            if (scale > 0.0f) {
                const float fill = std::clamp(static_cast<float>(speed) / scale, 0.0f, 1.0f);
                list.AddArc(center, radius, speedFrom, speedFrom + speedSpan * fill, HudColor, width);
                if (component.cruiseSpeed > 0.0f) {
                    AddTick(list, center, radius, speedFrom + speedSpan * std::min(component.cruiseSpeed / scale, 1.0f), width * 2.0f,
                            WarningColor, 2.0f);
                }
            }
            const float leftX = center.x - radius - margin;
            AddHudText(list, {leftX, center.y - valueSize * 0.5f - labelSize * 1.3f}, "VITESSE", labelSize, {HudColor.r, HudColor.g, HudColor.b, 0.6f}, 1.0f);
            g_label.clear();
            AppendDistance(g_label, speed, "m/s");
            AddHudText(list, {leftX, center.y - valueSize * 0.5f}, g_label, valueSize, HudColor, 1.0f);
            if (component.travelLevel > 0.0f) {
                g_label.clear();
                std::format_to(std::back_inserter(g_label), "voyage {:.0f} %", component.travelLevel * 100.0f);
                AddHudText(list, {leftX, center.y + valueSize * 0.6f}, g_label, labelSize, HudColor, 1.0f);
            }

            // Arc de droite, de bas en haut (50° à -50°) : l'altitude près d'une planète, le mode voyage ailleurs.
            const float rightFrom = ToRadians(50.0f);
            const float rightSpan = ToRadians(-100.0f);
            const float rightX = center.x + radius + margin;
            if (flight.nearPlanet) {
                const Math::LinearColor color = flight.altitude < LowAltitude ? WarningColor : HudColor;
                list.AddArc(center, radius, rightFrom, rightFrom + rightSpan, TrackColor, width);
                const float fill = static_cast<float>(std::clamp(std::log10(std::max(flight.altitude, 1.0)) / AltitudeDecades, 0.0, 1.0));
                list.AddArc(center, radius, rightFrom, rightFrom + rightSpan * fill, color, width);
                for (int decade = 1; decade < 5; ++decade) { // 10 m, 100 m, 1 km, 10 km
                    AddTick(list, center, radius, rightFrom + rightSpan * static_cast<float>(decade / AltitudeDecades), width,
                            {HudColor.r, HudColor.g, HudColor.b, 0.5f}, 1.5f);
                }
                AddHudText(list, {rightX, center.y - valueSize * 0.5f - labelSize * 1.3f}, "ALTITUDE SOL", labelSize, {HudColor.r, HudColor.g, HudColor.b, 0.6f});
                g_label.clear();
                AppendDistance(g_label, flight.altitude, "m");
                AddHudText(list, {rightX, center.y - valueSize * 0.5f}, g_label, valueSize, color);
                // Vitesse verticale, puis l'air et la pente du sol.
                // (flèche dessinée : la police n'a que le Latin-1).
                const double vertical = Math::Dot(g_velocity, flight.up);
                const float lineY = center.y + valueSize * 0.6f;
                const float arrow = labelSize * 0.32f;
                const Math::Vector2f tip{rightX + arrow, lineY + labelSize * (vertical < 0.0 ? 0.85f : 0.2f)};
                const float back = vertical < 0.0 ? -arrow * 1.4f : arrow * 1.4f;
                list.AddTriangle(tip, {tip.x - arrow, tip.y + back}, {tip.x + arrow, tip.y + back}, HudColor);
                g_label.clear();
                AppendDistance(g_label, std::abs(vertical), "m/s");
                if (flight.air > 0.001f) {
                    std::format_to(std::back_inserter(g_label), "   air {:.0f} %", flight.air * 100.0f);
                }
                AddHudText(list, {rightX + arrow * 3.0f, lineY}, g_label, labelSize, HudColor);
            } else if (component.travel || component.travelLevel > 0.0f) {
                list.AddArc(center, radius, rightFrom, rightFrom + rightSpan, TrackColor, width);
                list.AddArc(center, radius, rightFrom, rightFrom + rightSpan * std::clamp(component.travelLevel, 0.0f, 1.0f), HudColor, width);
                AddHudText(list, {rightX, center.y - valueSize * 0.5f - labelSize * 1.3f}, "MODE VOYAGE", labelSize, {HudColor.r, HudColor.g, HudColor.b, 0.6f});
                g_label.clear();
                std::format_to(std::back_inserter(g_label), "{:.0f} %", component.travelLevel * 100.0f);
                AddHudText(list, {rightX, center.y - valueSize * 0.5f}, g_label, valueSize, HudColor);
            }

            // Vecteur vitesse : où le vaisseau va vraiment (il glisse, l'inertie le porte), pas où pointe son nez.
            if (speed > 1.0) {
                if (const auto point = projection.ToScreen(g_velocity * (1000.0 / speed))) {
                    const float r = 0.012f * height;
                    list.AddCircleOutline(*point, r, HudColor, 1.6f);
                    list.AddLine(*point - Math::Vector2f{r * 2.4f, 0.0f}, *point - Math::Vector2f{r, 0.0f}, HudColor, 1.6f);
                    list.AddLine(*point + Math::Vector2f{r, 0.0f}, *point + Math::Vector2f{r * 2.4f, 0.0f}, HudColor, 1.6f);
                    list.AddLine(*point - Math::Vector2f{0.0f, r}, *point - Math::Vector2f{0.0f, r * 2.0f}, HudColor, 1.6f);
                }
            }
            if (!flight.nearPlanet) {
                return;
            }

            // Horizon du lieu (plan perpendiculaire à la verticale) et barreaux à ±10°, de part et d'autre de l'anneau.
            const Math::Vector3d forward(camera.GetForward());
            Math::Vector3d level = forward - flight.up * Math::Dot(forward, flight.up);
            if (Math::Length(level) > 1.0e-3) {
                level = Math::Normalize(level);
                const Math::Vector3d side = Math::Cross(level, flight.up);
                const Math::LinearColor lineColor{HudColor.r, HudColor.g, HudColor.b, 0.75f};
                AddWorldLine(list, projection, center, radius * 1.27f, radius * 2.2f, level, side, lineColor, 1.6f);
                const double tilt = ToRadians(10.0f);
                for (const double sign : {1.0, -1.0}) {
                    const Math::Vector3d rung = level * std::cos(tilt) + flight.up * (sign * std::sin(tilt));
                    AddWorldLine(list, projection, center, radius * 1.5f, radius * 1.95f, rung, side,
                                 {lineColor.r, lineColor.g, lineColor.b, sign > 0.0 ? 0.6f : 0.4f}, 1.4f);
                }
            }

            // Cap au-dessus de l'anneau : direction du nez du vaisseau, comptée depuis le nord vers l'est.
            const Math::Quaternionf rotation = scene.GetWorldRotation(ship);
            const Math::Vector3d nose(rotation.Rotate(Math::Vector3f{0.0f, 0.0f, -1.0f}));
            if (g_readout.heading >= 0) {
                g_label.clear();
                std::format_to(std::back_inserter(g_label), "{:03d}°", g_readout.heading);
                const float top = center.y - radius - width;
                const float mark = labelSize * 0.45f;
                list.AddTriangle({center.x - mark * 0.55f, top - mark}, {center.x + mark * 0.55f, top - mark}, {center.x, top - 1.0f}, HudColor);
                AddHudText(list, {center.x, top - mark * 1.2f - labelSize * 1.2f}, g_label, labelSize * 1.15f, HudColor, 0.5f);
            }

            // Aide à l'atterrissage : pente du sol en clair sous l'altitude, et des coins posés sur le sol sous le vaisseau.
            if (flight.altitude >= LandingAltitude) {
                return;
            }
            const float slope = static_cast<float>(std::acos(std::clamp(Math::Dot(flight.groundNormal, flight.up), -1.0, 1.0))) * Degrees;
            const Math::LinearColor slopeColor = slope <= 10.0f ? HudColor : slope <= 20.0f ? WarningColor : DangerColor;
            g_label.clear();
            std::format_to(std::back_inserter(g_label), "pente {:.0f}°{}", slope, component.grounded ? " · posé" : "");
            AddHudText(list, {rightX, center.y + valueSize * 0.6f + labelSize * 1.4f}, g_label, labelSize, slopeColor);
            const Math::Vector3d ground = Math::Delta(camera.position, scene.GetWorldPosition(ship)) - flight.up * flight.altitude;
            Math::Vector3d ahead = nose - flight.up * Math::Dot(nose, flight.up);
            if (Math::Length(ahead) < 1.0e-3) {
                return;
            }
            ahead = Math::Normalize(ahead) * 8.0;
            const Math::Vector3d across = Math::Cross(Math::Normalize(ahead), flight.up) * 8.0;
            for (const double a : {1.0, -1.0}) {
                for (const double b : {1.0, -1.0}) {
                    const Math::Vector3d corner = ground + ahead * a + across * b;
                    Math::Vector2f tip;
                    Math::Vector2f end;
                    if (projection.ProjectSegment(corner, corner - ahead * (a * 0.35), tip, end)) {
                        list.AddLine(tip, end, slopeColor, 2.0f);
                    }
                    if (projection.ProjectSegment(corner, corner - across * (b * 0.35), tip, end)) {
                        list.AddLine(tip, end, slopeColor, 2.0f);
                    }
                }
            }
        }

        // Assiette, roulis et cap du vaisseau par rapport au lieu, près d'une planète.
        void MeasureAttitude(FlightInfo::Readout& readout, const Math::Quaternionf& rotation, const FlightState& flight) {
            const Math::Vector3d nose(rotation.Rotate(Math::Vector3f{0.0f, 0.0f, -1.0f}));
            const Math::Vector3d right(rotation.Rotate(Math::Vector3f{1.0f, 0.0f, 0.0f}));
            const Math::Vector3d top(rotation.Rotate(Math::Vector3f{0.0f, 1.0f, 0.0f}));
            readout.pitch = static_cast<float>(std::asin(std::clamp(Math::Dot(nose, flight.up), -1.0, 1.0)));
            readout.roll = static_cast<float>(std::atan2(-Math::Dot(right, flight.up), Math::Dot(top, flight.up)));
            const Math::Vector3d east = Math::Cross(flight.north, flight.up);
            const double northward = Math::Dot(nose, flight.north);
            const double eastward = Math::Dot(nose, east);
            if (Math::Length(flight.north) > 0.0 && northward * northward + eastward * eastward > 1.0e-4) {
                readout.heading = (static_cast<int>(std::lround(std::atan2(eastward, northward) * Degrees)) + 360) % 360;
            }
        }

        void Draw(Engine& engine, double deltaSeconds) {
            if (engine.WasActionPressed(HideHudAction)) {
                g_hidden = !g_hidden;
            }
            Scene& scene = engine.GetScene();
            const Entity seat = Seats::GetPilotSeat(scene, engine.GetPlayer());
            const Entity ship = seat != NullEntity ? scene.GetShip(seat) : NullEntity;
            if (ship == NullEntity) {
                g_ship = NullEntity; // remesurée en reprenant les commandes
                g_readout = {};
                return;
            }
            const ShipComponent& component = scene.Get<ShipComponent>(ship);
            // Vitesse mesurée sur son déplacement, pas celle que visent ses propulseurs : contre le sol ou un mur, il
            // pousse sans avancer. Lissée sur un quart de seconde ; figée en pause.
            const Math::WorldPosition position = scene.GetWorldPosition(ship);
            if (g_ship != ship) {
                g_ship = ship;
                g_velocity = Math::Vector3d(Ships::GetWorldVelocity(scene, ship));
            } else if (deltaSeconds > 0.0) {
                const Math::Vector3d measured = Math::Delta(g_position, position) / deltaSeconds;
                g_velocity = g_velocity + (measured - g_velocity) * std::min(1.0, deltaSeconds / 0.25);
            }
            g_position = position;
            const FlightState flight = engine.GetFlightState(ship);
            g_readout = {.piloting = true, .nearPlanet = flight.nearPlanet, .speed = Math::Length(g_velocity),
                         .altitude = flight.altitude, .vertical = flight.nearPlanet ? Math::Dot(g_velocity, flight.up) : 0.0,
                         .air = flight.air, .travel = component.travelLevel, .throttle = component.throttle, .ship = ship};
            if (const auto* health = scene.TryGet<HealthComponent>(ship); health && GetMaxHealth(*health) > 0.0f) {
                g_readout.hull = std::clamp(health->health / GetMaxHealth(*health), 0.0f, 1.0f);
            }
            if (const LandingGearComponent* gear = LandingGear::Find(scene, ship)) {
                g_readout.gear = std::max(gear->progress, 0.0f);
            }
            if (flight.nearPlanet) {
                MeasureAttitude(g_readout, scene.GetWorldRotation(ship), flight);
            }
            if (!g_hidden) {
                DrawRing(engine, scene, ship, component, flight);
            }

            // En bas : les messages brefs et les lignes des autres systèmes du jeu (mission, armes...).
            g_text.clear();
            if (g_messageSeconds > 0.0) {
                g_messageSeconds -= deltaSeconds;
                g_text += g_message;
            }
            for (const Extra& extra : g_extras) {
                if (!extra.text.empty()) {
                    if (!g_text.empty()) {
                        g_text += "\n";
                    }
                    g_text += extra.text;
                }
            }
            const HudView view = engine.GetHudView(); // la vue de la scène dans l'éditeur, sinon la fenêtre
            const Math::Vector2f screen = view.GetSize();
            UI::DrawList& list = engine.GetRenderer().GetOverlay();
            if (!g_text.empty()) {
                const float textSize = 20.0f;
                const Math::Vector2f extent = list.MeasureText(g_text, textSize);
                const Math::Vector2f topLeft{view.GetCenter().x - extent.x * 0.5f, view.max.y - extent.y - 40.0f};
                list.AddRoundedRect(topLeft - Math::Vector2f{14.0f, 10.0f}, topLeft + extent + Math::Vector2f{14.0f, 10.0f},
                                    {0.0f, 0.0f, 0.0f, 0.45f}, 8.0f);
                list.AddText(topLeft, g_text, textSize, {0.85f, 0.95f, 1.0f, 1.0f});
            }

            // Manche de la souris : un petit cercle au centre (zone morte), le pointeur et un trait qui l'y relie. Plus le
            // pointeur est loin, plus le vaisseau tourne vite ; ramené au centre, il cesse de tourner. Gardé HUD masqué :
            // il faut le voir pour piloter.
            const Math::Vector2f center = view.GetCenter();
            const float reach = StickReach * screen.y * view.scale;
            constexpr Math::LinearColor StickColor{0.85f, 0.95f, 1.0f, 0.55f};
            list.AddCircleOutline(center, 0.06f * reach, StickColor, 1.5f);
            const Math::Vector2f pointer = engine.GetSteerPointer();
            if (std::abs(pointer.x) + std::abs(pointer.y) > 0.0f) {
                const Math::Vector2f tip = center + pointer * reach;
                list.AddLine(center, tip, {StickColor.r, StickColor.g, StickColor.b, 0.3f}, 1.5f);
                list.AddCircle(tip, 3.5f, StickColor);
            }
        }

        // Texte d'une mesure, ou un tiret quand personne ne pilote (ou loin d'une planète pour l'altitude).
        std::string Distance(double meters, std::string_view unit, bool shown) {
            std::string text;
            if (shown) {
                AppendDistance(text, meters, unit);
            } else {
                text = "-";
            }
            return text;
        }

        void BindReadouts(Engine& engine) {
            engine.BindInterfaceText(SpeedValue, [] { return Distance(g_readout.speed, "m/s", g_readout.piloting); });
            engine.BindInterfaceText(AltitudeValue, [] {
                return Distance(g_readout.altitude, "m", g_readout.piloting && g_readout.nearPlanet);
            });
            engine.BindInterfaceText(VerticalValue, [] {
                std::string text = Distance(g_readout.vertical, "m/s", g_readout.piloting && g_readout.nearPlanet);
                if (g_readout.piloting && g_readout.nearPlanet && g_readout.vertical >= 0.5) {
                    text.insert(0, "+");
                }
                return text;
            });
            engine.BindInterfaceText(AirValue, [] {
                return g_readout.piloting ? std::format("{:.0f} %", g_readout.air * 100.0f) : std::string("-");
            });
            engine.BindInterfaceText(ModeValue, [] {
                if (!g_readout.piloting) {
                    return std::string("Aux commandes : personne");
                }
                if (g_readout.travel > 0.0f) {
                    return std::format("Voyage {:.0f} %", g_readout.travel * 100.0f);
                }
                if (g_readout.air > 0.001f) {
                    return std::string("Vol atmosphérique");
                }
                return std::string(g_readout.nearPlanet ? "Orbite basse" : "Espace");
            });
            engine.BindInterfaceValue(TravelValue, [] { return static_cast<double>(g_readout.travel); });
            engine.BindInterfaceText(HeadingValue, [] {
                return g_readout.heading >= 0 ? std::format("{:03d}°", g_readout.heading) : std::string("-");
            });
            engine.BindInterfaceText(ThrottleText, [] {
                return g_readout.piloting ? std::format("{:.0f} %", g_readout.throttle * 100.0f) : std::string("-");
            });
            engine.BindInterfaceValue(ThrottleValue, [] { return static_cast<double>(g_readout.throttle); });
            engine.BindInterfaceValue(AirLevelValue, [] { return static_cast<double>(g_readout.air); });
            engine.BindInterfaceText(HullText, [] {
                return g_readout.piloting ? std::format("{:.0f} %", g_readout.hull * 100.0f) : std::string("-");
            });
            engine.BindInterfaceText(GearText, [] {
                return std::string(!g_readout.piloting || g_readout.gear < 0.0f ? "-"
                                   : g_readout.gear == 0.0f                     ? "Sorti"
                                   : g_readout.gear == 1.0f                     ? "Rentré"
                                                                                : "En mouvement");
            });
            engine.BindInterfaceValue(HullValue, [] { return static_cast<double>(g_readout.hull); });
        }

        void Reset(Engine&, double) {
            g_readout = {};
            g_ship = NullEntity;
            g_messageSeconds = 0.0;
            g_extras.clear();
        }
    }

    const FlightInfo::Readout& FlightInfo::GetReadout() {
        return g_readout;
    }

    void FlightInfo::SetExtra(std::string_view source, std::string_view text) {
        const auto found = std::ranges::find(g_extras, source, &Extra::source);
        if (found != g_extras.end()) {
            found->text.assign(text);
        } else if (!text.empty()) {
            g_extras.push_back({std::string(source), std::string(text)});
        }
    }

    void FlightInfo::ShowMessage(std::string message) {
        g_message = std::move(message);
        g_messageSeconds = MessageSeconds;
    }

    void RegisterFlightInfo(Engine& engine) {
        engine.GetInputActions().Add(HideHudAction, "Vaisseau", Key::K);
        engine.AddGameSystem(Engine::GameStage::Hud, HudSystem, Draw);
        engine.AddGameSystem(Engine::GameStage::Reset, ResetSystem, Reset);
        BindReadouts(engine);
    }

    void UnregisterFlightInfo(Engine& engine) {
        engine.RemoveGameSystem(HudSystem);
        engine.RemoveGameSystem(ResetSystem);
        engine.GetInputActions().Remove(HideHudAction);
        for (const char* name : {SpeedValue, AltitudeValue, VerticalValue, AirValue, ModeValue, TravelValue, HeadingValue, ThrottleText,
                                 ThrottleValue, AirLevelValue, HullText, HullValue, GearText}) {
            engine.UnbindInterfaceValue(name);
        }
        Reset(engine, 0.0);
    }
}
