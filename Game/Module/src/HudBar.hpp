#pragma once

#include <Flux/Core/Engine.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/UI/DrawList.hpp>

#include <algorithm>
#include <format>
#include <string>
#include <string_view>

// Barres de l'affichage du jeu : coque, bouclier, souffle, vie d'une cible.
namespace Game {
    // Fond sombre, part restante de la couleur donnée.
    inline void DrawBar(Flux::UI::DrawList& list, Flux::Math::Vector2f topLeft, Flux::Math::Vector2f size, float fraction,
                        Flux::Math::LinearColor color) {
        list.AddRect(topLeft, topLeft + size, {0.0f, 0.0f, 0.0f, 0.55f});
        list.AddRect(topLeft, topLeft + Flux::Math::Vector2f{size.x * std::clamp(fraction, 0.0f, 1.0f), size.y}, color);
    }

    // En bas au centre, « nom 80 % » au-dessus : rouge si low. row : 0 en bas, 1 au-dessus...
    inline void DrawBottomBar(Flux::Engine& engine, const Flux::HudView& view, std::string_view name, float fraction, bool low,
                              int row = 0, Flux::Math::LinearColor normal = {0.45f, 0.85f, 1.0f, 0.95f}) {
        Flux::UI::DrawList& list = engine.GetRenderer().GetOverlay();
        constexpr Flux::Math::Vector2f Size{220.0f, 8.0f};
        const Flux::Math::Vector2f topLeft{view.GetCenter().x - Size.x * 0.5f, view.max.y - 60.0f - 34.0f * static_cast<float>(row)};
        const Flux::Math::LinearColor color = low ? Flux::Math::LinearColor{1.0f, 0.25f, 0.2f, 0.95f} : normal;
        DrawBar(list, topLeft, Size, fraction, color);
        const std::string label = std::format("{} {:.0f} %", name, 100.0f * std::clamp(fraction, 0.0f, 1.0f));
        constexpr float LabelSize = 14.0f;
        const Flux::Math::Vector2f extent = list.MeasureText(label, LabelSize);
        list.AddText({view.GetCenter().x - extent.x * 0.5f, topLeft.y - extent.y - 4.0f}, label, LabelSize, color);
    }
}
