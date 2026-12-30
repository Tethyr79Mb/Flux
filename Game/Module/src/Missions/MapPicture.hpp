#pragma once

#include <Flux/UI/DrawList.hpp>

#include <optional>
#include <string>
#include <vector>

namespace Flux::UI {
    struct Rect;
    struct Style;
}

// Dessin de la carte hologramme d'une mission. Ne connaît ni la scène ni le moteur (MissionMap.hpp les lit).
namespace Game {
    // Positions en mètres depuis le centre de la planète (de la station s'il n'y en a pas), dans le plan de la carte, y
    // vers le haut.
    struct MapMark
    {
        Flux::Math::Vector2f position;
        std::string label;
        std::string value; // distance
        bool enemy = false;
    };

    struct MapPicture
    {
        float planetRadius = 0.0f; // m ; 0 : aucune planète près de la station
        std::string planetName;
        std::string stationName;
        Flux::Math::Vector2f station;
        Flux::Math::Vector2f player;
        std::vector<MapMark> marks; // la première est le but du trajet
        // Hologrammes, dès qu'ils sont prêts : un tracé simple les remplace en attendant.
        std::optional<Flux::UI::TextureInfo> planetImage;
        std::optional<Flux::UI::TextureInfo> stationImage;
        std::optional<Flux::UI::TextureInfo> enemyImage;
    };

    // seconds : pour ce qui bouge (balayage, poussières, visée).
    void DrawMissionMap(Flux::UI::DrawList& list, const Flux::UI::Rect& area, const Flux::UI::Style& style,
                        const MapPicture& picture, double seconds);
}
