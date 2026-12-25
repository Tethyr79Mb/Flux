#pragma once

// Traits de débogage dans la scène, pour le jeu et le moteur : trajectoires, cibles, zones, rayons. Dessinés par le
// rendu avec les traçantes (une bande d'un pixel et demi au moins, testée contre la profondeur, couleur sans
// éclairage), en un seul appel de dessin. seconds = 0 : pour l'image en cours seulement (à redemander à chaque
// image) ; plus : gardés ce temps.
//     engine.GetDebugDraw().Line(ship, target, {1, 0, 0});
//     engine.GetDebugDraw().Sphere(zone, 500.0f, {0, 1, 0}, 5.0f);

#include "Flux/Export.hpp"
#include "Flux/Math/Color.hpp"
#include "Flux/Math/Quaternion.hpp"
#include "Flux/Math/Vector3.hpp"
#include "Flux/Math/WorldPosition.hpp"

#include <span>
#include <vector>

namespace Flux {
    struct DebugLine
    {
        Math::WorldPosition from;
        Math::WorldPosition to;
        Math::LinearColor color;
        float seconds = 0.0f; // temps restant ; 0 : cette image seulement
    };

    class FLUX_API DebugDraw {
        public:
        // Au-delà, les nouveaux traits sont ignorés (le rendu en dessine au plus autant).
        static constexpr std::size_t MaxLines = 16384;

        void Line(const Math::WorldPosition& from, const Math::WorldPosition& to, Math::LinearColor color, float seconds = 0.0f);
        // Trait avec une pointe au bout `to`.
        void Arrow(const Math::WorldPosition& from, const Math::WorldPosition& to, Math::LinearColor color, float seconds = 0.0f);
        // Trois traits croisés selon les axes du monde, de `size` mètres.
        void Cross(const Math::WorldPosition& at, float size, Math::LinearColor color, float seconds = 0.0f);
        // Arêtes d'une boîte orientée (demi-côtés halfExtents, dans le repère de rotation).
        void Box(const Math::WorldPosition& center, const Math::Quaternionf& rotation, const Math::Vector3f& halfExtents,
                 Math::LinearColor color, float seconds = 0.0f);
        // Trois cercles dans les plans des axes du monde.
        void Sphere(const Math::WorldPosition& center, float radius, Math::LinearColor color, float seconds = 0.0f);
        void Clear() { m_lines.clear(); }

        // Pour le rendu : les traits de l'image.
        std::span<const DebugLine> GetLines() const { return m_lines; }
        // Appelé par le moteur après le rendu de l'image : retire ceux qui ont fait leur temps.
        void Advance(double deltaSeconds);

        private:
        std::vector<DebugLine> m_lines;
    };
}
