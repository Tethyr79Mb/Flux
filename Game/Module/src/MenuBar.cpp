#include "MenuBar.hpp"

#include "HoloStyle.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace Game::MenuBar {
    using namespace Flux;
    using C = Math::LinearColor;
    using Math::Vector2f;

    namespace {
        // Tailles pour une vue de 1080 pixels de haut.
        constexpr float ReferenceHeight = 1080.0f;
        constexpr float TileSide = 128.0f;
        constexpr float TileGap = 16.0f;
        constexpr float LastGap = 36.0f; // la dernière case est à part, derrière un trait
        constexpr float TileCut = 20.0f;
        constexpr float IconSide = 88.0f;
        constexpr float LabelHeight = 34.0f;
        constexpr float KeySize = 19.0f;
        constexpr Vector2f Padding{40.0f, 20.0f};
        constexpr float BottomMargin = 26.0f;
        constexpr float MaxWidth = 0.94f; // de la largeur de la vue

        float GetWidth(std::size_t count) {
            const float tiles = static_cast<float>(count);
            return 2.0f * Padding.x + tiles * TileSide + (tiles - 1.0f) * TileGap + (LastGap - TileGap);
        }

        Vector2f Round(Vector2f value) { return {std::round(value.x), std::round(value.y)}; }

        // Case aux coins haut gauche et bas droit coupés : les deux autres quarts sont presque droits (jamais 0, qui
        // passerait par les rectangles sans bord adouci : les traits ne se raccorderaient pas).
        template <typename Draw>
        void ForTileCorners(UI::DrawList& list, const UI::Rect& tile, float cut, Draw&& draw) {
            constexpr float Margin = 2.0f; // bord adouci
            constexpr float Straight = -0.01f;
            const Vector2f center = Round((tile.min + tile.max) * 0.5f);
            const Vector2f min = tile.min - Vector2f{Margin, Margin};
            const Vector2f max = tile.max + Vector2f{Margin, Margin};
            const auto quarter = [&](Vector2f from, Vector2f to, float radius) {
                list.PushClipRect(from, to);
                draw(radius);
                list.PopClipRect();
            };
            quarter(min, center, -cut);
            quarter(center, max, -cut);
            quarter({center.x, min.y}, {max.x, center.y}, Straight);
            quarter({min.x, center.y}, {center.x, max.y}, Straight);
        }

        void AddCentered(UI::DrawList& list, const UI::FontRef& font, Vector2f center, std::string_view text, float size, C color) {
            const Vector2f extent = UI::DrawList::MeasureText(*font.font, text, size);
            list.AddText(font, Round(center - extent * 0.5f), text, size, color);
        }

        struct TileColors
        {
            C top, bottom, border;
        };
        TileColors GetColors(const MenuTile& entry, bool lit) {
            if (lit) {
                return {C::FromSrgb8(47, 127, 147), C::FromSrgb8(18, 63, 76), C::FromSrgb8(169, 242, 255)};
            }
            return {C::FromSrgb8(23, 52, 63), C::FromSrgb8(10, 26, 33), C::FromSrgb8(79, 138, 151, entry.available ? 1.0f : 0.6f)};
        }

        // Touche directe, dans le coin bas gauche ; plus large pour un nom long (« Espace »).
        UI::Rect GetKeyBox(const UI::FontRef& font, const UI::Rect& tile, const std::string& key, float s) {
            const float side = 28.0f * s;
            const float width = std::max(side, UI::DrawList::MeasureText(*font.font, key, KeySize * s).x + 12.0f * s);
            return {Round({tile.min.x, tile.max.y - side}), Round({tile.min.x + width, tile.max.y})};
        }

        Vector2f GetBadgeCenter(const UI::Rect& tile, float s) { return Round({tile.max.x - 6.0f * s, tile.min.y + 4.0f * s}); }

        void DrawTileShapes(UI::DrawList& list, const UI::Style& style, const UI::FontRef& font, const UI::Rect& tile, const MenuTile& entry,
                            bool lit, float s) {
            const TileColors colors = GetColors(entry, lit);
            if (lit) {
                const C accent = style.checkMark;
                list.AddShadow(tile.min, tile.max, {accent.r, accent.g, accent.b, 0.4f}, TileCut * s, 16.0f * s);
            }
            ForTileCorners(list, tile, TileCut * s, [&](float radius) {
                list.AddRoundedRect(tile.min, tile.max, colors.top, colors.bottom, radius);
                list.AddRoundedRectOutline(tile.min, tile.max, colors.border, radius, lit ? 2.0f : 1.0f);
            });
            if (!entry.key.empty()) {
                const UI::Rect box = GetKeyBox(font, tile, entry.key, s);
                list.AddRect(box.min, box.max, C::FromSrgb8(10, 28, 35));
                list.AddRectOutline(box.min, box.max, colors.border);
            }
            if (entry.badge > 0) {
                const Vector2f half{15.0f * s, 14.0f * s};
                const Vector2f center = GetBadgeCenter(tile, s);
                list.AddRoundedRect(center - half, center + half, HoloStyle::Amber(), -4.0f * s);
            }
        }

        void DrawTileTexts(UI::DrawList& list, const UI::Style& style, const UI::FontRef& font, const UI::Rect& tile, const MenuTile& entry,
                           float s) {
            const C color = entry.available ? style.text : C{style.textDisabled.r, style.textDisabled.g, style.textDisabled.b, 0.7f};
            AddCentered(list, font, {0.5f * (tile.min.x + tile.max.x), tile.max.y + 0.6f * LabelHeight * s}, entry.label, 21.0f * s, color);
            if (!entry.key.empty()) {
                const UI::Rect box = GetKeyBox(font, tile, entry.key, s);
                AddCentered(list, font, (box.min + box.max) * 0.5f, entry.key, KeySize * s, color);
            }
            if (entry.badge > 0) {
                AddCentered(list, font, GetBadgeCenter(tile, s), std::to_string(entry.badge), 21.0f * s, C::FromSrgb8(32, 20, 0));
            }
        }

        void DrawTooltip(UI::DrawList& list, const UI::Style& style, const UI::FontRef& font, const Layout& layout, const UI::Rect& tile,
                         const MenuTile& entry) {
            const float s = layout.scale;
            const float titleSize = 28.0f * s;
            const float textSize = 19.0f * s;
            const Vector2f padding{20.0f * s, 13.0f * s};
            std::string title(entry.label);
            const std::string key = entry.key.empty() ? std::string{} : " [" + entry.key + "]";
            const float titleWidth = UI::DrawList::MeasureText(*font.font, title, titleSize).x;
            float width = std::max(titleWidth + UI::DrawList::MeasureText(*font.font, key, titleSize).x, 200.0f * s);
            float height = titleSize + 14.0f * s;
            for (const std::string* line : {&entry.detail, &entry.highlight}) {
                if (!line->empty()) {
                    width = std::max(width, list.MeasureText(*line, textSize).x);
                    height += textSize * 1.35f;
                }
            }
            const float middle = 0.5f * (tile.min.x + tile.max.x);
            const Vector2f size{width + 2.0f * padding.x, height + 2.0f * padding.y};
            // Au bord du menu, l'infobulle ne sort pas de sa largeur.
            const float left = std::clamp(middle - 0.5f * size.x, layout.min.x, std::max(layout.min.x, layout.max.x - size.x));
            const Vector2f min = Round({left, layout.min.y - size.y - 34.0f * s});
            const Vector2f max = Round(min + size);
            list.AddShadow(min, max, style.shadow, 0.0f, 16.0f * s);
            list.AddRect(min, max, style.panelBackground);
            list.AddRectOutline(min, max, {style.panelBorder.r, style.panelBorder.g, style.panelBorder.b, 0.5f});
            const float arm = 18.0f * s;
            for (const bool right : {false, true}) {
                for (const bool bottom : {false, true}) {
                    const Vector2f corner{right ? max.x : min.x, bottom ? max.y : min.y};
                    const Vector2f in{right ? -1.0f : 1.0f, bottom ? -1.0f : 1.0f};
                    const auto bar = [&](Vector2f extent) {
                        const Vector2f end = corner + Vector2f{in.x * extent.x, in.y * extent.y};
                        list.AddRect({std::min(corner.x, end.x), std::min(corner.y, end.y)}, {std::max(corner.x, end.x), std::max(corner.y, end.y)},
                                     C::FromSrgb8(169, 242, 255));
                    };
                    bar({arm, 2.0f});
                    bar({2.0f, arm});
                }
            }
            Vector2f pen = min + padding;
            list.AddText(font, Round(pen), title, titleSize, style.text);
            list.AddText(font, Round({pen.x + titleWidth, pen.y}), key, titleSize, style.checkMark);
            pen.y += titleSize + 7.0f * s;
            list.AddRect({pen.x, std::round(pen.y)}, {max.x - padding.x, std::round(pen.y) + 1.0f}, style.separator);
            pen.y += 7.0f * s;
            for (const auto& [line, color] : {std::pair{&entry.detail, style.text}, std::pair{&entry.highlight, HoloStyle::Amber()}}) {
                if (!line->empty()) {
                    list.AddText(Round(pen), *line, textSize, entry.available ? color : style.textDisabled);
                    pen.y += textSize * 1.35f;
                }
            }
            const float tip = max.y + 8.0f * s;
            const float half = 13.0f * s;
            list.AddTriangle({middle - half, tip}, {middle + half, tip}, {middle, tip + half}, style.checkMark);
        }
    }

    UI::Rect Layout::GetTile(std::size_t index) const {
        const float extra = index + 1 == count ? LastGap - TileGap : 0.0f;
        const Vector2f corner{Padding.x + static_cast<float>(index) * (TileSide + TileGap) + extra, Padding.y};
        const Vector2f from = min + corner * scale;
        return {Round(from), Round(from + Vector2f{TileSide, TileSide} * scale)};
    }

    bool Layout::Contains(Vector2f point) const {
        return point.x >= min.x && point.x < max.x && point.y >= min.y && point.y < max.y;
    }

    std::optional<std::size_t> Layout::FindTile(Vector2f point) const {
        for (std::size_t i = 0; i < count; ++i) {
            const UI::Rect tile = GetTile(i);
            if (point.x >= tile.min.x && point.x < tile.max.x && point.y >= tile.min.y && point.y < tile.max.y + LabelHeight * scale) {
                return i;
            }
        }
        return std::nullopt;
    }

    Layout Arrange(Vector2f viewMin, Vector2f viewMax, float hudScale, std::size_t count) {
        const Vector2f view = viewMax - viewMin;
        const float width = GetWidth(count);
        const float scale = std::min(hudScale * view.y / ReferenceHeight, view.x * MaxWidth / width);
        const Vector2f size = Vector2f{width, 2.0f * Padding.y + TileSide + LabelHeight} * scale;
        const Vector2f min{0.5f * (viewMin.x + viewMax.x - size.x), viewMax.y - BottomMargin * scale - size.y};
        return {Round(min), Round(min + size), scale, count};
    }

    void Draw(UI::DrawList& list, const UI::Style& style, const Layout& layout, std::span<const MenuTile> tiles,
              std::optional<std::size_t> hovered, const std::optional<UI::TextureInfo>& icons) {
        const float s = layout.scale;
        const UI::FontRef font = style.titleFont.font ? style.titleFont : UI::FontRef{&list.GetFont()};
        list.AddShadow(layout.min, layout.max, style.shadow, -style.panelRounding, style.shadowSize);
        list.AddRoundedRect(layout.min, layout.max, C::FromSrgb8(22, 50, 60, 0.94f), C::FromSrgb8(7, 21, 27, 0.96f), style.panelRounding);
        list.AddRoundedRectOutline(layout.min, layout.max, style.panelBorder, style.panelRounding, 1.5f);
        if (style.decorate) {
            style.decorate(list, layout.min, layout.max);
        }
        if (tiles.size() > 1) {
            const float x = std::round(layout.GetTile(tiles.size() - 1).min.x - 0.5f * LastGap * s);
            const float inset = Padding.y * s;
            list.AddRect({x, layout.min.y + inset}, {x + 1.0f, layout.max.y - inset}, style.separator);
        }
        // Formes, textes puis icônes, chacun ensemble : la texture ne change que deux fois (un appel de dessin chacune).
        for (std::size_t i = 0; i < tiles.size(); ++i) {
            DrawTileShapes(list, style, font, layout.GetTile(i), tiles[i], tiles[i].open || (hovered == i && tiles[i].available), s);
        }
        for (std::size_t i = 0; i < tiles.size(); ++i) {
            DrawTileTexts(list, style, font, layout.GetTile(i), tiles[i], s);
        }
        for (std::size_t i = 0; icons && i < tiles.size(); ++i) {
            const UI::Rect tile = layout.GetTile(i);
            const Vector2f half = Vector2f{IconSide, IconSide} * (0.5f * s);
            const Vector2f center = (tile.min + tile.max) * 0.5f - Vector2f{0.0f, 5.0f * s};
            const float cell = 1.0f / static_cast<float>(tiles.size());
            const C color = tiles[i].available ? C::FromSrgb8(215, 244, 250) : C{style.textDisabled.r, style.textDisabled.g, style.textDisabled.b, 0.5f};
            list.AddImage(Round(center - half), Round(center + half), icons->id, color, {static_cast<float>(i) * cell, 0.0f},
                          {static_cast<float>(i + 1) * cell, 1.0f});
        }
        if (hovered && *hovered < tiles.size()) {
            DrawTooltip(list, style, font, layout, layout.GetTile(*hovered), tiles[*hovered]);
        }
    }
}
