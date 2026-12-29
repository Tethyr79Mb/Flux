#include "Missions/MapPicture.hpp"

#include "HoloStyle.hpp"
#include "Missions/PlanetHologram.hpp"

#include <Flux/UI/Context.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <numbers>
#include <string_view>

namespace Game {
    using namespace Flux;
    using Math::Vector2f;
    using C = Math::LinearColor;

    namespace {
        constexpr float Pi = std::numbers::pi_v<float>;
        constexpr float LabelSize = 16.0f;
        constexpr float TinySize = 12.0f;

        C Fade(C color, float alpha) {
            color.a *= alpha;
            return color;
        }
        float Length(Vector2f v) { return std::hypot(v.x, v.y); }
        // Hasard fixe entre 0 et 1 : les mêmes étoiles à chaque image.
        float Noise(std::uint32_t n) {
            n = (n ^ 61u) ^ (n >> 16u);
            n *= 9u;
            n ^= n >> 4u;
            n *= 0x27d4eb2du;
            n ^= n >> 15u;
            return static_cast<float>(n & 0xffffu) / 65535.0f;
        }

        struct Painter
        {
            UI::DrawList& list;
            const UI::Rect& area;
            const UI::Style& style;
            const MapPicture& picture;
            float seconds;
            C line;             // traits de l'hologramme
            Vector2f center{};  // de la planète, en pixels
            float scale = 1.0f; // pixels par mètre

            Vector2f ToMap(Vector2f meters) const { return {center.x + meters.x * scale, center.y - meters.y * scale}; }

            // Tout tient dans la carte, étiquettes comprises ; le joueur, trop loin, reste au bord.
            void Fit() {
                const float radius = picture.planetRadius;
                Vector2f low{-radius, -radius};
                Vector2f high{radius, radius};
                const auto include = [&](Vector2f p) {
                    low = {std::min(low.x, p.x), std::min(low.y, p.y)};
                    high = {std::max(high.x, p.x), std::max(high.y, p.y)};
                };
                include(picture.station);
                for (const MapMark& mark : picture.marks) {
                    include(mark.position);
                }
                const Vector2f size = area.GetSize();
                const Vector2f inner{size.x - 190.0f, size.y - 110.0f};
                scale = std::min(inner.x / std::max(high.x - low.x, 1000.0f), inner.y / std::max(high.y - low.y, 1000.0f));
                const Vector2f middle = (low + high) * 0.5f;
                // À gauche du milieu : la station, le but et leurs étiquettes sont à droite.
                center = (area.min + area.max) * 0.5f + Vector2f{-middle.x * scale - 34.0f, middle.y * scale};
            }

            void DrawBackground() const {
                list.AddRoundedRect(area.min, area.max, C::FromSrgb8(4, 15, 20), C::FromSrgb8(8, 31, 39), 0.0f);
                constexpr float Cell = 48.0f;
                for (float x = area.min.x + Cell; x < area.max.x; x += Cell) {
                    list.AddRect({x, area.min.y}, {x + 1.0f, area.max.y}, Fade(line, 0.045f));
                }
                for (float y = area.min.y + Cell; y < area.max.y; y += Cell) {
                    list.AddRect({area.min.x, y}, {area.max.x, y + 1.0f}, Fade(line, 0.045f));
                }
                const Vector2f size = area.GetSize();
                for (std::uint32_t i = 0; i < 90; ++i) {
                    const Vector2f at = area.min + Vector2f{Noise(i * 3 + 1) * size.x, Noise(i * 3 + 2) * size.y};
                    const float side = 1.0f + Noise(i * 3 + 3);
                    list.AddRect(at, at + Vector2f{side, side}, Fade(line, 0.15f + 0.45f * Noise(i * 7 + 5)));
                }
            }

            // Orbite de la station, vue en biais, et ses poussières : la moitié du fond avant la planète, l'autre après.
            void DrawOrbit(bool front) const {
                const Vector2f reach = ToMap(picture.station) - center;
                const float distance = Length(reach);
                if (picture.planetRadius <= 0.0f || distance < 8.0f) {
                    return;
                }
                const Vector2f along = reach * (1.0f / distance);
                const Vector2f across = along.x >= 0.0f ? Vector2f{-along.y, along.x} : Vector2f{along.y, -along.x}; // vers le bas
                const auto point = [&](float angle, float size) {
                    return center + along * (std::cos(angle) * distance * size) + across * (std::sin(angle) * distance * size * 0.3f);
                };
                const float from = front ? 0.0f : Pi;
                const float strength = front ? 1.0f : 0.5f;
                constexpr int Segments = 48;
                for (int i = 0; i < Segments; ++i) {
                    const float a = from + Pi * static_cast<float>(i) / Segments;
                    const float b = from + Pi * static_cast<float>(i + 1) / Segments;
                    list.AddLine(point(a, 1.0f), point(b, 1.0f), Fade(line, 0.5f * strength), 1.2f);
                    if (i % 2 == 0) {
                        list.AddLine(point(a, 0.86f), point(b, 0.86f), Fade(line, 0.28f * strength), 1.0f);
                    }
                }
                for (std::uint32_t i = 0; i < 150; ++i) {
                    const float angle = 2.0f * Pi * Noise(i * 5 + 11) + seconds * 0.02f;
                    if ((std::sin(angle) >= 0.0f) != front) {
                        continue;
                    }
                    const float spread = Noise(i * 5 + 12) - 0.5f;
                    const Vector2f at = point(angle, 0.93f + 0.1f * spread);
                    const float side = 1.0f + 1.3f * Noise(i * 5 + 13);
                    list.AddRect(at, at + Vector2f{side, side}, Fade(line, (0.25f + 0.6f * Noise(i * 5 + 14)) * strength));
                }
            }

            void DrawPlanet() const {
                const float radius = picture.planetRadius * scale;
                if (radius < 1.0f) {
                    return;
                }
                if (picture.planetImage) {
                    const float half = 0.5f * radius / HologramDiscShare;
                    list.AddImage(center - Vector2f{half, half}, center + Vector2f{half, half}, picture.planetImage->id);
                    return;
                }
                list.AddCircle(center, radius, C::FromSrgb8(10, 44, 55));
                list.AddCircleOutline(center, radius, line, 1.5f);
                for (int i = 1; i < 6; ++i) { // méridiens et parallèles, le temps du calcul
                    const float y = radius * (static_cast<float>(i) / 3.0f - 1.0f);
                    const float half = std::sqrt(std::max(0.0f, radius * radius - y * y));
                    list.AddLine(center + Vector2f{-half, y}, center + Vector2f{half, y}, Fade(line, 0.35f));
                    list.AddLine(center + Vector2f{y, -half}, center + Vector2f{y, half}, Fade(line, 0.35f));
                }
            }

            // Trajet : une courbe pointillée qui s'écarte de la planète.
            void DrawRoute(Vector2f from, Vector2f to) const {
                const float distance = Length(to - from);
                if (distance < 24.0f) {
                    return;
                }
                const Vector2f middle = (from + to) * 0.5f;
                Vector2f away = picture.planetRadius > 0.0f ? middle - center : Vector2f{to.y - from.y, from.x - to.x};
                away = away * (1.0f / std::max(Length(away), 1.0f));
                const Vector2f bend = middle + away * (distance * 0.22f);
                const auto point = [&](float t) {
                    return from * ((1.0f - t) * (1.0f - t)) + bend * (2.0f * t * (1.0f - t)) + to * (t * t);
                };
                const int dashes = std::clamp(static_cast<int>(distance / 13.0f), 3, 60);
                const float step = 1.0f / static_cast<float>(dashes);
                const float slide = std::fmod(seconds * 0.7f, 1.0f); // les tirets avancent vers le but
                for (int i = -1; i < dashes; ++i) {
                    const float a = std::max(0.0f, (static_cast<float>(i) + slide) * step);
                    const float b = std::min(1.0f, (static_cast<float>(i) + slide + 0.6f) * step);
                    if (b > a) {
                        list.AddLine(point(a), point(b), HoloStyle::Amber(), 2.4f);
                    }
                }
            }

            void DrawPlayer(Vector2f at, Vector2f toward) const {
                Vector2f ahead = toward - at;
                ahead = Length(ahead) > 1.0f ? ahead * (1.0f / Length(ahead)) : Vector2f{0.0f, -1.0f};
                const Vector2f side{-ahead.y, ahead.x};
                const auto arrow = [&](float size, C color) {
                    const Vector2f tip = at + ahead * size;
                    const Vector2f notch = at - ahead * (size * 0.35f);
                    list.AddTriangle(tip, at - ahead * (size * 0.8f) + side * (size * 0.72f), notch, color);
                    list.AddTriangle(tip, notch, at - ahead * (size * 0.8f) - side * (size * 0.72f), color);
                };
                arrow(16.0f, C::FromSrgb8(3, 14, 18, 0.8f));
                arrow(12.0f, C::FromSrgb8(240, 252, 255));
            }

            void DrawBrackets(Vector2f at, float half, float arm, C color, float thickness) const {
                for (const float x : {-1.0f, 1.0f}) {
                    for (const float y : {-1.0f, 1.0f}) {
                        const Vector2f corner = at + Vector2f{x * half, y * half};
                        list.AddLine(corner, corner - Vector2f{x * arm, 0.0f}, color, thickness);
                        list.AddLine(corner, corner - Vector2f{0.0f, y * arm}, color, thickness);
                    }
                }
            }

            void DrawText(Vector2f at, std::string_view text, C color, float size = LabelSize) const {
                list.AddText(at + Vector2f{1.0f, 1.0f}, text, size, C{0.0f, 0.0f, 0.0f, 0.75f}); // lisible devant la planète
                list.AddText(at, text, size, color);
            }

            // Étiquette à droite, au bout d'un trait coudé ; sans la place, au-dessus (au-dessous tout en haut).
            void DrawLabel(Vector2f at, float gap, const MapMark& mark, C color) const {
                const float width = std::max(list.MeasureText(mark.label, LabelSize).x, list.MeasureText(mark.value, LabelSize).x);
                const Vector2f start = at + Vector2f{gap, -gap * 0.7f};
                const Vector2f elbow = start + Vector2f{10.0f, -10.0f};
                const Vector2f end = elbow + Vector2f{10.0f, 0.0f};
                Vector2f text = end + Vector2f{6.0f, -11.0f};
                if (text.x + width < area.max.x - 14.0f && text.y > area.min.y + 12.0f) {
                    list.AddLine(start, elbow, color, 1.2f);
                    list.AddLine(elbow, end, color, 1.2f);
                } else {
                    text.x = std::clamp(at.x - 0.5f * width, area.min.x + 14.0f, std::max(area.min.x + 14.0f, area.max.x - 14.0f - width));
                    text.y = at.y - gap - 46.0f > area.min.y + 12.0f ? at.y - gap - 46.0f : at.y + gap + 6.0f;
                }
                DrawText(text, mark.label, style.text);
                DrawText(text + Vector2f{0.0f, 20.0f}, mark.value, color);
            }

            void DrawMark(const MapMark& mark, bool goal) const {
                const Vector2f at = ToMap(mark.position);
                if (mark.enemy) {
                    constexpr float Side = 38.0f;
                    const C red = HoloStyle::Danger();
                    std::array<Vector2f, 6> corners;
                    for (std::size_t i = 0; i < corners.size(); ++i) {
                        const float angle = Pi / 6.0f + Pi / 3.0f * static_cast<float>(i);
                        corners[i] = at + Vector2f{std::cos(angle), std::sin(angle)} * Side;
                    }
                    for (std::size_t i = 0; i < corners.size(); ++i) {
                        const Vector2f next = corners[(i + 1) % corners.size()];
                        list.AddTriangle(at, corners[i], next, C::FromSrgb8(70, 14, 14, 0.75f));
                        list.AddLine(corners[i], next, red, 1.6f);
                    }
                    if (picture.enemyImage) {
                        const Vector2f half{33.0f, 33.0f};
                        list.AddImage(at - half, at + half, picture.enemyImage->id, C::FromSrgb8(255, 132, 118));
                    } else {
                        list.AddTriangle(at + Vector2f{0.0f, -13.0f}, at + Vector2f{13.0f, 11.0f}, at + Vector2f{0.0f, 5.0f}, red);
                        list.AddTriangle(at + Vector2f{0.0f, -13.0f}, at + Vector2f{0.0f, 5.0f}, at + Vector2f{-13.0f, 11.0f}, red);
                    }
                    DrawLabel(at, Side, mark, red);
                    return;
                }
                const C amber = goal ? HoloStyle::Amber() : line;
                const float half = 19.0f + 2.0f * std::sin(seconds * 2.5f);
                DrawBrackets(at, half, 9.0f, amber, 2.2f);
                list.AddCircleOutline(at, 10.0f, amber, 2.0f);
                list.AddCircle(at, 4.0f, amber);
                DrawLabel(at, 21.0f, mark, amber);
            }

            void DrawStation() const {
                const Vector2f at = ToMap(picture.station);
                constexpr float Half = 54.0f;
                if (picture.stationImage) {
                    list.AddImage(at - Vector2f{Half, Half}, at + Vector2f{Half, Half}, picture.stationImage->id, C::FromSrgb8(150, 236, 250));
                } else {
                    list.AddRoundedRectOutline(at - Vector2f{6.0f, 20.0f}, at + Vector2f{6.0f, 20.0f}, line, -4.0f, 1.5f);
                    list.AddCircleOutline(at, 13.0f, line, 1.5f);
                }
                const float width = list.MeasureText(picture.stationName, LabelSize).x;
                const float x = std::clamp(at.x - 0.5f * width, area.min.x + 12.0f, std::max(area.min.x + 12.0f, area.max.x - 12.0f - width));
                DrawText({x, std::min(at.y + Half + 2.0f, area.max.y - 26.0f)}, picture.stationName, style.text);
            }

            // Décor : textes et cadrans qui font l'écran de briefing, sans rien apprendre au joueur (choix de Bruno).
            void DrawInstruments() const {
                const C faint = Fade(line, 0.6f);
                const Vector2f corner = area.min + Vector2f{26.0f, 22.0f};
                if (picture.planetRadius > 0.0f) {
                    const float altitude = Length(picture.station) - picture.planetRadius;
                    list.AddText(corner, std::format("RELEVÉ ORBITAL · {}", picture.planetName), TinySize, faint);
                    list.AddText(corner + Vector2f{0.0f, 16.0f},
                                 std::format("RAYON {:.0f} KM · ORBITE {:.0f} KM", picture.planetRadius / 1000.0f, altitude / 1000.0f), TinySize, faint);
                } else {
                    list.AddText(corner, "RELEVÉ SPATIAL", TinySize, faint);
                }

                // Balayage, en haut à droite.
                const Vector2f radar{area.max.x - 56.0f, area.min.y + 54.0f};
                list.AddCircleOutline(radar, 30.0f, Fade(line, 0.5f));
                list.AddCircleOutline(radar, 17.0f, Fade(line, 0.35f));
                list.AddLine(radar - Vector2f{34.0f, 0.0f}, radar + Vector2f{34.0f, 0.0f}, Fade(line, 0.3f));
                list.AddLine(radar - Vector2f{0.0f, 34.0f}, radar + Vector2f{0.0f, 34.0f}, Fade(line, 0.3f));
                const float sweep = seconds * 1.1f;
                for (int i = 0; i < 9; ++i) {
                    const float angle = sweep - static_cast<float>(i) * 0.07f;
                    list.AddLine(radar, radar + Vector2f{std::cos(angle), std::sin(angle)} * 29.0f, Fade(line, 0.6f - 0.06f * static_cast<float>(i)), 1.4f);
                }
                list.AddText(radar + Vector2f{-37.0f, 38.0f}, "BALAYAGE 360°", 11.0f, faint);

                // Signal, en bas à gauche.
                const Vector2f chart{area.min.x + 26.0f, area.max.y - 30.0f};
                list.AddText(chart - Vector2f{0.0f, 62.0f}, "SIGNAL", 11.0f, faint);
                list.AddLine(chart - Vector2f{0.0f, 44.0f}, chart, Fade(line, 0.45f));
                list.AddLine(chart, chart + Vector2f{126.0f, 0.0f}, Fade(line, 0.45f));
                constexpr int Points = 14;
                const auto shift = static_cast<std::uint32_t>(seconds * 1.5f);
                const float part = seconds * 1.5f - static_cast<float>(shift);
                const auto sample = [&](int i) {
                    const float x = std::clamp((static_cast<float>(i) - part) * 9.7f, 0.0f, 126.0f);
                    return chart + Vector2f{x, -6.0f - 32.0f * Noise(shift + static_cast<std::uint32_t>(i))};
                };
                for (int i = 0; i < Points; ++i) {
                    list.AddLine(sample(i), sample(i + 1), Fade(line, 0.75f), 1.3f);
                }
                for (int i = 0; i <= 14; ++i) {
                    const float x = chart.x + 9.0f * static_cast<float>(i);
                    list.AddRect({x, chart.y + 4.0f}, {x + 1.0f, chart.y + 9.0f}, Fade(line, 0.4f));
                }

                // Règle graduée, à gauche.
                const float top = area.min.y + 76.0f;
                const float bottom = area.max.y - 112.0f;
                if (bottom > top) {
                    const float x = area.min.x + 14.0f;
                    list.AddRect({x, top}, {x + 1.0f, bottom}, Fade(line, 0.4f));
                    for (int i = 0; i <= 12; ++i) {
                        const float y = top + (bottom - top) * static_cast<float>(i) / 12.0f;
                        list.AddRect({x, y}, {x + (i % 3 == 0 ? 10.0f : 5.0f), y + 1.0f}, Fade(line, 0.5f));
                    }
                }
            }

            void DrawGlass() const {
                for (float y = area.min.y; y < area.max.y; y += 3.0f) { // lignes de balayage de l'écran
                    list.AddRect({area.min.x, y}, {area.max.x, y + 1.0f}, C{0.0f, 0.02f, 0.03f, 0.16f});
                }
                list.AddInnerShadow(area.min, area.max, C{0.0f, 0.0f, 0.0f, 0.55f}, 0.0f, 42.0f, 0.0f);
                list.AddRectOutline(area.min, area.max, Fade(line, 0.55f));
                const Vector2f half = area.GetSize() * 0.5f;
                const Vector2f middle = area.min + half;
                for (const float x : {-1.0f, 1.0f}) {
                    for (const float y : {-1.0f, 1.0f}) {
                        const Vector2f corner = middle + Vector2f{x * (half.x - 8.0f), y * (half.y - 8.0f)};
                        list.AddLine(corner, corner - Vector2f{x * 22.0f, 0.0f}, line, 2.0f);
                        list.AddLine(corner, corner - Vector2f{0.0f, y * 22.0f}, line, 2.0f);
                    }
                }
            }
        };
    }

    void DrawMissionMap(UI::DrawList& list, const UI::Rect& area, const UI::Style& style, const MapPicture& picture, double seconds) {
        // Le temps repart de zéro toutes les heures : trop grand, un float ferait saccader les animations.
        Painter painter{list, area, style, picture, static_cast<float>(std::fmod(seconds, 3600.0)), style.checkMark};
        painter.Fit();
        list.PushClipRect(area.min, area.max);
        painter.DrawBackground();
        painter.DrawInstruments();
        painter.DrawOrbit(false);
        painter.DrawPlanet();
        painter.DrawOrbit(true);
        painter.DrawStation();
        const Vector2f station = painter.ToMap(picture.station);
        Vector2f player = painter.ToMap(picture.player);
        player = {std::clamp(player.x, area.min.x + 26.0f, area.max.x - 26.0f), std::clamp(player.y, area.min.y + 26.0f, area.max.y - 26.0f)};
        const bool docked = Length(player - station) < 26.0f; // à bord ou tout près : l'image de la station suffit
        if (!picture.marks.empty()) {
            const Vector2f goal = painter.ToMap(picture.marks.front().position);
            painter.DrawRoute(docked ? station : player, goal);
            for (std::size_t i = picture.marks.size(); i-- > 0;) {
                painter.DrawMark(picture.marks[i], i == 0);
            }
            if (!docked) {
                painter.DrawPlayer(player, goal);
            }
        } else if (!docked) {
            painter.DrawPlayer(player, station);
        }
        painter.DrawGlass();
        list.PopClipRect();
    }
}
