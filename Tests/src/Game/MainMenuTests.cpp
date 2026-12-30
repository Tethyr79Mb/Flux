// Menu principal : la souris trouve les tuiles là où elles sont dessinées, inclinaison comprise, et les flèches vont à la voisine.
#include "../Check.hpp"

#include "MainMenuView.hpp"

#include "Flux/Graphics/Font.hpp"
#include "Flux/Platform/Filesystem.hpp"

#include <cmath>
#include <optional>

using namespace Flux;
using namespace Game::MainMenuView;
using Math::Vector2f;

namespace {
    // Centre d'une tuile à l'écran, d'après la maquette 1920 x 1080 (grille à 258 pixels du haut du groupe).
    Vector2f OnScreen(const Layout& layout, Vector2f inGrid) {
        return layout.left.Project(layout.origin + (inGrid + Vector2f{0.0f, 258.0f}) * layout.scale).position;
    }
}

bool RunMainMenuTests() {
    // Plein écran, vue étroite de l'éditeur, écran très large : mêmes tuiles.
    for (const Vector2f size : {Vector2f{1920.0f, 1080.0f}, Vector2f{1000.0f, 900.0f}, Vector2f{3440.0f, 1440.0f}}) {
        const Vector2f corner{40.0f, 20.0f};
        const Layout layout(corner, corner + size);
        CHECK(layout.FindTile(OnScreen(layout, {220.0f, 110.0f})) == Tile::Continue);
        CHECK(layout.FindTile(OnScreen(layout, {627.0f, 110.0f})) == Tile::NewGame);
        CHECK(layout.FindTile(OnScreen(layout, {220.0f, 329.0f})) == Tile::JoinServer);
        CHECK(layout.FindTile(OnScreen(layout, {627.0f, 329.0f})) == Tile::Options);
        CHECK(layout.FindTile(OnScreen(layout, {150.0f, 490.0f})) == Tile::Quit);
        CHECK(!layout.FindTile(OnScreen(layout, {451.0f, 110.0f}))); // entre deux tuiles
        CHECK(!layout.FindTile(corner + size - Vector2f{20.0f, 20.0f}));
        // La carte du pilote ne passe pas sur les tuiles, et reste dans la vue.
        CHECK(OnScreen(layout, {792.0f, 0.0f}).x < layout.right.Project(layout.card.min).position.x);
        CHECK(layout.card.max.x <= layout.max.x && layout.origin.y >= layout.min.y);
    }

    CHECK(Move(Tile::Continue, Direction::Right, true) == Tile::NewGame);
    CHECK(Move(Tile::Continue, Direction::Down, true) == Tile::JoinServer);
    CHECK(Move(Tile::JoinServer, Direction::Down, true) == Tile::Quit);
    CHECK(Move(Tile::Options, Direction::Up, true) == Tile::NewGame);
    CHECK(Move(Tile::Options, Direction::Left, true) == Tile::JoinServer);
    CHECK(Move(Tile::Quit, Direction::Up, true) == Tile::JoinServer);
    CHECK(Move(Tile::Quit, Direction::Down, true) == Tile::Quit); // rien plus bas
    CHECK(Move(Tile::Continue, Direction::Left, true) == Tile::Continue);
    // Sans sauvegarde, « Continuer » ne se choisit pas.
    CHECK(Move(Tile::NewGame, Direction::Left, false) != Tile::Continue);
    CHECK(Move(Tile::JoinServer, Direction::Up, false) != Tile::Continue);
    // Toutes les tuiles s'atteignent avec Bas et Haut seuls ou presque : Quitter depuis Options.
    CHECK(Move(Tile::Options, Direction::Down, true) == Tile::Quit);

    auto font = UI::Font::Load(Platform::GetExecutableDirectory() / "assets" / "fonts" / "Arimo.ttf");
    CHECK(font);
    // Sans la planche ni les polices du jeu (premières images), le menu se dessine quand même, dans la vue.
    UI::DrawList list(**font);
    const Layout layout({0.0f, 0.0f}, {1920.0f, 1080.0f});
    const UI::FontRef text{font->get()};
    Draw(list, layout, {.selected = Tile::NewGame, .continueDetail = {}, .pilot = "Bruno", .faction = "La Concorde"}, {text, text}, std::nullopt);
    CHECK(!list.GetVertices().empty());
    for (const UI::Vertex& vertex : list.GetVertices()) {
        CHECK(std::isfinite(vertex.position.x) && std::isfinite(vertex.position.y) && vertex.depth > 0.0f);
    }
    return true;
}
