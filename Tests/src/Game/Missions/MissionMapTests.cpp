// Carte hologramme des missions : cadrage, image de la planète, teinte des portraits, dessin qui reste dans sa zone.
#include "../../Check.hpp"

#include "Missions/MapPicture.hpp"
#include "Missions/ModelHologram.hpp"
#include "Missions/PlanetHologram.hpp"

#include "Flux/Graphics/Font.hpp"
#include "Flux/Platform/Filesystem.hpp"
#include "Flux/Scene/Components/Planet.hpp"
#include "Flux/UI/Context.hpp"
#include "Flux/UI/DrawList.hpp"

#include <cmath>
#include <cstdint>

using namespace Flux;
using Math::Vector3d;

namespace {
    bool IsFrame(const Game::HologramView& view) {
        const auto near = [](double value, double wanted) { return std::abs(value - wanted) < 1.0e-6; };
        return near(Math::Length(view.right), 1.0) && near(Math::Length(view.up), 1.0) && near(Math::Dot(view.right, view.up), 0.0)
               && near(Math::Length(Math::Cross(view.right, view.up) - view.back), 0.0);
    }

    bool RunViewTests() {
        // La station de Partie, à 213 km au-dessus de Sol, et un groupe d'ennemis à 500 km.
        const Vector3d station{-813269.0, 3072.0, 6321.0};
        const Vector3d enemies{-756400.0, 3072.0, 503100.0};
        const Game::HologramView view = Game::MakeHologramView(station, enemies);
        CHECK(IsFrame(view));
        const Math::Vector2f shown = view.Project(station);
        // En vraie grandeur, à droite et sous l'horizontale ; le but au-dessus d'elle.
        CHECK(std::abs(std::hypot(shown.x, shown.y) - Math::Length(station)) < 1.0);
        CHECK(shown.x > 0.0f && shown.y < 0.0f);
        CHECK(view.Project(enemies).y > shown.y);
        // Ni but, ni but droit au-dessus, ni station au centre ou sur l'axe des pôles ne donnent une vue impossible.
        CHECK(IsFrame(Game::MakeHologramView(station, station)));
        CHECK(IsFrame(Game::MakeHologramView(station, station * 0.75)));
        CHECK(IsFrame(Game::MakeHologramView({0.0, 0.0, 0.0}, {0.0, 0.0, 0.0})));
        CHECK(IsFrame(Game::MakeHologramView({0.0, 700000.0, 0.0}, {0.0, 0.0, 0.0})));
        return true;
    }

    bool RunPlanetImageTests() {
        constexpr int Size = 96;
        const auto alphaAt = [](const ImageData& image, int x, int y) { return image.rgba[static_cast<std::size_t>((y * Size + x) * 4 + 3)]; };
        PlanetComponent planet;
        planet.radius = 600000.0f;
        planet.relief = 3500.0f;
        const Game::HologramView view = Game::MakeHologramView({813269.0, 0.0, 0.0}, {0.0, 0.0, 0.0});
        const ImageData image = Game::DrawPlanetHologram(planet, nullptr, {}, view, Size);
        CHECK(image.size == (Math::Vector2i{Size, Size}) && image.rgba.size() == static_cast<std::size_t>(Size * Size * 4));
        CHECK(alphaAt(image, Size / 2, Size / 2) == 255);
        CHECK(alphaAt(image, 0, 0) == 0 && alphaAt(image, Size / 2, 0) < 8); // le halo s'éteint avant le bord
        CHECK(Game::DrawPlanetHologram(planet, nullptr, {}, view, Size).rgba == image.rgba);
        // Une autre planète, ou la même tournée : une autre image.
        const auto turned = Math::Quaternionf::FromAxisAngle({0.0f, 1.0f, 0.0f}, 1.5f);
        CHECK(Game::DrawPlanetHologram(planet, nullptr, turned, view, Size).rgba != image.rgba);
        planet.seed = 7;
        CHECK(Game::DrawPlanetHologram(planet, nullptr, {}, view, Size).rgba != image.rgba);
        return true;
    }

    bool RunTintTests() {
        // Un dégradé sombre : le noir s'efface, le plus clair ressort.
        ImageData photo{{64, 1}, {}};
        for (int i = 0; i < 64; ++i) {
            const auto level = static_cast<std::uint8_t>(i * 2);
            photo.rgba.insert(photo.rgba.end(), {level, level, level, 255});
        }
        ImageData cutout = photo;
        Game::TintHologram(cutout, true);
        CHECK(cutout.rgba[3] == 0);
        CHECK(cutout.rgba[63 * 4 + 3] > 240 && cutout.rgba[63 * 4] > 240);
        ImageData portrait = photo;
        Game::TintHologram(portrait, false);
        CHECK(portrait.rgba[3] == 255);
        CHECK(portrait.rgba[2] > portrait.rgba[0]); // fond bleu-vert
        CHECK(portrait.rgba[63 * 4 + 1] > 200);
        ImageData black{{4, 4}, std::vector<std::uint8_t>(64, 0)}; // photo ratée : rien, pas une division par zéro
        Game::TintHologram(black, true);
        CHECK(black.rgba[3] == 0);
        return true;
    }

    bool StaysInside(const UI::DrawList& list, const UI::Rect& area) {
        for (const UI::Vertex& vertex : list.GetVertices()) {
            // Comparaison écrite pour refuser aussi un NaN.
            if (!(vertex.position.x >= area.min.x - 0.01f && vertex.position.x <= area.max.x + 0.01f
                  && vertex.position.y >= area.min.y - 0.01f && vertex.position.y <= area.max.y + 0.01f)) {
                return false;
            }
        }
        return true;
    }

    bool RunDrawingTests(const UI::Font& font) {
        const UI::Rect area{{100.0f, 80.0f}, {880.0f, 620.0f}};
        const UI::Style style;
        UI::DrawList list(font);
        Game::MapPicture picture;
        picture.planetRadius = 600000.0f;
        picture.planetName = "Sol";
        picture.stationName = "Station orbitale";
        picture.station = {742986.0f, -330799.0f};
        picture.player = {9.0e8f, 4.0e8f}; // bien plus loin que la carte
        picture.marks = {{{922566.0f, -76788.0f}, "Ennemis", "500 km", true}, {{545000.0f, -243000.0f}, "Objectif", "214 km", false}};
        DrawMissionMap(list, area, style, picture, 12.3);
        CHECK(!list.GetVertices().empty() && StaysInside(list, area));
        picture.planetImage = UI::TextureInfo{5, {512, 512}};
        picture.stationImage = UI::TextureInfo{6, {384, 384}};
        picture.enemyImage = UI::TextureInfo{7, {384, 384}};
        list.Clear();
        DrawMissionMap(list, area, style, picture, 1.0e6);
        CHECK(StaysInside(list, area));
        // Ni planète, ni but, le joueur sur la station : tout au même point.
        list.Clear();
        DrawMissionMap(list, area, style, Game::MapPicture{}, 0.0);
        CHECK(!list.GetVertices().empty() && StaysInside(list, area));
        return true;
    }
}

bool RunMissionMapTests() {
    const auto font = UI::Font::Load(Platform::GetExecutableDirectory() / "assets" / "fonts" / "Arimo.ttf");
    CHECK(font.has_value());
    return RunViewTests() && RunPlanetImageTests() && RunTintTests() && RunDrawingTests(**font);
}
