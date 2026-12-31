#pragma once

#include "Missions/MapPicture.hpp"
#include "Missions/ModelHologram.hpp"
#include "Missions/PlanetHologram.hpp"

#include <Flux/Math/WorldPosition.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/Scene/Components/Core.hpp>

#include <cstdint>
#include <future>
#include <optional>
#include <vector>

namespace Flux {
    class Engine;
}

namespace Game {
    struct ActiveMission;

    // Carte hologramme d'une mission : la planète de la station, la station, le joueur et les buts en cours, lus dans la scène.
    class MissionMap {
        public:
        // Dessine la carte de la mission dans area ; station : celle du donneur (NullEntity : aucune carte possible, rien).
        void Draw(Flux::Engine& engine, Flux::UI::DrawList& list, const Flux::UI::Rect& area, const Flux::UI::Style& style,
                  const ActiveMission& mission, Flux::Entity station, ModelHolograms& holograms, double seconds);

        private:
        // Ce qui oblige à choisir une autre vue et à refaire l'image de la planète ; un ennemi qui bouge n'en est pas.
        struct Subject
        {
            std::uint32_t mission = 0;
            Flux::Entity station = Flux::NullEntity;
            Flux::Entity planet = Flux::NullEntity;
            std::vector<std::size_t> steps; // étapes actives avec un lieu

            bool operator==(const Subject&) const = default;
        };

        void PollPlanet(Flux::Renderer& renderer);

        Subject m_subject;
        HologramView m_view;
        std::future<Flux::ImageData> m_drawing; // image de la planète en calcul, sur un autre fil
        bool m_outdated = false;                // la vue a changé pendant ce calcul : à refaire
        std::optional<Flux::UI::TextureInfo> m_texture; // réécrite d'une mission à l'autre
        bool m_ready = false;                           // elle montre m_subject
    };
}
