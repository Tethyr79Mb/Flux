#pragma once

#include <Flux/UI/Context.hpp>
#include <Flux/UI/DrawList.hpp>

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace Game {
    // Case du menu du jeu (GameMenu.hpp).
    struct MenuTile
    {
        std::string_view label;
        std::string key;       // touche directe, dans le coin
        bool available = true; // grisée tant que sa fenêtre n'existe pas dans le jeu
        bool open = false;     // sa fenêtre est ouverte
        std::size_t badge = 0; // pastille ; 0 : aucune
        std::string detail;    // infobulle : une ligne, et une seconde en ambre
        std::string highlight;
    };

    // Dessin du menu en bas de la vue, sans état : une rangée de cases à icône dans un cadre de métal, la dernière à part
    // (options), et l'infobulle de celle que montre la souris.
    namespace MenuBar {
        // Une case de 96 px par entrée, dans l'ordre des cases : blanc, la forme est dans l'alpha. Le double de la taille à
        // l'écran en 1080p : l'interface n'a pas de mips, une image plus grande scintillerait.
        inline constexpr const char* IconsFile = "Interfaces/Menu/Icones.png";

        struct Layout
        {
            Flux::Math::Vector2f min;
            Flux::Math::Vector2f max;
            float scale = 1.0f;
            std::size_t count = 0;

            Flux::UI::Rect GetTile(std::size_t index) const;
            bool Contains(Flux::Math::Vector2f point) const;
            // Case sous ce point, libellé compris.
            std::optional<std::size_t> FindTile(Flux::Math::Vector2f point) const;
        };
        // hudScale : HudView::scale. Le menu tient toujours dans la largeur de la vue.
        Layout Arrange(Flux::Math::Vector2f viewMin, Flux::Math::Vector2f viewMax, float hudScale, std::size_t count);
        // icons nul (image pas encore lue ou absente) : les cases restent, avec leur nom.
        void Draw(Flux::UI::DrawList& list, const Flux::UI::Style& style, const Layout& layout, std::span<const MenuTile> tiles,
                  std::optional<std::size_t> hovered, const std::optional<Flux::UI::TextureInfo>& icons);
    }
}
