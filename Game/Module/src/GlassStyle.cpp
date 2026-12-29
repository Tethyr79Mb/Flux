#include "GlassStyle.hpp"

#include <Flux/Core/Engine.hpp>

#include <optional>

namespace Game {
    using namespace Flux;
    using C = Math::LinearColor;

    Math::LinearColor GlassStyle::Money() {
        return C::FromSrgb8(255, 207, 133);
    }

    GlassStyle::GlassStyle() {
        UI::Style& s = m_style;
        s.fontSize = 16.0f;
        s.panelPadding = 16.0f;
        s.framePadding = {14.0f, 8.0f};
        s.itemSpacing = 9.0f;
        s.panelRounding = 11.0f;
        s.frameRounding = 7.0f;
        s.shadowSize = 34.0f;
        s.titleScale = 1.12f;
        s.panelTitleSize = 26.0f;
        s.collapsible = false;

        s.text = C::FromSrgb8(228, 238, 246);
        s.textDisabled = C::FromSrgb8(164, 186, 204);
        // Presque opaque : la scène n'est pas floutée derrière, le texte doit rester lisible devant n'importe quoi.
        s.panelBackground = C::FromSrgb8(40, 66, 90, 0.97f);
        s.panelBorder = C::FromSrgb8(168, 212, 240, 0.10f);
        s.titleBackground = C::FromSrgb8(150, 205, 240, 0.02f);
        s.titleBackgroundActive = C::FromSrgb8(150, 205, 240, 0.05f);
        s.windowBackground = C::FromSrgb8(9, 13, 21);
        s.frame = C::FromSrgb8(8, 16, 26, 0.88f);
        s.frameHovered = C::FromSrgb8(170, 214, 240, 0.08f);
        s.frameActive = C::FromSrgb8(120, 170, 200, 0.45f);
        s.button = C::FromSrgb8(84, 108, 130);
        s.buttonHovered = C::FromSrgb8(104, 134, 160);
        s.buttonActive = C::FromSrgb8(48, 66, 84);
        s.header = C::FromSrgb8(40, 60, 80);
        s.headerHovered = C::FromSrgb8(52, 76, 100);
        s.card = C::FromSrgb8(70, 95, 120, 0.72f);
        s.checkMark = C::FromSrgb8(143, 222, 250);
        s.accentText = C::FromSrgb8(6, 32, 44);
        s.selection = C::FromSrgb8(61, 130, 168);
        s.separator = C::FromSrgb8(4, 9, 15, 0.7f);
        s.axisX = C::FromSrgb8(230, 90, 90);
        s.axisY = C::FromSrgb8(120, 200, 90);
        s.axisZ = C::FromSrgb8(90, 145, 236);
        s.shadow = C{0.0f, 0.0f, 0.0f, 0.6f};

        s.relief.highlight = C::FromSrgb8(216, 240, 255, 0.35f);
        s.relief.drop = C{0.0f, 0.0f, 0.0f, 0.45f};
        s.relief.dropSize = 8.0f;
        s.relief.hollow = C{0.0f, 0.0f, 0.0f, 0.75f};
        s.relief.hollowSize = 9.0f;
        s.relief.gradient = 0.4f;
        s.relief.panelGradient = 0.72f;
    }

    const UI::Style& GlassStyle::Get(Engine& engine) {
        if (!m_style.titleFont.font) {
            if (const std::optional<UI::FontRef> font = engine.LoadAssetFont("Polices/Rajdhani-Bold.ttf")) {
                m_style.titleFont = *font;
            }
        }
        return m_style;
    }
}
