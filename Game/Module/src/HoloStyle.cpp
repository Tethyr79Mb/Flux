#include "HoloStyle.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/UI/DrawList.hpp>

#include <algorithm>
#include <optional>

namespace Game {
    using namespace Flux;
    using C = Math::LinearColor;

    namespace {
        constexpr float PanelCut = 22.0f;   // pans coupés des fenêtres
        constexpr float FrameWidth = 11.0f; // épaisseur du métal, autour de la fenêtre

        // Cadre de métal : une équerre à chaque coin, un montant lumineux au milieu de chaque côté.
        void DrawFrame(UI::DrawList& list, Math::Vector2f min, Math::Vector2f max) {
            const Math::Vector2f size = max - min;
            const Math::Vector2f out{FrameWidth, FrameWidth};
            const Math::Vector2f outerMin = min - out;
            const Math::Vector2f outerMax = max + out;
            const C metal = C::FromSrgb8(74, 92, 100);
            const C edge = C::FromSrgb8(176, 202, 210);
            const C groove = C::FromSrgb8(14, 24, 28);
            const float cut = -(PanelCut + FrameWidth * 0.6f);
            const Math::Vector2f arm{std::min(150.0f, size.x * 0.3f), std::min(120.0f, size.y * 0.3f)};
            for (const bool right : {false, true}) {
                for (const bool bottom : {false, true}) {
                    const Math::Vector2f from{right ? outerMax.x - arm.x : outerMin.x - 1.0f, bottom ? outerMax.y - arm.y : outerMin.y - 1.0f};
                    list.PushClipRect(from, from + arm + Math::Vector2f{1.0f, 1.0f});
                    list.AddRoundedRectOutline(outerMin, outerMax, metal, cut, FrameWidth - 2.0f);
                    list.AddRoundedRectOutline(outerMin, outerMax, edge, cut, 1.2f);
                    list.PopClipRect();
                    // Rainure le long de la branche horizontale.
                    const float x = right ? outerMax.x - arm.x + 14.0f : outerMin.x + arm.x - 62.0f;
                    const float y = bottom ? outerMax.y - 6.0f : outerMin.y + 3.0f;
                    list.AddRect({x, y}, {x + 48.0f, y + 3.0f}, groove);
                }
                const float half = std::min(74.0f, size.y * 0.18f);
                const float x = right ? max.x : min.x - FrameWidth;
                const float y = 0.5f * (min.y + max.y);
                const Math::Vector2f postMin{x, y - half};
                const Math::Vector2f postMax{x + FrameWidth, y + half};
                list.AddRoundedRect(postMin, postMax, metal, -5.0f);
                list.AddRoundedRectOutline(postMin, postMax, edge, -5.0f, 1.0f);
                const Math::Vector2f lightMin{x + 4.0f, y - half * 0.62f};
                const Math::Vector2f lightMax{x + 7.0f, y + half * 0.62f};
                list.AddShadow(lightMin, lightMax, C::FromSrgb8(79, 211, 232, 0.8f), 1.5f, 8.0f);
                list.AddRoundedRect(lightMin, lightMax, C::FromSrgb8(190, 246, 255), 1.5f);
            }
        }
    }

    C HoloStyle::Amber() {
        return C::FromSrgb8(255, 180, 84);
    }

    C HoloStyle::Danger() {
        return C::FromSrgb8(255, 122, 110);
    }

    void HoloStyle::DrawEmblem(UI::DrawList& list, const UI::Rect& area, C color) {
        const float side = std::min(area.GetSize().x, area.GetSize().y);
        const Math::Vector2f center = (area.min + area.max) * 0.5f;
        const Math::Vector2f half{side * 0.46f, side * 0.46f};
        const float gap = side * 0.07f;
        for (const bool right : {false, true}) {
            list.PushClipRect({right ? center.x + gap : center.x - half.x - 1.0f, center.y - half.y - 1.0f},
                              {right ? center.x + half.x + 1.0f : center.x - gap, center.y + half.y + 1.0f});
            list.AddRoundedRectOutline(center - half, center + half, color, -side * 0.26f, side * 0.1f);
            list.PopClipRect();
        }
        list.AddCircle(center, side * 0.15f, color);
        const float ray = side * 0.03f;
        list.AddRect({center.x - ray, center.y - side * 0.34f}, {center.x + ray, center.y - side * 0.2f}, color);
        list.AddRect({center.x - ray, center.y + side * 0.2f}, {center.x + ray, center.y + side * 0.34f}, color);
    }

    HoloStyle::HoloStyle() {
        UI::Style& s = m_style;
        s.fontSize = 16.0f;
        s.panelPadding = 16.0f;
        s.framePadding = {16.0f, 7.0f};
        s.itemSpacing = 9.0f;
        s.panelRounding = -PanelCut;
        s.frameRounding = -6.0f;
        s.shadowSize = 26.0f;
        s.titleScale = 1.14f;
        s.panelTitleSize = 27.0f;
        s.collapsible = false;
        s.decorate = DrawFrame;

        s.text = C::FromSrgb8(222, 238, 242);
        s.textDisabled = C::FromSrgb8(150, 186, 195);
        // Presque opaque : la scène n'est pas floutée derrière, le texte doit rester lisible devant n'importe quoi.
        s.panelBackground = C::FromSrgb8(13, 37, 46, 0.97f);
        s.panelBorder = C::FromSrgb8(90, 196, 214, 0.75f);
        s.titleBackground = C::FromSrgb8(127, 220, 234, 0.03f);
        s.titleBackgroundActive = C::FromSrgb8(127, 220, 234, 0.06f);
        s.windowBackground = C::FromSrgb8(6, 18, 23);
        s.frame = C::FromSrgb8(5, 16, 21, 0.88f);
        s.frameHovered = C::FromSrgb8(127, 220, 234, 0.08f);
        s.frameActive = C::FromSrgb8(79, 169, 184, 0.45f);
        s.button = C::FromSrgb8(24, 66, 78);
        s.buttonHovered = C::FromSrgb8(36, 94, 110);
        s.buttonActive = C::FromSrgb8(14, 42, 50);
        s.header = C::FromSrgb8(24, 66, 78);
        s.headerHovered = C::FromSrgb8(36, 94, 110);
        s.card = C::FromSrgb8(8, 27, 34, 0.75f);
        s.checkMark = C::FromSrgb8(134, 226, 240);
        s.accentText = C::FromSrgb8(4, 35, 43);
        s.selection = C::FromSrgb8(43, 110, 124);
        s.separator = C::FromSrgb8(79, 169, 184, 0.35f);
        s.axisX = C::FromSrgb8(230, 90, 90);
        s.axisY = C::FromSrgb8(120, 200, 90);
        s.axisZ = C::FromSrgb8(90, 145, 236);
        s.shadow = C::FromSrgb8(40, 170, 195, 0.35f); // halo de l'hologramme

        s.relief.hollow = C{0.0f, 0.0f, 0.0f, 0.6f};
        s.relief.hollowSize = 7.0f;
        s.relief.gradient = 0.3f;
        s.relief.panelGradient = 0.6f;
        s.relief.outline = C::FromSrgb8(90, 196, 214, 0.4f);
    }

    const UI::Style& HoloStyle::Get(Engine& engine, float scale) {
        if (!m_style.titleFont.font) {
            if (const std::optional<UI::FontRef> font = engine.LoadAssetFont("Polices/Rajdhani-Bold.ttf")) {
                m_style.titleFont = *font;
            }
        }
        if (scale == 1.0f) {
            return m_style;
        }
        m_scaled = m_style.Scaled(scale);
        return m_scaled;
    }
}
