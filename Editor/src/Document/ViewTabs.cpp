#include "Document/ViewTabs.hpp"

#include "Interface/InterfaceEditor.hpp"
#include "Panels/ModelViewer.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Platform/Input.hpp>
#include <Flux/Platform/Window.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/UI/DrawList.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>

namespace FluxEditor {
    using namespace Flux;
    using Math::LinearColor;
    using Math::Vector2f;

    namespace {
        bool Contains(Vector2f min, Vector2f max, Vector2f point) {
            return point.x >= min.x && point.y >= min.y && point.x < max.x && point.y < max.y;
        }

        // Le texte s'il tient dans maxWidth, sinon son début suivi de « ... » (coupé entre deux caractères UTF-8).
        const std::string& Shorten(UI::Context& ui, const std::string& text, float maxWidth) {
            static thread_local std::string shortened; // rien n'est alloué tant que les noms tiennent
            if (ui.MeasureText(text).x <= maxWidth) {
                return text;
            }
            shortened = text;
            while (!shortened.empty()) {
                do {
                    shortened.pop_back();
                } while (!shortened.empty() && (static_cast<unsigned char>(shortened.back()) & 0xC0) == 0x80);
                if (ui.MeasureText(shortened + "...").x <= maxWidth) {
                    break;
                }
            }
            shortened += "...";
            return shortened;
        }
    }

    UI::Rect ViewTabs::Draw(Engine& engine, const UI::Rect& view, InterfaceEditor& interfaces, ModelViewer& models) {
        // Le dernier ouvert passe devant : l'autre éditeur rend la vue.
        if (interfaces.TakeOpened()) {
            models.ShowScene();
        }
        if (models.TakeOpened()) {
            interfaces.ShowScene();
        }
        const std::size_t interfaceCount = interfaces.GetTabCount();
        const std::size_t modelCount = models.GetTabCount();
        if (interfaceCount + modelCount == 0) {
            return view;
        }

        m_tabs.clear();
        m_tabs.push_back({.label = "Scène", .icon = UI::Icon::Scene, .closable = false});
        for (std::size_t i = 0; i < interfaceCount; ++i) {
            m_tabs.push_back({.label = interfaces.GetTabLabel(i), .icon = UI::Icon::Window});
        }
        for (std::size_t i = 0; i < modelCount; ++i) {
            m_tabs.push_back({.label = models.GetTabLabel(i), .icon = UI::Icon::Model});
        }
        const int firstModel = 1 + static_cast<int>(interfaceCount);
        const int active = interfaces.GetActiveTab() >= 0 ? 1 + interfaces.GetActiveTab()
                         : models.GetActiveTab() >= 0     ? firstModel + models.GetActiveTab()
                                                          : 0;
        UI::Rect rest = view;
        const Clicks clicks = DrawBar(engine, view, m_tabs, active, rest);
        engine.GetRenderer().SetSceneViewport(rest.min, rest.max);

        if (clicks.clicked) {
            const int tab = *clicks.clicked;
            interfaces.ShowTab(tab >= 1 && tab < firstModel ? tab - 1 : -1);
            models.ShowTab(tab >= firstModel ? tab - firstModel : -1);
        }
        if (clicks.closed) {
            const int tab = *clicks.closed;
            if (tab < firstModel) {
                interfaces.CloseTab(engine, static_cast<std::size_t>(tab - 1));
            } else {
                models.CloseTab(static_cast<std::size_t>(tab - firstModel));
            }
        }
        return rest;
    }

    ViewTabs::Clicks ViewTabs::DrawBar(Engine& engine, const UI::Rect& view, std::span<const Tab> tabs, int active,
                                       UI::Rect& rest) {
        UI::Context& ui = engine.GetUi();
        const UI::Style& style = ui.GetStyle();
        const Input& input = engine.GetWindow().GetInput();
        UI::DrawList& list = engine.GetRenderer().GetOverlay();
        const float barHeight = std::round(style.fontSize + 2.0f * style.framePadding.y + 10.0f);
        const Vector2f barMax{view.max.x, std::min(view.max.y, view.min.y + barHeight)};
        rest = {{view.min.x, barMax.y}, view.max};

        list.SetClipRect(view.min, barMax);
        list.AddRect(view.min, barMax, style.windowBackground);
        const Vector2f mouse = input.GetMousePosition();
        const bool mouseFree = !ui.WantsMouse() && Contains(view.min, barMax, mouse);
        const float iconSize = std::round(style.fontSize);
        const float closeSize = std::round(style.fontSize * 0.9f);

        // Trop d'onglets pour la largeur : chaque nom est raccourci à la même largeur au plus (« ... » au bout), pour que
        // tous restent visibles et cliquables.
        const auto frameWidth = [&](const Tab& tab) {
            return 10.0f + iconSize + 6.0f + (tab.closable ? 8.0f + closeSize + 6.0f : 12.0f) + 3.0f;
        };
        float natural = 0.0f;
        float frames = 0.0f;
        for (const Tab& tab : tabs) {
            frames += frameWidth(tab);
            natural += frameWidth(tab) + ui.MeasureText(tab.label).x;
        }
        const float available = view.max.x - view.min.x - 12.0f;
        const float maxText = natural > available ? std::max((available - frames) / static_cast<float>(tabs.size()), 24.0f)
                                                  : std::numeric_limits<float>::max();

        Clicks clicks;
        float x = view.min.x + 6.0f;
        for (int index = 0; index < static_cast<int>(tabs.size()); ++index) {
            const Tab& tab = tabs[static_cast<std::size_t>(index)];
            const std::string& label = Shorten(ui, tab.label, maxText);
            const float textWidth = ui.MeasureText(label).x;
            const float width = 10.0f + iconSize + 6.0f + textWidth + (tab.closable ? 8.0f + closeSize + 6.0f : 12.0f);
            const Vector2f min{x, view.min.y + 5.0f};
            const Vector2f max{x + width, barMax.y};
            x += width + 3.0f;

            const bool selected = active == index;
            const bool hovered = mouseFree && Contains(min, max, mouse);
            const Vector2f closeMin{max.x - 6.0f - closeSize, 0.5f * (min.y + max.y - closeSize)};
            const Vector2f closeMax = closeMin + Vector2f{closeSize, closeSize};
            const bool closeHovered = tab.closable && hovered && Contains(closeMin, closeMax, mouse);
            if (hovered) {
                if (input.WasMouseButtonPressed(MouseButton::Left)) {
                    (closeHovered ? clicks.closed : clicks.clicked) = index;
                } else if (tab.closable && input.WasMouseButtonPressed(MouseButton::Middle)) {
                    clicks.closed = index;
                }
            }

            // Coins arrondis en haut seulement : la forme déborde sous la barre, découpée.
            const float radius = std::max(style.frameRounding, 4.0f);
            if (selected || hovered) {
                list.SetClipRect(min, max);
                list.AddRoundedRect(min, max + Vector2f{0.0f, radius}, selected ? style.panelBackground : style.frameHovered,
                                    radius);
                if (selected) {
                    list.AddRoundedRect(min, {max.x, min.y + 2.0f * radius}, style.checkMark, radius);
                    list.AddRect({min.x, min.y + 2.0f}, {max.x, min.y + 2.0f * radius}, style.panelBackground);
                }
                list.SetClipRect(view.min, barMax);
            }
            UI::DrawIcon(list, tab.icon, {min.x + 10.0f, 0.5f * (min.y + max.y - iconSize)}, iconSize);
            list.AddText({min.x + 10.0f + iconSize + 6.0f, 0.5f * (min.y + max.y - style.fontSize) - 1.0f}, label,
                         style.fontSize, selected ? style.text : style.textDisabled);
            if (tab.closable && (selected || hovered)) {
                if (closeHovered) {
                    list.AddRoundedRect(closeMin, closeMax, style.buttonHovered, 3.0f);
                }
                const float inset = closeSize * 0.3f;
                const LinearColor cross = closeHovered ? style.text : style.textDisabled;
                list.AddLine(closeMin + Vector2f{inset, inset}, closeMax - Vector2f{inset, inset}, cross, 1.5f);
                list.AddLine({closeMax.x - inset, closeMin.y + inset}, {closeMin.x + inset, closeMax.y - inset}, cross, 1.5f);
            }
        }
        list.ResetClipRect();
        return clicks;
    }
}
