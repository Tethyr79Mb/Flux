#pragma once

#include <Flux/Core/Engine.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/UI/DrawList.hpp>

#include <algorithm>
#include <format>
#include <string>
#include <string_view>

// Barres de l'affichage du jeu (coque, souffle, vie d'une cible) et textes sur fond sombre.
namespace Game {
    // Fond sombre, part restante de la couleur donnée.
    inline void DrawBar(Flux::UI::DrawList& list, Flux::Math::Vector2f topLeft, Flux::Math::Vector2f size, float fraction,
                        Flux::Math::LinearColor color) {
        list.AddRect(topLeft, topLeft + size, {0.0f, 0.0f, 0.0f, 0.55f});
        list.AddRect(topLeft, topLeft + Flux::Math::Vector2f{size.x * std::clamp(fraction, 0.0f, 1.0f), size.y}, color);
    }

    // Texte sur un fond sombre arrondi, lisible devant n'importe quoi. align : 0 à droite de at, 0,5 centré, 1 à gauche.
    inline void DrawTextBox(Flux::UI::DrawList& list, const Flux::HudView& view, Flux::Math::Vector2f at, std::string_view text,
                            Flux::Math::LinearColor color, float align = 0.5f, float size = 18.0f) {
        const float scale = view.GetTextScale();
        const Flux::Math::Vector2f extent = list.MeasureText(text, size * scale);
        const Flux::Math::Vector2f topLeft{at.x - extent.x * align, at.y};
        const Flux::Math::Vector2f padding = Flux::Math::Vector2f{14.0f, 8.0f} * scale;
        list.AddRoundedRect(topLeft - padding, topLeft + extent + padding, {0.0f, 0.0f, 0.0f, 0.45f}, 8.0f * scale);
        list.AddText(topLeft, text, size * scale, color);
    }

    // Ce que fera Interagir (« F : ... »), sous le centre de la vue.
    inline void DrawPrompt(Flux::UI::DrawList& list, const Flux::HudView& view, std::string_view text) {
        DrawTextBox(list, view, {view.GetCenter().x, view.min.y + view.GetSize().y * 0.62f}, text, {1.0f, 1.0f, 1.0f, 1.0f});
    }

    // En bas au centre, « nom 80 % » au-dessus : rouge si low.
    inline void DrawBottomBar(Flux::Engine& engine, const Flux::HudView& view, std::string_view name, float fraction, bool low) {
        Flux::UI::DrawList& list = engine.GetRenderer().GetOverlay();
        const float scale = view.GetTextScale();
        const Flux::Math::Vector2f size = Flux::Math::Vector2f{220.0f, 8.0f} * scale;
        const Flux::Math::Vector2f topLeft{view.GetCenter().x - size.x * 0.5f, view.max.y - 60.0f * scale};
        const Flux::Math::LinearColor color = low ? Flux::Math::LinearColor{1.0f, 0.25f, 0.2f, 0.95f}
                                                  : Flux::Math::LinearColor{0.45f, 0.85f, 1.0f, 0.95f};
        DrawBar(list, topLeft, size, fraction, color);
        const std::string label = std::format("{} {:.0f} %", name, 100.0f * std::clamp(fraction, 0.0f, 1.0f));
        const float labelSize = 14.0f * scale;
        const Flux::Math::Vector2f extent = list.MeasureText(label, labelSize);
        list.AddText({view.GetCenter().x - extent.x * 0.5f, topLeft.y - extent.y - 4.0f * scale}, label, labelSize, color);
    }
}
