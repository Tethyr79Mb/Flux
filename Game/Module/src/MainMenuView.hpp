#pragma once

#include <Flux/UI/Context.hpp>
#include <Flux/UI/DrawList.hpp>
#include <Flux/UI/Perspective.hpp>

#include <array>
#include <cstddef>
#include <optional>
#include <string>

// Dessin du menu principal : le titre, cinq tuiles hologramme et la carte du pilote, inclinés dans la profondeur. Ne connaît
// ni le moteur ni la partie (testé et aperçu sans GPU) ; MainMenu.cpp lit les touches et fait ce que dit la tuile choisie.
namespace Game::MainMenuView {
    enum class Tile : std::size_t { Continue, NewGame, JoinServer, Options, Quit, Count };
    inline constexpr std::size_t TileCount = static_cast<std::size_t>(Tile::Count);

    // Planche des hologrammes (assets), calculés d'après les modèles du jeu : Raie-MkVII, Sol et Station.
    inline constexpr const char* HologramsFile = "Interfaces/Menu/Accueil.png";

    struct Fonts
    {
        Flux::UI::FontRef title;
        Flux::UI::FontRef text;
    };

    struct Content
    {
        Tile selected = Tile::Continue;
        bool canContinue = false;  // une partie est sauvegardée
        std::string continueDetail;
        std::string pilot;
        std::string faction;
        double seconds = 0.0; // depuis l'ouverture du menu : les hologrammes flottent
    };

    enum class Direction { Up, Down, Left, Right };

    class Layout {
        public:
        // min, max : toute la vue, en pixels.
        Layout(Flux::Math::Vector2f min, Flux::Math::Vector2f max);

        // Tuile sous un point de l'écran, l'inclinaison comprise.
        std::optional<Tile> FindTile(Flux::Math::Vector2f screen) const;

        Flux::Math::Vector2f min;
        Flux::Math::Vector2f max;
        float scale;                 // pixels par pixel d'une vue de 1080 de haut
        Flux::Math::Vector2f origin; // coin du groupe de gauche, à plat
        Flux::UI::Rect card;         // carte du pilote, à plat
        Flux::UI::Perspective left;
        Flux::UI::Perspective right;
    };

    // Tuile suivante dans cette direction, la plus proche ; la même s'il n'y en a pas. « Continuer » est sautée sans sauvegarde.
    Tile Move(Tile from, Direction direction, bool canContinue);

    // holograms : la planche, vide tant qu'elle n'est pas chargée (le menu s'en passe).
    void Draw(Flux::UI::DrawList& list, const Layout& layout, const Content& content, const Fonts& fonts,
              const std::optional<Flux::UI::TextureInfo>& holograms);
    // Le fond assombri seul, sous la fenêtre des options.
    void DrawShade(Flux::UI::DrawList& list, const Layout& layout);
}
