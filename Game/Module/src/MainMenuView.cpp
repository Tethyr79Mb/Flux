#include "MainMenuView.hpp"

#include "HoloStyle.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <string_view>

namespace Game::MainMenuView {
    using namespace Flux;
    using C = Math::LinearColor;
    using Math::Vector2f;

    namespace {
        // Tailles pour une vue de 1920 x 1080 pixels.
        constexpr float ReferenceHeight = 1080.0f;
        constexpr float ReferenceWidth = 1700.0f; // une vue plus étroite rétrécit le menu : la carte ne passe pas sur les tuiles
        constexpr Vector2f GroupSize{800.0f, 830.0f};
        constexpr float GroupLeft = 110.0f;
        constexpr float GridTop = 258.0f;
        constexpr Vector2f CardSize{430.0f, 158.0f};
        constexpr Vector2f CardMargin{90.0f, 80.0f}; // depuis le coin haut droit
        constexpr float EyeDistance = 1500.0f;
        constexpr float Degrees = std::numbers::pi_v<float> / 180.0f;
        constexpr UI::Perspective::Tilt LeftTilt{21.0f * Degrees, 2.0f * Degrees, 0.6f * Degrees};
        constexpr UI::Perspective::Tilt RightTilt{-21.0f * Degrees, 0.0f, 0.0f};
        constexpr float Cut = 22.0f;

        // Part de la planche, dans ses unités (elle est deux fois plus fine), et sa place dans la tuile.
        constexpr Vector2f SheetSize{880.0f, 610.0f};
        struct Sprite
        {
            Vector2f min;
            Vector2f size;
            Vector2f place;
            float floating = 0.0f; // amplitude du flottement
        };
        constexpr Sprite TitleSprite{{0.0f, 0.0f}, {880.0f, 180.0f}, {-40.0f, -36.0f}};

        struct TileInfo
        {
            std::string_view label;
            Vector2f min; // dans la grille
            Vector2f size;
            Sprite sprite;
        };
        constexpr std::array<TileInfo, TileCount> Tiles{{
            {"CONTINUER", {0.0f, 0.0f}, {440.0f, 220.0f}, {{0.0f, 180.0f}, {400.0f, 230.0f}, {20.0f, -62.0f}, 5.0f}},
            {"NOUVELLE PARTIE", {462.0f, 0.0f}, {330.0f, 220.0f}, {{400.0f, 180.0f}, {300.0f, 210.0f}, {15.0f, -38.0f}, 3.0f}},
            {"REJOINDRE UN SERVEUR", {0.0f, 244.0f}, {440.0f, 170.0f}, {{0.0f, 410.0f}, {300.0f, 200.0f}, {220.0f, -34.0f}, 3.0f}},
            {"OPTIONS", {462.0f, 244.0f}, {330.0f, 170.0f}, {{700.0f, 180.0f}, {130.0f, 130.0f}, {100.0f, -1.0f}}},
            {"QUITTER LE JEU", {0.0f, 438.0f}, {300.0f, 104.0f}, {{700.0f, 310.0f}, {70.0f, 70.0f}, {219.0f, 17.0f}}},
        }};

        const TileInfo& GetInfo(Tile tile) { return Tiles[static_cast<std::size_t>(tile)]; }

        C Fade(C color, float alpha) { return {color.r, color.g, color.b, color.a * alpha}; }

        float GetScale(Vector2f size) { return std::max(std::min(size.y / ReferenceHeight, size.x / ReferenceWidth), 0.01f); }

        // Dessine en pixels de référence depuis un coin : les fonctions qui suivent n'ont plus d'échelle à appliquer.
        struct Canvas
        {
            UI::DrawList& list;
            Vector2f origin;
            float scale;

            Vector2f At(Vector2f point) const { return origin + point * scale; }
            Canvas Move(Vector2f offset) const { return {list, At(offset), scale}; }
            void Rect(Vector2f min, Vector2f max, C color) const {
                // Rayon presque nul, pas nul : bord adouci, un trait penché ne fait pas d'escalier.
                list.AddRoundedRect(At(min), At(max), color, 0.01f);
            }
            void Text(const UI::FontRef& font, Vector2f point, std::string_view text, float size, C color) const {
                list.AddText(font, At(point), text, size * scale, color, UI::TextSnap::Free); // panneaux inclinés
            }
            void Image(const UI::TextureInfo& sheet, const Sprite& sprite, Vector2f place, C tint) const {
                const auto uv = [](Vector2f p) { return Vector2f{p.x / SheetSize.x, p.y / SheetSize.y}; };
                list.AddImage(At(place), At(place + sprite.size), sheet.id, tint, uv(sprite.min), uv(sprite.min + sprite.size));
            }
        };

        struct Palette
        {
            C top, bottom, border, corner, scan, glow, label;
        };
        // Les couleurs se mélangent en linéaire : fonds plus opaques que dans une maquette web, à transparence égale.
        Palette GetPalette(bool selected, bool danger, bool available) {
            if (danger) {
                return {C::FromSrgb8(96, 28, 25, 0.92f), C::FromSrgb8(68, 20, 18, 0.92f), C::FromSrgb8(210, 86, 76), C::FromSrgb8(255, 157, 148),
                        C::FromSrgb8(255, 138, 128, 0.05f), C::FromSrgb8(255, 110, 96, 0.5f), C::FromSrgb8(255, 217, 213)};
            }
            if (selected) {
                return {C::FromSrgb8(26, 122, 146, 0.94f), C::FromSrgb8(18, 92, 114, 0.94f), C::FromSrgb8(196, 248, 255),
                        C::FromSrgb8(196, 248, 255), C::FromSrgb8(127, 220, 234, 0.07f), C::FromSrgb8(79, 211, 232, 0.42f), C{1.0f, 1.0f, 1.0f}};
            }
            const float strength = available ? 1.0f : 0.55f;
            return {C::FromSrgb8(14, 62, 76, 0.92f), C::FromSrgb8(8, 38, 48, 0.92f), C::FromSrgb8(79, 169, 184, strength),
                    C::FromSrgb8(169, 242, 255, strength), C::FromSrgb8(127, 220, 234, 0.05f), {},
                    C::FromSrgb8(223, 248, 252, strength)};
        }

        // Plaque aux coins haut gauche et bas droit coupés, équerres et lignes de balayage.
        void DrawPlate(const Canvas& canvas, Vector2f size, const Palette& palette, bool selected) {
            UI::DrawList& list = canvas.list;
            const float s = canvas.scale;
            const Vector2f min = canvas.At({});
            const Vector2f max = canvas.At(size);
            if (palette.glow.a > 0.0f && selected) {
                list.AddShadow(min, max, palette.glow, -Cut * s, 34.0f * s);
            }
            const Vector2f center = (min + max) * 0.5f;
            const Vector2f margin{2.0f, 2.0f}; // bord adouci
            const auto quarter = [&](Vector2f from, Vector2f to, float radius) {
                list.PushClipRect(from, to);
                list.AddRoundedRect(min, max, palette.top, palette.bottom, radius);
                list.AddRoundedRectOutline(min, max, palette.border, radius, (selected ? 2.5f : 1.5f) * s);
                list.PopClipRect();
            };
            // Presque droits, pas nuls : le rectangle sans bord adouci ne se raccorderait pas aux coins coupés.
            constexpr float Straight = -0.01f;
            quarter(min - margin, center, -Cut * s);
            quarter(center, max + margin, -Cut * s);
            quarter({center.x, min.y - margin.y}, {max.x + margin.x, center.y}, Straight);
            quarter({min.x - margin.x, center.y}, {center.x, max.y + margin.y}, Straight);

            for (float y = 5.0f; y < size.y - 3.0f; y += 4.0f) {
                const float left = 3.0f + std::max(0.0f, Cut - y);
                const float right = size.x - 3.0f - std::max(0.0f, y - (size.y - Cut));
                canvas.Rect({left, y}, {right, y + 1.2f}, palette.scan);
            }

            // Bords renforcés aux deux coins coupés, petites équerres aux deux autres.
            const Vector2f arm{std::min(92.0f, 0.45f * size.x) * s, std::min(68.0f, 0.45f * size.y) * s};
            const auto corner = [&](Vector2f from, Vector2f to) {
                list.PushClipRect(from, to);
                list.AddRoundedRectOutline(min, max, palette.corner, -Cut * s, 3.0f * s);
                list.PopClipRect();
            };
            corner(min - margin, min + arm);
            corner(max - arm, max + margin);
            canvas.Rect({size.x - 60.0f, 6.0f}, {size.x - 7.0f, 8.6f}, palette.corner);
            canvas.Rect({size.x - 9.6f, 6.0f}, {size.x - 7.0f, 30.0f}, palette.corner);
            canvas.Rect({7.0f, size.y - 8.6f}, {60.0f, size.y - 6.0f}, palette.corner);
            canvas.Rect({7.0f, size.y - 30.0f}, {9.6f, size.y - 6.0f}, palette.corner);
        }

        void DrawTile(const Canvas& canvas, Tile tile, const Content& content, const Fonts& fonts,
                      const std::optional<UI::TextureInfo>& holograms) {
            const TileInfo& info = GetInfo(tile);
            const bool selected = content.selected == tile;
            const bool danger = tile == Tile::Quit;
            const bool available = tile != Tile::Continue || content.canContinue;
            Palette palette = GetPalette(selected, danger, available);
            if (danger && selected) {
                palette.border = palette.label;
            }
            DrawPlate(canvas, info.size, palette, selected);
            if (holograms) {
                const float phase = static_cast<float>(std::fmod(content.seconds, 6.0) / 6.0 * 2.0 * std::numbers::pi);
                const Vector2f lift{0.0f, info.sprite.floating * std::sin(phase + static_cast<float>(tile))};
                const float light = !available ? 0.3f : selected ? 1.0f : 0.85f;
                canvas.Image(*holograms, info.sprite, info.sprite.place + lift, {1.0f, 1.0f, 1.0f, light});
            }
            // Le libellé reste en bas ; « Continuer » a une ligne de plus dessous.
            const bool detail = tile == Tile::Continue;
            const float size = detail ? 40.0f : 32.0f;
            const float bottom = danger ? 0.5f * (info.size.y - size) : detail ? 44.0f : 16.0f;
            const Vector2f place{24.0f, info.size.y - bottom - size * 1.13f};
            // Ombre du texte : il passe devant l'hologramme.
            canvas.Text(fonts.title, place + Vector2f{1.5f, 2.0f}, info.label, size, C::FromSrgb8(4, 18, 24, 0.8f));
            canvas.Text(fonts.title, place, info.label, size, palette.label);
            if (detail) {
                const std::string_view line = content.canContinue ? std::string_view(content.continueDetail) : "Aucune partie sauvegardée";
                canvas.Text(fonts.text, {24.0f, info.size.y - 46.0f}, line, 25.0f, C::FromSrgb8(191, 238, 246, available ? 1.0f : 0.8f));
            }
        }

        // Texte espacé, lettre par lettre (ASCII).
        void DrawSpaced(const Canvas& canvas, const UI::FontRef& font, Vector2f point, std::string_view text, float size, float gap, C color) {
            for (std::size_t i = 0; i < text.size(); ++i) {
                const std::string_view letter = text.substr(i, 1);
                canvas.Text(font, point, letter, size, color);
                point.x += UI::DrawList::MeasureText(*font.font, letter, size).x + gap;
            }
        }

        // « [Touche] Rôle » ; renvoie où continuer.
        float DrawHint(const Canvas& canvas, const Fonts& fonts, float x, std::string_view key, std::string_view role) {
            constexpr float Size = 24.0f;
            const float width = UI::DrawList::MeasureText(*fonts.text.font, key, Size).x + 18.0f;
            canvas.list.AddRoundedRectOutline(canvas.At({x, 0.0f}), canvas.At({x + width, 30.0f}), C::FromSrgb8(79, 138, 151), -0.01f,
                                              1.3f * canvas.scale);
            canvas.Text(fonts.text, {x + 9.0f, 0.0f}, key, Size, C::FromSrgb8(201, 238, 245));
            canvas.Text(fonts.text, {x + width + 9.0f, 0.0f}, role, Size, C::FromSrgb8(143, 184, 193));
            return x + width + 9.0f + UI::DrawList::MeasureText(*fonts.text.font, role, Size).x + 26.0f;
        }

        void DrawCard(const Canvas& canvas, const Content& content, const Fonts& fonts) {
            DrawPlate(canvas, CardSize, GetPalette(false, false, true), false);
            const C quiet = C::FromSrgb8(143, 184, 193);
            canvas.list.PushClipRect(canvas.At({}), canvas.At({292.0f, CardSize.y})); // un nom long ne passe pas sur l'emblème
            canvas.Text(fonts.text, {28.0f, 18.0f}, "Pilote", 22.0f, quiet);
            canvas.Text(fonts.title, {28.0f, 38.0f}, content.pilot, 31.0f, {1.0f, 1.0f, 1.0f});
            canvas.Text(fonts.text, {28.0f, 81.0f}, "Faction", 22.0f, quiet);
            canvas.Text(fonts.title, {28.0f, 101.0f}, content.faction, 31.0f, {1.0f, 1.0f, 1.0f});
            canvas.list.PopClipRect();
            const Vector2f emblem{CardSize.x - 130.0f, 27.0f};
            HoloStyle::DrawEmblem(canvas.list, {canvas.At(emblem), canvas.At(emblem + Vector2f{104.0f, 104.0f})}, C::FromSrgb8(143, 230, 244));
        }
    }

    Layout::Layout(Vector2f viewMin, Vector2f viewMax)
        : min(viewMin), max(viewMax), scale(GetScale(viewMax - viewMin)),
          origin{viewMin.x + GroupLeft * scale, 0.5f * (viewMin.y + viewMax.y) - 400.0f * scale},
          card{{viewMax.x - (CardMargin.x + CardSize.x) * scale, viewMin.y + CardMargin.y * scale},
               {viewMax.x - CardMargin.x * scale, viewMin.y + (CardMargin.y + CardSize.y) * scale}},
          left(origin + Vector2f{0.0f, 0.5f * GroupSize.y * scale}, LeftTilt, (viewMin + viewMax) * 0.5f, EyeDistance * scale),
          right({card.max.x, 0.5f * (card.min.y + card.max.y)}, RightTilt, (viewMin + viewMax) * 0.5f, EyeDistance * scale) {}

    std::optional<Tile> Layout::FindTile(Vector2f screen) const {
        const std::optional<Vector2f> flat = left.Unproject(screen);
        if (!flat) {
            return std::nullopt;
        }
        const Vector2f point = (*flat - origin) * (1.0f / scale) - Vector2f{0.0f, GridTop};
        for (std::size_t i = 0; i < TileCount; ++i) {
            const Vector2f inside = point - Tiles[i].min;
            if (inside.x >= 0.0f && inside.y >= 0.0f && inside.x < Tiles[i].size.x && inside.y < Tiles[i].size.y) {
                return static_cast<Tile>(i);
            }
        }
        return std::nullopt;
    }

    Tile Move(Tile from, Direction direction, bool canContinue) {
        const auto center = [](const TileInfo& info) { return info.min + info.size * 0.5f; };
        const Vector2f start = center(GetInfo(from));
        const bool vertical = direction == Direction::Up || direction == Direction::Down;
        const float sign = direction == Direction::Down || direction == Direction::Right ? 1.0f : -1.0f;
        Tile best = from;
        float bestCost = 0.0f;
        for (std::size_t i = 0; i < TileCount; ++i) {
            const Tile tile = static_cast<Tile>(i);
            if (tile == from || (tile == Tile::Continue && !canContinue)) {
                continue;
            }
            const Vector2f offset = center(Tiles[i]) - start;
            const float along = sign * (vertical ? offset.y : offset.x);
            const float across = std::abs(vertical ? offset.x : offset.y);
            // « Quitter » est plus étroite que les tuiles au-dessus d'elle : à peine décalée, elle n'est ni à gauche ni à droite.
            if (along < 100.0f) {
                continue;
            }
            const float cost = along + 2.0f * across;
            if (best == from || cost < bestCost) {
                best = tile;
                bestCost = cost;
            }
        }
        return best;
    }

    void DrawShade(UI::DrawList& list, const Layout& layout) {
        // Le bord droit d'une grande ombre : un dégradé vers la droite, en un seul rectangle.
        const Vector2f size = layout.max - layout.min;
        const float blur = 420.0f * layout.scale;
        list.AddShadow({layout.min.x - 2.0f * blur, layout.min.y - 2.0f * blur},
                       {layout.min.x + std::min(860.0f * layout.scale, 0.6f * size.x), layout.max.y + 2.0f * blur}, C::FromSrgb8(2, 10, 16, 0.86f),
                       0.0f, blur);
    }

    void Draw(UI::DrawList& list, const Layout& layout, const Content& content, const Fonts& fonts,
              const std::optional<UI::TextureInfo>& holograms) {
        DrawShade(list, layout);

        const std::size_t firstLeft = list.GetVertices().size();
        const Canvas group{list, layout.origin, layout.scale};
        const C bright = C::FromSrgb8(127, 220, 234);
        if (holograms) {
            group.Image(*holograms, TitleSprite, TitleSprite.place, {1.0f, 1.0f, 1.0f});
        } else {
            group.Text(fonts.title, {0.0f, -10.0f}, "ARS SOLARIS", 128.0f, bright);
        }
        DrawSpaced(group, fonts.text, {6.0f, 118.0f}, "VERSION JOUABLE", 27.0f, 9.0f, C::FromSrgb8(143, 219, 232));
        for (int i = 0; i < 8; ++i) { // le trait s'éteint vers la droite
            const float step = 792.0f / 8.0f;
            group.Rect({step * static_cast<float>(i), 171.0f}, {step * static_cast<float>(i + 1), 173.0f},
                       Fade(bright, 1.0f - 0.11f * static_cast<float>(i)));
        }
        const Canvas grid = group.Move({0.0f, GridTop});
        // La tuile choisie en dernier : son halo passe sur ses voisines.
        for (const bool selected : {false, true}) {
            for (std::size_t i = 0; i < TileCount; ++i) {
                if (const Tile tile = static_cast<Tile>(i); (tile == content.selected) == selected) {
                    DrawTile(grid.Move(Tiles[i].min), tile, content, fonts, holograms);
                }
            }
        }
        const Canvas hints = group.Move({0.0f, 824.0f});
        const float next = DrawHint(hints, fonts, 0.0f, "Flèches", "Choisir");
        DrawHint(hints, fonts, next, "Entrée", "Valider");
        list.ApplyPerspective(firstLeft, layout.left);

        const std::size_t firstRight = list.GetVertices().size();
        DrawCard({list, layout.card.min, layout.scale}, content, fonts);
        list.ApplyPerspective(firstRight, layout.right);
    }
}
