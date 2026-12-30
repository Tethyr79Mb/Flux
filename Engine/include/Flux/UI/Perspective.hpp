#pragma once

#include "Flux/Export.hpp"
#include "Flux/Math/Vector2.hpp"

#include <optional>

namespace Flux::UI {
    // Panneau incliné dans la profondeur : on le dessine à plat, DrawList::ApplyPerspective le penche, et Unproject ramène la
    // souris à plat pour savoir ce qu'elle vise.
    //     const std::size_t first = list.GetVertices().size();
    //     DrawPanel(list);
    //     list.ApplyPerspective(first, perspective);
    class FLUX_API Perspective {
        public:
        // Angles en radians, autour du pivot (pixels) : yaw positif éloigne le bord droit, pitch positif éloigne le bord haut,
        // roll tourne dans le sens des aiguilles d'une montre.
        struct Tilt
        {
            float yaw = 0.0f;
            float pitch = 0.0f;
            float roll = 0.0f;
        };
        // eye : point de fuite (le centre de la vue, d'ordinaire) ; distance : de l'œil à l'écran, en pixels (petite :
        // perspective forte).
        Perspective(Math::Vector2f pivot, const Tilt& tilt, Math::Vector2f eye, float distance);

        struct Projected
        {
            Math::Vector2f position; // pixels
            float depth = 1.0f;      // 1 dans le plan de l'écran, plus loin au-delà
        };
        // Un point derrière l'œil est ramené tout près de lui (panneau trop grand pour sa distance).
        Projected Project(Math::Vector2f flat) const;
        // Point du panneau à plat vu à cet endroit de l'écran ; vide si le panneau, vu par la tranche, n'y est pas.
        std::optional<Math::Vector2f> Unproject(Math::Vector2f screen) const;

        private:
        Math::Vector2f m_pivot;
        Math::Vector2f m_eye;
        // Un pixel du panneau vers la droite puis vers le bas : déplacement à l'écran et part de la distance de l'œil.
        Math::Vector2f m_right;
        Math::Vector2f m_down;
        Math::Vector2f m_depth;
    };
}
