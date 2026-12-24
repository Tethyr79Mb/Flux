// Arbre (hiérarchie) : nœuds dépliables, sélection, double-clic.
#include "ContextImpl.hpp"

namespace Flux::UI {
    Context::TreeNodeResult Context::TreeNode(std::string_view label, bool selected, bool leaf, bool defaultOpen, Icon icon) {
        Impl& ui = *m_impl;
        TreeNodeResult result;
        if (!ui.panel) {
            return result;
        }
        const Style& style = ui.style;
        const WidgetId id = ui.GetId(label);
        bool& open = ui.treeOpen.try_emplace(id, defaultOpen).first->second;
        if (ui.nextTreeOpen) {
            open = *ui.nextTreeOpen;
            ui.nextTreeOpen.reset();
        }

        const Icon button = std::exchange(ui.nextTreeButton, Icon::None);
        const bool buttonDim = std::exchange(ui.nextTreeButtonDim, false);
        const Icon badge = std::exchange(ui.nextTreeBadge, Icon::None);

        const float rowHeight = ui.TreeRowHeight();
        const float rowWidth = ui.RowWidth();
        const Vector2f min = ui.ItemRect({rowWidth, rowHeight}, 1.0f);
        const Vector2f max = min + Vector2f{rowWidth, rowHeight};
        const float arrowWidth = style.fontSize;
        // Bout de la ligne : le bouton contre le bord, le badge à sa gauche ; le nom s'arrête avant.
        const float extraSize = rowHeight;
        const Vector2f buttonMin{max.x - (button != Icon::None ? extraSize : 0.0f), min.y};
        const Vector2f badgeMin{buttonMin.x - (badge != Icon::None ? extraSize : 0.0f), min.y};
        // Ligne hors de la partie visible (longue liste qui défile) : sa place est réservée, rien d'autre. Ni survol
        // ni clic n'y sont possibles ; seul un glissement commencé sur elle reste en cours.
        if (max.y <= ui.clipMin.y || min.y >= ui.clipMax.y) {
            ui.lastBehaviorId = id;
            ui.lastBehaviorMin = min;
            ui.lastBehaviorMax = max;
            ui.activeSeen |= ui.activeId == id;
            result.open = open && !leaf;
            if (result.open) {
                ui.indent += arrowWidth;
            }
            return result;
        }
        // Bouton décrit avant la ligne : c'est lui qui prend le clic.
        Impl::Interaction buttonInteraction;
        if (button != Icon::None) {
            buttonInteraction = ui.Behavior(Hash(id, "#bouton"), buttonMin, {max.x, max.y});
            result.buttonClicked = buttonInteraction.clicked;
        }
        const Impl::Interaction interaction = ui.Behavior(id, min, {buttonMin.x, max.y});
        if (interaction.clicked) {
            if (!leaf && ui.mouse.x < min.x + arrowWidth) {
                open = !open; // clic sur la flèche : déplier sans sélectionner
            } else {
                result.clicked = true;
                const bool doubleClick = ui.lastClickId == id && ui.time - ui.lastClickTime < 0.35;
                result.doubleClicked = doubleClick;
                if (doubleClick && !leaf) {
                    open = !open;
                }
                ui.lastClickId = doubleClick ? 0 : id;
                ui.lastClickTime = ui.time;
            }
        }

        DrawList& list = ui.panel->content;
        if (selected) {
            list.AddRoundedRect(min, max, style.selection, style.frameRounding);
        } else if (interaction.hovered) {
            list.AddRoundedRect(min, max, style.frameHovered, style.frameRounding);
        }
        if (!leaf) {
            const float size = style.fontSize * 0.45f;
            const float x = min.x + (arrowWidth - size) * 0.5f;
            const float centerY = min.y + rowHeight * 0.5f;
            const LinearColor arrow = selected ? style.text : style.textDisabled;
            if (open) {
                list.AddTriangle({x, centerY - size * 0.35f}, {x + size, centerY - size * 0.35f},
                                 {x + size * 0.5f, centerY + size * 0.45f}, arrow);
            } else {
                list.AddTriangle({x + size * 0.15f, centerY - size * 0.5f}, {x + size * 0.15f, centerY + size * 0.5f},
                                 {x + size * 0.95f, centerY}, arrow);
            }
        }
        float textX = min.x + arrowWidth;
        if (icon != Icon::None) {
            const float iconSize = std::floor(rowHeight - 7.0f);
            DrawIcon(list, icon, {textX, std::round(min.y + 0.5f * (rowHeight - iconSize))}, iconSize, style.text);
            textX += iconSize + 5.0f;
        }
        ui.ClippedText({textX, min.y + 3.0f}, badgeMin.x - 2.0f, VisibleLabel(label), style.text);
        const float extraIcon = std::floor(rowHeight - 9.0f);
        const float extraInset = std::round(0.5f * (extraSize - extraIcon));
        if (badge != Icon::None) {
            DrawIcon(list, badge, badgeMin + Vector2f{extraInset, extraInset}, extraIcon, style.textDisabled);
        }
        if (button != Icon::None) {
            if (buttonInteraction.hovered) {
                list.AddRoundedRect(buttonMin + Vector2f{1.0f, 1.0f}, max - Vector2f{1.0f, 1.0f}, style.buttonHovered,
                                    style.frameRounding);
            }
            DrawIcon(list, button, buttonMin + Vector2f{extraInset, extraInset}, extraIcon,
                     buttonDim && !buttonInteraction.hovered ? style.textDisabled : style.text);
        }

        result.open = open && !leaf;
        if (result.open) {
            ui.indent += arrowWidth;
        }
        return result;
    }

    void Context::TreePop() {
        Impl& ui = *m_impl;
        ui.indent = std::max(0.0f, ui.indent - ui.style.fontSize);
    }

    void Context::SetNextTreeNodeOpen(bool open) {
        m_impl->nextTreeOpen = open;
    }

    void Context::SetNextTreeNodeExtras(Icon button, bool buttonDim, Icon badge) {
        m_impl->nextTreeButton = button;
        m_impl->nextTreeButtonDim = buttonDim;
        m_impl->nextTreeBadge = badge;
    }
}
