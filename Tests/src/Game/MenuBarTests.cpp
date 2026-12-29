// Menu du jeu : place des cases et case sous la souris, sans fenêtre ni GPU.
#include "../Check.hpp"

#include "MenuBar.hpp"

using namespace Flux;
using namespace Game;

bool RunMenuBarTests() {
    constexpr std::size_t Count = 8;
    // Écran ordinaire, petite vue de l'éditeur, écran large, HUD agrandi : le menu tient dans la vue, ses cases dedans et sans
    // se toucher.
    struct View
    {
        Math::Vector2f min, max;
        float hudScale;
    };
    for (const View& view : {View{{0.0f, 0.0f}, {1920.0f, 1080.0f}, 1.0f}, View{{300.0f, 80.0f}, {940.0f, 700.0f}, 1.0f},
                             View{{0.0f, 0.0f}, {3440.0f, 1440.0f}, 1.0f}, View{{0.0f, 0.0f}, {1920.0f, 1080.0f}, 1.5f}}) {
        const MenuBar::Layout layout = MenuBar::Arrange(view.min, view.max, view.hudScale, Count);
        CHECK(layout.min.x > view.min.x && layout.max.x < view.max.x && layout.min.y > view.min.y && layout.max.y < view.max.y);
        for (std::size_t i = 0; i < Count; ++i) {
            const UI::Rect tile = layout.GetTile(i);
            const Math::Vector2f center = (tile.min + tile.max) * 0.5f;
            CHECK(layout.Contains(tile.min) && layout.Contains(tile.max));
            CHECK(layout.FindTile(center) == i);
            CHECK(layout.FindTile({center.x, tile.max.y + 4.0f}) == i); // sur le libellé
            CHECK(i == 0 || layout.GetTile(i - 1).max.x < tile.min.x);
        }
    }
    const MenuBar::Layout layout = MenuBar::Arrange({0.0f, 0.0f}, {1920.0f, 1080.0f}, 1.0f, Count);
    CHECK(!layout.FindTile({960.0f, 200.0f}) && !layout.Contains({960.0f, 200.0f}));
    CHECK(!layout.FindTile({layout.GetTile(0).max.x + 5.0f, layout.GetTile(0).min.y + 5.0f})); // entre deux cases
    return true;
}
