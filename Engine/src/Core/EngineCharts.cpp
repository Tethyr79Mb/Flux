#include "Core/EngineCharts.hpp"

#include "Flux/UI/Context.hpp"
#include "Flux/UI/DrawList.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <optional>
#include <string>
#include <utility>

namespace Flux {
    namespace {
        using Math::LinearColor;
        using Math::Vector2f;

        constexpr std::array<double, 6> Scales{5.0, 10.0, 20.0, 40.0, 80.0, 160.0};
        constexpr std::array<int, 5> Rates{240, 120, 60, 30, 15}; // repères, en images par seconde

        double ScaleFor(double milliseconds) {
            const auto scale = std::ranges::lower_bound(Scales, milliseconds);
            return scale != Scales.end() ? *scale : Scales.back();
        }

        // Bleu et orange : distincts aussi pour un daltonien, et lisibles sur un thème sombre comme sur un clair.
        LinearColor CostColor(const UI::Style& style, CostKind kind) {
            const bool light = style.panelBackground.g > 0.3f;
            if (kind == CostKind::Cpu) {
                return light ? LinearColor::FromSrgb8(37, 125, 224) : LinearColor::FromSrgb8(51, 140, 237);
            }
            return light ? LinearColor::FromSrgb8(244, 114, 48) : LinearColor::FromSrgb8(231, 102, 36);
        }

        LinearColor WithAlpha(LinearColor color, float alpha) {
            color.a = alpha;
            return color;
        }

        std::string FormatMilliseconds(double milliseconds, int decimals) {
            return milliseconds < 0.0 ? std::string("?") : std::format("{:.{}f} ms", milliseconds, decimals);
        }

        void DrawLegend(UI::Context& ui, const FrameSample& values) {
            const UI::Style& style = ui.GetStyle();
            UI::Rect area;
            UI::DrawList* list = ui.Canvas({0.0f, ui.MeasureText("X").y}, area);
            if (!list) {
                return;
            }
            struct Entry
            {
                std::string_view name;
                double value;
                LinearColor color;
            };
            const std::array entries{Entry{"Image", values.total, WithAlpha(style.text, 0.35f)},
                                     Entry{"CPU", values.cpu, CostColor(style, CostKind::Cpu)},
                                     Entry{"GPU", values.gpu, CostColor(style, CostKind::Gpu)}};
            const float side = std::round(style.fontSize * 0.6f);
            list->PushClipRect(area.min, area.max);
            const float y = std::round(0.5f * (area.min.y + area.max.y - side));
            float x = area.min.x;
            for (const Entry& entry : entries) {
                list->AddRect({x, y}, {x + side, y + side}, entry.color);
                x += side + style.itemSpacing;
                const std::string value = entry.value < 0.0 ? std::string("?") : std::format("{:.{}f}", entry.value, entry.value < 100.0 ? 1 : 0);
                list->AddText({x, area.min.y}, std::format("{} {}", entry.name, value), style.fontSize, style.text);
                // Place d'une valeur à deux chiffres, même plus courte : les noms ne bougent pas avec les valeurs.
                x = std::round(x + ui.MeasureText(std::format("{} 00.0", entry.name)).x + 2.0f * style.itemSpacing);
            }
            list->AddText({area.max.x - ui.MeasureText("ms").x, area.min.y}, "ms", style.fontSize, style.textDisabled); // une fois pour les trois
            list->PopClipRect();
        }
    }

    void FrameHistory::Add(const FrameSample& frame) {
        m_current.total = std::max(m_current.total, frame.total);
        m_current.cpu = std::max(m_current.cpu, frame.cpu);
        m_current.gpu = std::max(m_current.gpu, frame.gpu);
        m_elapsed += std::max(frame.total, 0.0);
        if (m_elapsed < SlotMilliseconds) {
            return;
        }
        // Une image plus longue qu'un instant en remplit plusieurs : sa largeur à l'écran est sa vraie durée.
        const double slots = std::floor(m_elapsed / SlotMilliseconds);
        m_elapsed -= slots * SlotMilliseconds;
        const auto filled = static_cast<std::size_t>(std::min(slots, static_cast<double>(SlotCount)));
        for (std::size_t i = 0; i < filled; ++i) {
            m_slots[m_next] = m_current;
            m_next = (m_next + 1) % SlotCount;
        }
        m_count = std::min(m_count + filled, SlotCount);
        m_current = {};
    }

    const FrameSample& FrameHistory::Get(std::size_t age) const {
        return m_slots[(m_next + SlotCount - 1 - age % SlotCount) % SlotCount];
    }

    double FrameHistory::GetScale() const {
        if (m_count == 0) {
            return 20.0;
        }
        std::array<double, SlotCount> longest{};
        for (std::size_t i = 0; i < m_count; ++i) {
            const FrameSample& slot = Get(i);
            longest[i] = std::max({slot.total, slot.cpu, slot.gpu});
        }
        const auto end = longest.begin() + static_cast<std::ptrdiff_t>(m_count);
        const auto usual = longest.begin() + static_cast<std::ptrdiff_t>((m_count - 1) * 95 / 100);
        std::nth_element(longest.begin(), usual, end);
        return std::max(ScaleFor(*usual), ScaleFor(std::min(*std::max_element(usual, end), 40.0)));
    }

    void DrawFrameChart(UI::Context& ui, const FrameHistory& history, const FrameSample& averages) {
        const UI::Style& style = ui.GetStyle();
        UI::Rect area;
        UI::DrawList* list = ui.Canvas({0.0f, std::round(style.fontSize * 5.5f)}, area);
        if (!list) {
            return;
        }
        list->AddRoundedRect(area.min, area.max, style.frame, style.frameRounding);

        // Les noms des repères ont leur colonne à droite : les courbes ne passent jamais dessous.
        const float labelSize = std::round(style.fontSize * 0.8f);
        const Vector2f labelExtent = list->MeasureText("240 i/s", labelSize);
        const float margin = style.itemSpacing;
        const Vector2f min{area.min.x + margin, area.min.y + margin};
        const Vector2f max{area.max.x - labelExtent.x - 2.0f * margin, area.max.y - margin};
        const Vector2f size = max - min;
        if (size.x <= 0.0f) {
            return;
        }
        const double scale = history.GetScale();
        const auto height = [&](double milliseconds) {
            return max.y - size.y * static_cast<float>(std::clamp(milliseconds / scale, 0.0, 1.0));
        };
        // Le présent est à droite.
        const float step = size.x / static_cast<float>(FrameHistory::SlotCount);
        const auto right = [&](std::size_t age) { return max.x - step * static_cast<float>(age); };

        for (std::size_t age = 0; age < history.GetCount(); ++age) {
            const double total = history.Get(age).total;
            const float top = height(total);
            list->AddRect({right(age + 1), top}, {right(age), max.y}, WithAlpha(style.text, 0.16f));
            if (total > scale) { // plus long que le graphique : un trait vif en haut le signale
                list->AddRect({right(age + 1), min.y}, {right(age), min.y + 2.0f}, style.text);
            }
        }
        for (const int rate : Rates) {
            const double milliseconds = 1000.0 / rate;
            if (milliseconds < 0.3 * scale || milliseconds > scale) {
                continue;
            }
            const float y = std::round(height(milliseconds));
            list->AddRect({min.x, y}, {max.x, y + 1.0f}, WithAlpha(style.textDisabled, 0.4f));
            list->AddText({max.x + margin, y - 0.5f * labelExtent.y}, std::format("{} i/s", rate), labelSize, style.textDisabled);
        }
        for (const auto& [value, kind] : {std::pair{&FrameSample::gpu, CostKind::Gpu}, std::pair{&FrameSample::cpu, CostKind::Cpu}}) {
            const LinearColor color = CostColor(style, kind);
            for (std::size_t age = 0; age + 1 < history.GetCount(); ++age) {
                const double newer = history.Get(age).*value;
                const double older = history.Get(age + 1).*value;
                if (newer >= 0.0 && older >= 0.0) { // heures du GPU absentes : un trou, pas un zéro
                    list->AddLine({right(age + 1) - 0.5f * step, height(older)}, {right(age) - 0.5f * step, height(newer)}, color, 1.5f);
                }
            }
        }

        const std::optional<Vector2f> mouse = ui.GetMouseOver({min, max});
        if (mouse && history.GetCount() > 0) {
            const auto age = std::min(static_cast<std::size_t>(std::max(max.x - mouse->x, 0.0f) / step), history.GetCount() - 1);
            const float x = std::round(right(age) - 0.5f * step);
            list->AddRect({x, min.y}, {x + 1.0f, max.y}, style.text);
            DrawLegend(ui, history.Get(age));
        } else {
            DrawLegend(ui, averages);
        }
    }

    void DrawCostBar(UI::Context& ui, std::string_view label, double milliseconds, double longest, CostKind kind, int decimals) {
        const UI::Style& style = ui.GetStyle();
        UI::Rect area;
        UI::DrawList* list = ui.Canvas({0.0f, ui.MeasureText("X").y}, area);
        if (!list) {
            return;
        }
        const float barLeft = area.min.x + std::floor(area.GetSize().x * 0.45f);
        const float barRight = area.max.x - ui.MeasureText("00.000 ms").x - style.itemSpacing;
        list->PushClipRect(area.min, {barLeft - style.itemSpacing, area.max.y});
        list->AddText(area.min, label, style.fontSize, style.text);
        list->PopClipRect();

        const float inset = std::round(area.GetSize().y * 0.25f);
        const float length = longest > 0.0 ? static_cast<float>(std::clamp(milliseconds / longest, 0.0, 1.0)) : 0.0f;
        if (barRight > barLeft && length > 0.0f) {
            // Au moins un pixel : une passe courte n'est pas une passe absente.
            const float end = std::max(barLeft + 1.0f, std::round(barLeft + (barRight - barLeft) * length));
            list->AddRect({barLeft, area.min.y + inset}, {end, area.max.y - inset}, CostColor(style, kind));
        }
        const std::string value = FormatMilliseconds(milliseconds, decimals);
        list->AddText({area.max.x - ui.MeasureText(value).x, area.min.y}, value, style.fontSize, style.text);
    }
}
