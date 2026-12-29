// Widgets simples : textes, boutons, onglets, cases à cocher, choix, sections repliables.
#include "ContextImpl.hpp"

#include <array>

namespace Flux::UI {
    void Context::Text(std::string_view text) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return;
        }
        const Vector2f min = ui.ItemRect(ui.MeasureText(text));
        ui.panel->content.AddText(min, text, ui.style.fontSize, ui.style.text);
    }

    void Context::BeginDisabled(bool disabled) {
        Impl& ui = *m_impl;
        ui.disabledStack.push_back(disabled);
        if (disabled && ui.disabledDepth++ == 0) {
            ui.enabledText = ui.style.text;
            ui.style.text = ui.style.textDisabled;
        }
    }

    void Context::EndDisabled() {
        Impl& ui = *m_impl;
        if (ui.disabledStack.empty()) {
            return;
        }
        const bool disabled = ui.disabledStack.back();
        ui.disabledStack.pop_back();
        if (disabled && --ui.disabledDepth == 0) {
            ui.style.text = ui.enabledText;
        }
    }

    void Context::TextDisabled(std::string_view text) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return;
        }
        const Vector2f min = ui.ItemRect(ui.MeasureText(text));
        ui.panel->content.AddText(min, text, ui.style.fontSize, ui.style.textDisabled);
    }

    void Context::LabelText(std::string_view label, std::string_view text) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return;
        }
        const auto [fieldMin, fieldMax] = ui.LabeledRow(label);
        ui.ClippedText({fieldMin.x + ui.style.framePadding.x, fieldMin.y + ui.style.framePadding.y}, fieldMax.x, text,
                       ui.style.text);
    }

    bool Context::LabelButton(std::string_view label, std::string_view text, bool highlighted) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return false;
        }
        const Style& style = ui.style;
        const auto [min, max] = ui.LabeledRow(label);
        const Impl::Interaction interaction = ui.Behavior(ui.GetId(label), min, max);
        const LinearColor color = interaction.held && interaction.hovered ? style.buttonActive
                                : interaction.hovered                     ? style.buttonHovered
                                                                          : style.button;
        ui.FrameRect(min, max, color);
        if (highlighted) {
            ui.panel->content.AddRoundedRectOutline(min, max, style.checkMark, style.frameRounding, 1.5f);
        }
        ui.ClippedText(min + style.framePadding, max.x - style.framePadding.x, text, style.text);
        return interaction.clicked;
    }

    void Context::Heading(std::string_view text, Icon icon) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return;
        }
        const Style& style = ui.style;
        const FontRef font = ui.TitleFont();
        const float size = std::round(ui.TitleTextSize(1.45f));
        const float iconSize = icon != Icon::None ? size : 0.0f;
        const float gap = iconSize > 0.0f ? std::round(style.fontSize * 0.5f) : 0.0f;
        const Vector2f textSize = DrawList::MeasureText(*font.font, text, size);
        const float height = std::max(textSize.y, iconSize);
        const Vector2f min = ui.ItemRect({iconSize + gap + textSize.x, height}, style.itemSpacing * 2.0f);
        if (iconSize > 0.0f) {
            DrawIcon(ui.panel->content, icon, {min.x, std::round(min.y + 0.5f * (height - iconSize))}, iconSize, style.text);
        }
        ui.panel->content.AddText(font, {min.x + iconSize + gap, std::round(min.y + 0.5f * (height - textSize.y))}, text, size,
                                  style.text);
    }

    void Context::TitleLine(std::string_view title, Icon icon, std::string_view detail) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return;
        }
        const Style& style = ui.style;
        const float height = ui.FrameHeight();
        const Vector2f min = ui.ItemRect({ui.RowWidth(), height});
        const float maxX = min.x + ui.RowWidth();
        const float iconSize = icon != Icon::None ? std::round(style.fontSize * 1.15f) : 0.0f;
        const float centerY = min.y + height * 0.5f;
        DrawList& list = ui.panel->content;
        float x = min.x;
        if (iconSize > 0.0f) {
            DrawIcon(list, icon, {x, std::round(centerY - iconSize * 0.5f)}, iconSize, style.text);
            x += iconSize + std::round(style.fontSize * 0.45f);
        }
        const float textY = std::round(centerY - ui.LineHeight() * 0.5f);
        float titleEnd = maxX;
        if (!detail.empty()) {
            const float detailWidth = ui.MeasureText(detail).x;
            // Le détail cède la place au titre dans un panneau étroit.
            if (detailWidth < (maxX - x) * 0.5f) {
                ui.ClippedText({maxX - detailWidth, textY}, maxX, detail, style.textDisabled);
                titleEnd = maxX - detailWidth - style.itemSpacing * 2.0f;
            }
        }
        ui.ClippedText({x, textY}, titleEnd, title, style.text);
    }

    void Context::SectionTitle(std::string_view text) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return;
        }
        const Style& style = ui.style;
        // Plus d'air au-dessus qu'entre deux réglages : les groupes se détachent sans cadre autour.
        if (!ui.sameLine && ui.cursorY > ui.contentMin.y) {
            ui.cursorY += 2.0f * style.itemSpacing;
        }
        const float lineGap = std::round(style.itemSpacing * 0.8f);
        const FontRef font = ui.TitleFont();
        const float size = ui.TitleTextSize();
        const float height = font.font->GetLineHeight() * size;
        const Vector2f min = ui.ItemRect({ui.RowWidth(), height + lineGap + 1.0f}, style.itemSpacing * 1.5f);
        ui.panel->content.AddText(font, min, text, size, style.checkMark);
        const float y = min.y + height + lineGap;
        ui.panel->content.AddRect({min.x, y}, {min.x + ui.RowWidth(), y + 1.0f}, style.separator);
    }

    void Context::Impl::WrappedText(std::string_view text, float size, LinearColor color) {
        const float lineHeight = font.GetLineHeight() * size;
        const float width = std::max(1.0f, RowWidth());
        DrawList& list = panel->content;
        // Coupe aux espaces, mot par mot, sans copier le texte : appelée deux fois (compter les lignes, puis dessiner).
        const auto forEachLine = [&](auto&& draw) {
            std::size_t start = 0;
            while (start < text.size()) {
                std::size_t end = text.size();
                if (list.MeasureText(text.substr(start), size).x > width) {
                    std::size_t lastFit = std::string_view::npos;
                    for (std::size_t space = text.find(' ', start); space != std::string_view::npos;
                         space = text.find(' ', space + 1)) {
                        if (list.MeasureText(text.substr(start, space - start), size).x > width) {
                            break;
                        }
                        lastFit = space;
                    }
                    if (lastFit != std::string_view::npos) {
                        end = lastFit; // sinon un mot plus large que la zone : ligne entière, découpée
                    }
                }
                draw(text.substr(start, end - start));
                start = end + 1;
            }
        };
        int lines = 0;
        forEachLine([&](std::string_view) { ++lines; });
        const Vector2f min = ItemRect({width, static_cast<float>(lines) * lineHeight});
        float y = min.y;
        forEachLine([&](std::string_view line) {
            list.AddText({min.x, y}, line, size, color);
            y += lineHeight;
        });
    }

    void Context::HelpText(std::string_view text) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return;
        }
        // Collée au réglage qu'elle explique, plutôt qu'à mi-chemin du suivant.
        if (!ui.sameLine && ui.cursorY > ui.contentMin.y) {
            ui.cursorY = std::min(ui.cursorY, ui.lastItemMax.y + 2.0f);
        }
        ui.WrappedText(text, std::round(ui.style.fontSize * 0.87f), ui.style.textDisabled);
    }

    void Context::Paragraph(std::string_view text) {
        if (m_impl->panel) {
            m_impl->WrappedText(text, m_impl->style.fontSize, m_impl->style.text);
        }
    }

    bool Context::Button(std::string_view label) {
        return Button(label, Icon::None);
    }

    bool Context::Button(std::string_view label, Icon icon, bool fullWidth) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return false;
        }
        const Style& style = ui.style;
        const std::string_view visible = VisibleLabel(label);
        const float iconSize = icon != Icon::None ? std::round(style.fontSize * 0.9f) : 0.0f;
        const FontRef font = ui.TitleFont();
        const float textSize = ui.TitleTextSize();
        const Vector2f text = DrawList::MeasureText(*font.font, visible, textSize);
        const float gap = iconSize > 0.0f && !visible.empty() ? style.framePadding.x * 0.75f : 0.0f;
        const float contentWidth = iconSize + gap + text.x;
        const Vector2f size{fullWidth ? ui.RowWidth() : contentWidth + 2.0f * style.framePadding.x, ui.FrameHeight()};
        const Vector2f min = ui.ItemRect(size);
        const Vector2f max = min + size;
        const Impl::Interaction interaction = ui.ButtonBox(ui.GetId(label), min, max, ui.accentButton);
        const float left = fullWidth ? std::round(0.5f * (min.x + max.x - contentWidth)) : min.x + style.framePadding.x;
        if (iconSize > 0.0f) {
            DrawIcon(ui.panel->content, icon, {left, std::round(0.5f * (min.y + max.y - iconSize))}, iconSize, style.text);
        }
        ui.panel->content.AddText(font, {left + iconSize + gap, min.y + 0.5f * (size.y - text.y)}, visible, textSize, style.text);
        return interaction.clicked;
    }

    bool Context::AccentButton(std::string_view label) {
        return Tab(label, Icon::None, m_impl->disabledDepth == 0);
    }

    bool Context::Tab(std::string_view label, Icon icon, bool selected) {
        Impl& ui = *m_impl;
        if (!ui.panel || !selected) {
            return Button(label, icon);
        }
        ui.accentButton = true;
        const LinearColor text = std::exchange(ui.style.text, ui.style.accentText);
        const bool clicked = Button(label, icon);
        ui.style.text = text;
        ui.accentButton = false;
        return clicked;
    }

    bool Context::TintedButton(std::string_view label, Math::LinearColor color) {
        Impl& ui = *m_impl;
        if (ui.disabledDepth > 0) {
            return Button(label);
        }
        Style& style = ui.style;
        const std::array kept{style.text, style.button, style.buttonHovered, style.buttonActive, style.relief.outline};
        style.text = color;
        style.button = Impl::Faded(color, 0.10f);
        style.buttonHovered = Impl::Faded(color, 0.24f);
        style.buttonActive = Impl::Faded(color, 0.06f);
        style.relief.outline = Impl::Faded(color, 0.6f);
        const bool clicked = Button(label);
        style.text = kept[0];
        style.button = kept[1];
        style.buttonHovered = kept[2];
        style.buttonActive = kept[3];
        style.relief.outline = kept[4];
        return clicked;
    }

    void Context::BeginCard(std::string_view label, bool sunken) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return;
        }
        const Style& style = ui.style;
        ui.OpenCard(ui.GetId(label), style.panelPadding * 0.75f, [&](Vector2f min, Vector2f max) {
            if (sunken) {
                ui.Hollow(min, max, style.frame, style.frameRounding);
            } else {
                ui.Raised(min, max, style.card);
            }
        });
    }

    void Context::EndCard() {
        Impl& ui = *m_impl;
        if (!ui.panel || ui.cardStack.empty()) {
            return;
        }
        const Impl::CardFrame card = ui.cardStack.back();
        ui.cardStack.pop_back();
        const float contentEnd = ui.cursorY > ui.contentMin.y ? ui.cursorY - ui.lastSpacing : ui.cursorY;
        const float height = contentEnd + ui.style.panelPadding * 0.75f - card.min.y;
        ui.cardHeights[card.id] = height;
        ui.idStack.pop_back();
        ui.RestoreLayout(card.parent);
        // La carte entière est le dernier widget.
        ui.lastItemMin = card.min;
        ui.lastItemMax = card.min + Vector2f{card.width, height};
        ui.lastSpacing = ui.style.itemSpacing;
        ui.cursorY = ui.lastItemMax.y + ui.lastSpacing;
    }

    void Context::BeginSection(std::string_view title, std::optional<Math::LinearColor> color) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return;
        }
        const Style& style = ui.style;
        const FontRef font = ui.TitleFont();
        const float textSize = ui.TitleTextSize();
        const float textHeight = font.font->GetLineHeight() * textSize;
        const float band = std::round(textHeight + style.framePadding.y);
        const LinearColor accent = color.value_or(style.checkMark);
        ui.OpenCard(ui.GetId(title), band + style.panelPadding * 0.75f, [&](Vector2f min, Vector2f max) {
            DrawList& list = ui.panel->content;
            list.AddRect(min, max, color ? Impl::Faded(accent, 0.03f) : style.card);
            list.AddRoundedRect(min, {max.x, min.y + band}, Impl::Faded(accent, 0.05f), Impl::Faded(accent, 0.13f), 0.0f);
            list.AddRectOutline(min, max, Impl::Faded(accent, 0.30f));
            // Équerres aux quatre coins, plus vives que le contour.
            const float arm = std::round(style.fontSize * 0.6f);
            for (const Vector2f corner : {min, Vector2f{max.x, min.y}, Vector2f{min.x, max.y}, max}) {
                const Vector2f inward{corner.x == min.x ? 1.0f : -1.0f, corner.y == min.y ? 1.0f : -1.0f};
                for (const Vector2f reach : {Vector2f{arm, 2.0f}, Vector2f{2.0f, arm}}) {
                    const Vector2f end{corner.x + inward.x * reach.x, corner.y + inward.y * reach.y};
                    list.AddRect({std::min(corner.x, end.x), std::min(corner.y, end.y)},
                                 {std::max(corner.x, end.x), std::max(corner.y, end.y)}, accent);
                }
            }
            list.AddText(font, {min.x + style.panelPadding, min.y + 0.5f * (band - textHeight)}, VisibleLabel(title), textSize, accent);
        });
    }

    void Context::EndSection() {
        EndCard();
    }

    void Context::TaskRow(std::string_view text, std::string_view value, TaskState state, Math::LinearColor color) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return;
        }
        const Style& style = ui.style;
        const float height = ui.LineHeight();
        const float width = ui.RowWidth();
        const Vector2f min = ui.ItemRect({width, height});
        DrawList& list = ui.panel->content;
        const bool active = state == TaskState::Active;
        const float side = std::round(style.fontSize * 0.9f);
        const Vector2f box{min.x, std::round(min.y + 0.5f * (height - side))};
        const LinearColor mark = active ? color : style.textDisabled;
        list.AddRectOutline(box, box + Vector2f{side, side}, mark, 1.5f);
        if (active) {
            const Vector2f inset{side * 0.3f, side * 0.3f};
            list.AddRect(box + inset, box + Vector2f{side, side} - inset, mark);
        } else if (state == TaskState::Done) {
            list.AddLine(box + Vector2f{side * 0.22f, side * 0.5f}, box + Vector2f{side * 0.42f, side * 0.72f}, mark, 2.0f);
            list.AddLine(box + Vector2f{side * 0.42f, side * 0.72f}, box + Vector2f{side * 0.8f, side * 0.25f}, mark, 2.0f);
        }
        const float valueX = min.x + width - ui.MeasureText(value).x;
        ui.ClippedText({min.x + side + style.itemSpacing, min.y}, valueX - style.itemSpacing, text, active ? style.text : style.textDisabled);
        list.AddText({valueX, min.y}, value, style.fontSize, mark);
    }

    DrawList* Context::Canvas(Math::Vector2f size, Rect& area) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return nullptr;
        }
        area.min = ui.ItemRect({size.x > 0.0f ? size.x : ui.RowWidth(), size.y});
        area.max = area.min + Vector2f{size.x > 0.0f ? size.x : ui.RowWidth(), size.y};
        return &ui.panel->content;
    }

    void Context::Stat(std::string_view label, std::string_view value, std::optional<Math::LinearColor> color) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return;
        }
        const Style& style = ui.style;
        const FontRef font = ui.TitleFont();
        const float valueSize = ui.TitleTextSize(1.15f);
        const Vector2f valueExtent = DrawList::MeasureText(*font.font, value, valueSize);
        const float height = std::max(ui.LineHeight(), valueExtent.y);
        const Vector2f min = ui.ItemRect({ui.RowWidth(), height});
        const float valueX = min.x + ui.RowWidth() - valueExtent.x;
        ui.ClippedText({min.x, min.y + 0.5f * (height - ui.LineHeight())}, valueX - style.itemSpacing, label, style.textDisabled);
        ui.panel->content.AddText(font, {valueX, min.y + 0.5f * (height - valueExtent.y)}, value, valueSize, color.value_or(style.text));
    }

    void Context::ProgressBar(float fraction) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return;
        }
        const Style& style = ui.style;
        const float height = std::round(style.fontSize * 0.55f);
        const Vector2f min = ui.ItemRect({ui.RowWidth(), height});
        const Vector2f max = min + Vector2f{ui.RowWidth(), height};
        const float rounding = height * 0.5f;
        ui.Hollow(min, max, style.frame, rounding);
        fraction = std::clamp(fraction, 0.0f, 1.0f);
        if (fraction > 0.0f) {
            const Vector2f end{min.x + std::max(height, (max.x - min.x) * fraction), max.y}; // jamais moins qu'un rond
            ui.panel->content.AddRoundedRect(min, end, style.checkMark, Impl::Darkened(style.checkMark, style.relief.gradient), rounding);
        }
    }

    bool Context::ActionRow(std::string_view name, std::string_view detail, std::string_view button, bool accent) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return false;
        }
        const Style& style = ui.style;
        const bool onCard = ui.cardStack.empty();
        const Vector2f padding = onCard ? Vector2f{style.panelPadding, style.panelPadding * 0.75f} : Vector2f{};
        const float detailSize = std::round(style.fontSize * 0.87f);
        const float detailHeight = detail.empty() ? 0.0f : ui.font.GetLineHeight() * detailSize;
        const float textHeight = ui.LineHeight() + detailHeight;
        const Vector2f size{ui.RowWidth(), std::max(textHeight, ui.FrameHeight()) + 2.0f * padding.y};
        const Vector2f min = ui.ItemRect(size);
        const Vector2f max = min + size;
        if (onCard) {
            ui.Raised(min, max, style.card);
        }

        const FontRef font = ui.TitleFont();
        const float buttonTextSize = ui.TitleTextSize();
        const Vector2f buttonText = DrawList::MeasureText(*font.font, button, buttonTextSize);
        const Vector2f buttonSize{buttonText.x + 2.0f * style.framePadding.x, ui.FrameHeight()};
        const Vector2f buttonMin{max.x - padding.x - buttonSize.x, std::round(min.y + 0.5f * (size.y - buttonSize.y))};
        const bool enabled = ui.disabledDepth == 0;
        const bool clicked = enabled && ui.ButtonBox(ui.GetId(name), buttonMin, buttonMin + buttonSize, accent).clicked;
        const LinearColor buttonColor = !enabled ? style.textDisabled : accent ? style.accentText : style.text;
        ui.panel->content.AddText(font, {buttonMin.x + style.framePadding.x, buttonMin.y + 0.5f * (buttonSize.y - buttonText.y)}, button,
                                  buttonTextSize, buttonColor);

        // Le nom reste lisible quand l'action ne l'est pas.
        const LinearColor nameColor = enabled ? style.text : ui.enabledText;
        const float textX = min.x + padding.x;
        const float textY = min.y + 0.5f * (size.y - textHeight);
        const float textEnd = buttonMin.x - style.itemSpacing;
        ui.ClippedText({textX, textY}, textEnd, VisibleLabel(name), nameColor);
        if (!detail.empty()) {
            ui.panel->content.SetClipRect({std::max(textX, ui.clipMin.x), ui.clipMin.y}, {std::min(textEnd, ui.clipMax.x), ui.clipMax.y});
            ui.panel->content.AddText({textX, textY + ui.LineHeight()}, detail, detailSize, style.textDisabled);
            ui.RestorePanelClip();
        }
        return clicked;
    }

    bool Context::Selectable(std::string_view label, Icon icon, bool selected) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return false;
        }
        const Style& style = ui.style;
        // Lignes serrées, comme une liste.
        const Vector2f size{ui.RowWidth(), ui.FrameHeight() + 2.0f};
        const Vector2f min = ui.ItemRect(size, 1.0f);
        const Vector2f max = min + size;
        const Impl::Interaction interaction = ui.Behavior(ui.GetId(label), min, max);
        if (selected || interaction.hovered) {
            if (selected) {
                ui.Raised(min, max, style.selection);
            } else {
                ui.FrameRect(min, max, interaction.held ? style.buttonActive : style.frameHovered);
            }
        }
        float x = min.x + style.framePadding.x;
        if (icon != Icon::None) {
            const float iconSize = std::round(style.fontSize);
            DrawIcon(ui.panel->content, icon, {x, std::round(0.5f * (min.y + max.y - iconSize))}, iconSize, style.text);
            x += iconSize + style.framePadding.x;
        }
        ui.ClippedText({x, min.y + style.framePadding.y + 1.0f}, max.x - style.framePadding.x, VisibleLabel(label), style.text);
        return interaction.clicked;
    }

    int Context::Breadcrumb(std::string_view id, std::span<const std::string> segments) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return -1;
        }
        const Style& style = ui.style;
        // Chevron dessiné en traits : la police n'a que le Latin-1, sans « › ».
        const float separatorWidth = std::round(style.fontSize * 0.7f);
        float width = 0.0f;
        for (const std::string& segment : segments) {
            width += ui.MeasureText(segment).x + 2.0f * style.framePadding.x * 0.5f + separatorWidth;
        }
        const Vector2f min = ui.ItemRect({std::min(width, ui.RowWidth()), ui.FrameHeight()});
        const WidgetId base = ui.GetId(id);
        int clicked = -1;
        float x = min.x;
        for (std::size_t i = 0; i < segments.size(); ++i) {
            const float padding = style.framePadding.x * 0.5f;
            const Vector2f segmentMin{x, min.y};
            const Vector2f segmentMax{x + ui.MeasureText(segments[i]).x + 2.0f * padding, min.y + ui.FrameHeight()};
            const bool last = i + 1 == segments.size();
            const Impl::Interaction interaction = ui.Behavior(Hash(base, &i, sizeof(i)), segmentMin, segmentMax);
            if (interaction.hovered && !last) {
                ui.FrameRect(segmentMin, segmentMax, style.frameHovered);
            }
            if (interaction.clicked && !last) {
                clicked = static_cast<int>(i);
            }
            ui.ClippedText({segmentMin.x + padding, min.y + style.framePadding.y}, ui.contentMaxX, segments[i],
                           last || interaction.hovered ? style.text : style.textDisabled);
            x = segmentMax.x;
            if (!last) {
                const float centerX = x + 0.5f * separatorWidth;
                const float centerY = min.y + 0.5f * ui.FrameHeight();
                const float half = std::round(style.fontSize * 0.2f);
                ui.panel->content.AddLine({centerX - half * 0.5f, centerY - half}, {centerX + half * 0.5f, centerY},
                                          style.textDisabled, 1.5f);
                ui.panel->content.AddLine({centerX + half * 0.5f, centerY}, {centerX - half * 0.5f, centerY + half},
                                          style.textDisabled, 1.5f);
                x += separatorWidth;
            }
        }
        // Le rectangle du dernier widget couvre tout le chemin (SameLine, info-bulle).
        ui.lastItemMax.x = std::max(ui.lastItemMax.x, x);
        return clicked;
    }

    bool Context::ToggleButton(std::string_view label, Icon icon, bool& value) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return false;
        }
        const Style& style = ui.style;
        const std::string_view visible = VisibleLabel(label);
        const float iconSize = icon != Icon::None ? std::round(style.fontSize * 0.9f) : 0.0f;
        const float gap = iconSize > 0.0f && !visible.empty() ? style.framePadding.x * 0.75f : 0.0f;
        const Vector2f size{iconSize + gap + ui.MeasureText(visible).x + 2.0f * style.framePadding.x, ui.FrameHeight()};
        const Vector2f min = ui.ItemRect(size);
        const Vector2f max = min + size;
        const Impl::Interaction interaction = ui.Behavior(ui.GetId(label), min, max);
        if (interaction.clicked) {
            value = !value;
        }
        // Enfoncé : couleur des boutons et liseré d'accent ; relâché : fond des champs, texte grisé.
        const LinearColor color = interaction.held && interaction.hovered ? style.buttonActive
                                : interaction.hovered                     ? style.buttonHovered
                                : value                                   ? style.button
                                                                          : style.frame;
        ui.FrameRect(min, max, color);
        if (value) {
            ui.panel->content.AddRoundedRectOutline(min, max, style.checkMark, style.frameRounding);
        }
        if (iconSize > 0.0f) {
            DrawIcon(ui.panel->content, icon, {min.x + style.framePadding.x, std::round(0.5f * (min.y + max.y - iconSize))},
                     iconSize, style.text);
        }
        ui.panel->content.AddText({min.x + style.framePadding.x + iconSize + gap, min.y + style.framePadding.y}, visible,
                                  style.fontSize, value ? style.text : style.textDisabled);
        return interaction.clicked;
    }

    void Context::SetItemTooltip(std::string_view text) {
        Impl& ui = *m_impl;
        if (!ui.panel || text.empty() || ui.activeId != 0 || ui.openMenu != 0
            || !ui.IsMouseOver(ui.lastBehaviorMin, ui.lastBehaviorMax)) {
            return;
        }
        // Widget sans identifiant (texte d'une barre) : reconnu à son texte.
        const WidgetId id = ui.lastBehaviorId != 0 ? ui.lastBehaviorId : Hash(ui.idStack.back(), text);
        if (id != ui.tooltipId) {
            ui.tooltipId = id;
            ui.tooltipSince = ui.time;
        }
        ui.tooltipSeen = true;
        constexpr double Delay = 0.5; // secondes immobile sur le widget avant l'info-bulle
        if (ui.time - ui.tooltipSince >= Delay) {
            ui.tooltipText = text;
        }
    }

    Context::TileResult Context::Tile(std::string_view label, Icon icon, std::string_view badge, LinearColor badgeColor,
                                      bool selected, float width, const TextureInfo* image) {
        Impl& ui = *m_impl;
        TileResult result;
        if (!ui.panel) {
            return result;
        }
        const Style& style = ui.style;
        const WidgetId id = ui.GetId(label);
        // De haut en bas : l'icône (à l'échelle de la vignette : 48 pixels pour 84 de large), la bande du type, le nom.
        const float side = std::max(16.0f, std::round(width * 0.57f));
        const float bandHeight = ui.LineHeight() + 2.0f;
        const float nameTop = 4.0f + side + 3.0f + bandHeight + 5.0f;
        const float height = nameTop + ui.LineHeight() + 4.0f;
        const Vector2f min = ui.ItemRect({width, height});
        const Vector2f max = min + Vector2f{width, height};
        const Impl::Interaction interaction = ui.Behavior(id, min, max);
        if (interaction.clicked) {
            result.clicked = true;
            result.doubleClicked = ui.lastClickId == id && ui.time - ui.lastClickTime < 0.35;
            ui.lastClickId = result.doubleClicked ? 0 : id;
            ui.lastClickTime = ui.time;
        }

        DrawList& list = ui.panel->content;
        if (selected) {
            list.AddRect(min, max, style.selection);
        } else if (interaction.hovered) {
            list.AddRect(min, max, style.frame);
        }
        const float centerX = std::floor(min.x + width * 0.5f);
        const float x0 = centerX - side * 0.5f;
        const float y0 = min.y + 4.0f;
        const float y1 = y0 + side;
        if (image && image->size.x > 0 && image->size.y > 0) {
            // Icône fournie (celle du système) : dans le carré, proportions gardées, jamais agrandie au-delà de 1:1
            // tant qu'elle tient (une icône de 48 reste nette).
            const float scale = std::min(side / static_cast<float>(std::max(image->size.x, image->size.y)), 1.0f);
            const Vector2f size{std::floor(static_cast<float>(image->size.x) * scale), std::floor(static_cast<float>(image->size.y) * scale)};
            const Vector2f at{std::floor(centerX - size.x * 0.5f), std::floor(y0 + (side - size.y) * 0.5f)};
            list.AddImage(at, at + size, image->id, {1.0f, 1.0f, 1.0f}, image->uvMin, image->uvMax);
        } else {
            DrawIcon(list, icon, {x0, y0}, side, style.text);
        }
        // Bande du type : « 3D », « Image »..., à la largeur du texte.
        if (!badge.empty()) {
            const Vector2f badgeSize = ui.MeasureText(badge);
            const float bandWidth = std::min(width - 2.0f, std::max(badgeSize.x + 10.0f, 30.0f));
            const Vector2f bandMin{std::floor(centerX - bandWidth * 0.5f), y1 + 3.0f};
            const Vector2f bandMax{bandMin.x + bandWidth, bandMin.y + bandHeight};
            list.AddRect(bandMin, bandMax, badgeColor);
            // Texte clair : les bandes sont foncées, quel que soit le thème.
            ui.ClippedText({std::max(bandMin.x + 2.0f, centerX - badgeSize.x * 0.5f), (bandMin.y + bandMax.y - badgeSize.y) * 0.5f},
                           bandMax.x - 2.0f, badge, LinearColor::FromSrgb8(240, 240, 242), bandMin.x);
        }

        // Nom centré, raccourci par « ... » s'il ne tient pas.
        std::string name(VisibleLabel(label));
        const float room = width - 4.0f;
        if (ui.MeasureText(name).x > room) {
            while (!name.empty() && ui.MeasureText(name + "...").x > room) {
                name.erase(PreviousBoundary(name, name.size()));
            }
            name += "...";
        }
        const float nameWidth = ui.MeasureText(name).x;
        ui.ClippedText({min.x + std::max(2.0f, (width - nameWidth) * 0.5f), min.y + nameTop}, max.x - 2.0f, name, style.text,
                       min.x);
        return result;
    }

    namespace {
        // Colonnes de ListHeader / ListRow qui tiennent dans width, en gardant au nom huit fois la taille du texte.
        std::size_t VisibleColumns(std::span<const Context::ListColumn> columns, float width, const Style& style) {
            float used = 0.0f;
            std::size_t count = 0;
            for (const Context::ListColumn& column : columns) {
                if (width - used - column.width < 8.0f * style.fontSize) {
                    break;
                }
                used += column.width;
                ++count;
            }
            return count;
        }
    }

    void Context::ListHeader(std::string_view name, std::span<const ListColumn> columns) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return;
        }
        const Style& style = ui.style;
        const Vector2f size{ui.RowWidth(), ui.FrameHeight()};
        const Vector2f min = ui.ItemRect(size, 1.0f);
        const Vector2f max = min + size;
        const std::size_t shown = VisibleColumns(columns, size.x, style);
        float right = max.x;
        for (std::size_t i = shown; i-- > 0;) {
            right -= columns[i].width;
        }
        const float y = min.y + style.framePadding.y;
        ui.ClippedText({min.x + style.framePadding.x, y}, right - style.framePadding.x, name, style.textDisabled);
        float x = right;
        for (std::size_t i = 0; i < shown; ++i) {
            ui.ClippedText({x + style.framePadding.x, y}, x + columns[i].width - style.framePadding.x, columns[i].text,
                           style.textDisabled);
            x += columns[i].width;
        }
        ui.panel->content.AddRect({min.x, max.y - 1.0f}, max, style.separator);
    }

    Context::TileResult Context::ListRow(std::string_view label, Icon icon, std::span<const ListColumn> columns, bool selected,
                                         const TextureInfo* image) {
        Impl& ui = *m_impl;
        TileResult result;
        if (!ui.panel) {
            return result;
        }
        const Style& style = ui.style;
        const WidgetId id = ui.GetId(label);
        // Lignes serrées, comme Selectable.
        const Vector2f size{ui.RowWidth(), ui.FrameHeight() + 2.0f};
        const Vector2f min = ui.ItemRect(size, 1.0f);
        const Vector2f max = min + size;
        const Impl::Interaction interaction = ui.Behavior(id, min, max);
        if (interaction.clicked) {
            result.clicked = true;
            result.doubleClicked = ui.lastClickId == id && ui.time - ui.lastClickTime < 0.35;
            ui.lastClickId = result.doubleClicked ? 0 : id;
            ui.lastClickTime = ui.time;
        }
        if (selected || interaction.hovered) {
            ui.FrameRect(min, max, selected ? style.selection : style.frameHovered);
        }
        const std::size_t shown = VisibleColumns(columns, size.x, style);
        float right = max.x;
        for (std::size_t i = shown; i-- > 0;) {
            right -= columns[i].width;
        }
        float x = min.x + style.framePadding.x;
        const float iconSize = std::round(style.fontSize);
        const float iconTop = std::round(0.5f * (min.y + max.y - iconSize));
        if (image && image->size.x > 0 && image->size.y > 0) {
            const float scale = iconSize / static_cast<float>(std::max(image->size.x, image->size.y));
            const Vector2f imageSize{std::round(static_cast<float>(image->size.x) * scale), std::round(static_cast<float>(image->size.y) * scale)};
            const Vector2f at{std::floor(x + (iconSize - imageSize.x) * 0.5f), std::floor(iconTop + (iconSize - imageSize.y) * 0.5f)};
            ui.panel->content.AddImage(at, at + imageSize, image->id, {1.0f, 1.0f, 1.0f}, image->uvMin, image->uvMax);
        } else {
            DrawIcon(ui.panel->content, icon, {x, iconTop}, iconSize, style.text);
        }
        x += iconSize + style.framePadding.x;
        const float textY = min.y + style.framePadding.y + 1.0f;
        ui.ClippedText({x, textY}, right - style.framePadding.x, VisibleLabel(label), style.text);
        float column = right;
        for (std::size_t i = 0; i < shown; ++i) {
            ui.ClippedText({column + style.framePadding.x, textY}, column + columns[i].width - style.framePadding.x,
                           columns[i].text, style.textDisabled);
            column += columns[i].width;
        }
        return result;
    }

    float Context::TakeWheel() {
        return std::exchange(m_impl->wheel, 0.0f);
    }

    bool Context::Tab(std::string_view label, bool selected) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return false;
        }
        const Style& style = ui.style;
        const std::string_view visible = VisibleLabel(label);
        const Vector2f size{ui.MeasureText(visible).x + 2.0f * style.framePadding.x + 8.0f, ui.FrameHeight()};
        const Vector2f min = ui.ItemRect(size, 0.0f);
        const Vector2f max = min + size;
        const Impl::Interaction interaction = ui.Behavior(ui.GetId(label), min, max);

        // Même allure que les onglets des zones ancrées : fond du contenu et trait d'accent pour l'onglet affiché.
        if (selected) {
            ui.panel->content.AddRect(min, max, style.frameActive);
            ui.panel->content.AddRect(min, {max.x, min.y + 2.0f}, style.checkMark);
        } else if (interaction.hovered) {
            ui.panel->content.AddRect(min, max, style.frameHovered);
        }
        ui.panel->content.AddText({min.x + style.framePadding.x + 4.0f, min.y + style.framePadding.y}, visible,
                                  style.fontSize, selected ? style.text : style.textDisabled);
        return interaction.clicked;
    }

    float Context::GetIconTabWidth() const {
        // Carré d'un onglet, marges de la zone (BeginChild) de chaque côté et place de sa barre de défilement, comptée
        // même sans barre : sinon, quand la barre paraît, les onglets rétrécissent, la colonne n'a plus besoin de
        // défiler, la barre disparaît, les onglets regrandissent... et les icônes sautent d'une image à l'autre.
        return m_impl->ToolBarHeight() + 8.0f + 8.0f;
    }

    bool Context::IconTab(std::string_view label, Icon icon, bool selected) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return false;
        }
        const Style& style = ui.style;
        const float side = std::max(1.0f, std::min(ui.RowWidth(), ui.ToolBarHeight()));
        const Vector2f min = ui.ItemRect({side, side}, 2.0f);
        const Vector2f max = min + Vector2f{side, side};
        const Impl::Interaction interaction = ui.Behavior(ui.GetId(label), min, max);

        // Comme les onglets en rangée : fond plus clair et trait d'accent (ici à gauche) pour l'onglet affiché.
        if (selected) {
            ui.FrameRect(min, max, style.frameActive);
            ui.panel->content.AddRect(min, {min.x + 2.0f, max.y}, style.checkMark);
        } else if (interaction.hovered) {
            ui.FrameRect(min, max, style.frameHovered);
        }
        const float iconSize = std::round(side * 0.6f);
        const float offset = std::round(0.5f * (side - iconSize));
        DrawIcon(ui.panel->content, icon, min + Vector2f{offset, offset}, iconSize, style.text);
        SetItemTooltip(VisibleLabel(label));
        return interaction.clicked;
    }

    bool Context::Checkbox(std::string_view label, bool& value) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return false;
        }
        const Style& style = ui.style;
        const std::string_view visible = VisibleLabel(label);
        const float box = ui.FrameHeight();
        const float labelWidth = visible.empty() ? 0.0f : 2.0f * style.itemSpacing + ui.MeasureText(visible).x;
        const Vector2f min = ui.ItemRect({box + labelWidth, box});
        // Toute la ligne est cliquable, libellé compris.
        const Impl::Interaction interaction = ui.Behavior(ui.GetId(label), min, min + Vector2f{box + labelWidth, box});
        if (interaction.clicked) {
            value = !value;
        }

        DrawList& list = ui.panel->content;
        // Cochée : remplie de la couleur d'accent, coche claire.
        const float inset = std::round(box * 0.1f);
        const Vector2f boxMin = min + Vector2f{inset, inset};
        const Vector2f boxMax = min + Vector2f{box - inset, box - inset};
        if (value) {
            const LinearColor accent = interaction.hovered ? LinearColor{style.checkMark.r * 1.15f, style.checkMark.g * 1.15f,
                                                                         style.checkMark.b * 1.15f, style.checkMark.a}
                                                           : style.checkMark;
            list.AddRoundedRect(boxMin, boxMax, accent, style.frameRounding);
            const float side = boxMax.x - boxMin.x;
            const float thickness = std::max(2.0f, side * 0.13f);
            const auto at = [&](float x, float y) { return boxMin + Vector2f{side * x, side * y}; };
            const LinearColor mark = LinearColor::FromSrgb8(255, 255, 255);
            list.AddLine(at(0.2f, 0.52f), at(0.42f, 0.74f), mark, thickness);
            list.AddLine(at(0.40f, 0.74f), at(0.8f, 0.28f), mark, thickness);
        } else {
            // Fond des boutons : la case se voit sur le fond des panneaux, plus foncé que les champs.
            list.AddRoundedRect(boxMin, boxMax, interaction.hovered ? style.buttonHovered : style.button, style.frameRounding);
        }
        if (!visible.empty()) {
            list.AddText({min.x + box + 2.0f * style.itemSpacing, min.y + style.framePadding.y}, visible, style.fontSize,
                         style.text);
        }
        return interaction.clicked;
    }

    bool Context::Choice(std::string_view label, int& index, std::span<const std::string_view> options) {
        Impl& ui = *m_impl;
        if (!ui.panel || options.empty() || ui.menuParent) {
            return false;
        }
        const Style& style = ui.style;
        const WidgetId id = ui.GetId(label);
        const WidgetId popupId = Hash(id, "#liste");
        const auto [min, max] = ui.LabeledRow(label);
        const Impl::Interaction interaction = ui.Behavior(id, min, max);
        if (interaction.clicked) {
            ui.openMenu = popupId; // un clic sur le champ quand la liste est ouverte la referme (BeginFrame)
        }
        const bool open = ui.openMenu == popupId;
        const int count = static_cast<int>(options.size());

        DrawList& list = ui.panel->content;
        list.AddRoundedRect(min, max, open || (interaction.held && interaction.hovered) ? style.frameActive
                               : interaction.hovered                               ? style.frameHovered
                                                                                   : style.frame,
                            style.frameRounding);
        const std::string_view text = index >= 0 && index < count ? options[static_cast<std::size_t>(index)] : "?";
        const float arrow = style.fontSize * 0.35f;
        ui.ClippedText(min + style.framePadding, max.x - arrow - 2.0f * style.framePadding.x, text, style.text);
        // Pointe vers le bas : une liste s'ouvre.
        const float x = max.x - style.framePadding.x - arrow;
        const float centerY = (min.y + max.y) * 0.5f;
        list.AddTriangle({x, centerY - arrow * 0.3f}, {x + arrow, centerY - arrow * 0.3f}, {x + arrow * 0.5f, centerY + arrow * 0.4f},
                         style.text);
        if (!open) {
            return false;
        }

        // La liste, sous le champ : la valeur en cours est surlignée.
        bool changed = false;
        ui.BeginPopup(popupId, {min.x, max.y}, max.x - min.x);
        for (int i = 0; i < count; ++i) {
            PushId(static_cast<std::uint64_t>(i)); // deux options de même nom restent distinctes
            if (i == index) {
                const Vector2f rowMin{ui.contentMin.x, ui.cursorY};
                ui.panel->content.AddRect(rowMin, {ui.contentMaxX, rowMin.y + ui.FrameHeight()}, style.frameActive);
            }
            if (MenuItem(options[static_cast<std::size_t>(i)]) && i != index) {
                index = i;
                changed = true;
            }
            PopId();
        }
        EndMenu();
        return changed;
    }

    bool Context::CollapsingHeader(std::string_view label, bool defaultOpen, Icon icon, bool* remove, bool* menu) {
        Impl& ui = *m_impl;
        if (!ui.panel) {
            return false;
        }
        const Style& style = ui.style;
        const WidgetId id = ui.GetId(label);
        bool& open = ui.treeOpen.try_emplace(id, defaultOpen).first->second;
        if (ui.nextTreeOpen) {
            open = *ui.nextTreeOpen;
            ui.nextTreeOpen.reset();
        }

        // Un peu d'air au-dessus d'une section qui suit d'autres widgets.
        if (!ui.sameLine && ui.cursorY > ui.contentMin.y) {
            ui.cursorY += style.itemSpacing;
        }
        const float height = ui.FrameHeight() + 2.0f;
        const Vector2f min = ui.ItemRect({ui.RowWidth(), height});
        const Vector2f max = min + Vector2f{ui.RowWidth(), height};
        // Croix de retrait au bout du titre : décrite avant le titre, elle prend le clic.
        const float removeSize = remove ? height : 0.0f;
        bool removeHovered = false;
        if (remove) {
            const Vector2f boxMin{max.x - removeSize, min.y};
            const Impl::Interaction close = ui.Behavior(Hash(id, "#retirer"), boxMin, max);
            removeHovered = close.hovered;
            if (close.clicked) {
                *remove = true;
            }
        }
        // Trois points (menu), à gauche de la croix s'il y en a une.
        const float menuSize = menu ? height : 0.0f;
        const Vector2f menuMin{max.x - removeSize - menuSize, min.y};
        const Vector2f menuMax{max.x - removeSize, max.y};
        bool menuHovered = false;
        if (menu) {
            const Impl::Interaction more = ui.Behavior(Hash(id, "#menu"), menuMin, menuMax);
            menuHovered = more.hovered;
            if (more.clicked) {
                *menu = true;
            }
        }
        const Impl::Interaction interaction = ui.Behavior(id, min, {menuMin.x, max.y});
        if (interaction.clicked) {
            open = !open;
        }

        DrawList& list = ui.panel->content;
        list.AddRoundedRect(min, max, interaction.hovered ? style.headerHovered : style.header, style.frameRounding);
        const float arrowWidth = style.fontSize;
        const float size = style.fontSize * 0.42f;
        const float x = min.x + style.framePadding.x * 0.5f + (arrowWidth - size) * 0.5f;
        const float centerY = min.y + height * 0.5f;
        const LinearColor arrow = interaction.hovered ? style.text : style.textDisabled;
        if (open) {
            list.AddTriangle({x, centerY - size * 0.35f}, {x + size, centerY - size * 0.35f},
                             {x + size * 0.5f, centerY + size * 0.45f}, arrow);
        } else {
            list.AddTriangle({x + size * 0.15f, centerY - size * 0.5f}, {x + size * 0.15f, centerY + size * 0.5f},
                             {x + size * 0.95f, centerY}, arrow);
        }
        float textX = min.x + style.framePadding.x * 0.5f + arrowWidth + 2.0f;
        if (icon != Icon::None) {
            const float iconSize = std::round(style.fontSize);
            DrawIcon(list, icon, {textX, std::round(centerY - iconSize * 0.5f)}, iconSize, style.text);
            textX += iconSize + style.framePadding.x * 0.75f;
        }
        ui.ClippedText({textX, std::round(centerY - ui.LineHeight() * 0.5f)}, menuMin.x - 2.0f, VisibleLabel(label),
                       style.text);
        if (menu) {
            if (menuHovered) {
                list.AddRoundedRect(menuMin + Vector2f{2.0f, 2.0f}, menuMax - Vector2f{2.0f, 2.0f}, style.buttonHovered,
                                    style.frameRounding);
            }
            const float iconSize = std::round(style.fontSize);
            DrawIcon(list, Icon::More, {std::round(menuMin.x + (menuSize - iconSize) * 0.5f), std::round(centerY - iconSize * 0.5f)},
                     iconSize, menuHovered ? style.text : style.textDisabled);
        }
        if (remove) {
            const Vector2f center{max.x - removeSize * 0.5f, centerY};
            if (removeHovered) {
                list.AddRoundedRect(center - Vector2f{removeSize * 0.36f, removeSize * 0.36f},
                                    center + Vector2f{removeSize * 0.36f, removeSize * 0.36f},
                                    LinearColor::FromSrgb8(196, 43, 28), style.frameRounding);
            }
            const float half = style.fontSize * 0.26f;
            const LinearColor cross = removeHovered ? LinearColor::FromSrgb8(255, 255, 255) : style.textDisabled;
            list.AddLine(center - Vector2f{half, half}, center + Vector2f{half, half}, cross, 1.5f);
            list.AddLine(center + Vector2f{-half, half}, center + Vector2f{half, -half}, cross, 1.5f);
        }
        return open;
    }
}
