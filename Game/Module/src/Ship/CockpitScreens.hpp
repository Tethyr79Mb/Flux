#pragma once

#include <Flux/Math/Vector2.hpp>

namespace Flux {
    class Engine;
    namespace UI {
        class DrawList;
    }
}

// Ce que les écrans du cockpit montrent en plus des valeurs « Vol : … » (FlightInfo.cpp) : l'horizon artificiel et la
// carte de navigation (dessins liés à un cadre d'une interface), la destination et sa distance.
namespace Game {
    void RegisterCockpitScreens(Flux::Engine& engine);
    void UnregisterCockpitScreens(Flux::Engine& engine);

    // Horizon artificiel dans le rectangle min-max, jamais au-delà ; scale : pixels par pixel de référence. Radians :
    // pitch positif nez en l'air, roll positif penché à droite.
    void DrawHorizon(Flux::UI::DrawList& list, Flux::Math::Vector2f min, Flux::Math::Vector2f max, float scale, float pitch, float roll);
}
