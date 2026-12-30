#pragma once

#include "Flux/Scene/Components/Core.hpp"
#include "Flux/Scene/Components/Ship.hpp"
#include "Flux/SimExport.hpp"

#include <span>
#include <utility>

namespace Flux {
    class Scene;

    // Commandes du pilote d'un vaisseau (ShipComponent), depuis un poste de pilotage (Seats::GetPilotSeat).
    struct ShipInput
    {
        float thrust = 0.0f;   // Z/S : -1 à 1, vers l'avant
        float strafe = 0.0f;   // Q/D : -1 à 1, glisser vers la droite
        float lift = 0.0f;     // Espace/Ctrl : -1 à 1, monter le long du haut du vaisseau (décoller, se poser)
        float roll = 0.0f;     // A/E : -1 à 1, rouler vers la droite
        bool boost = false;    // Maj : ShipComponent::boost, vers l'avant
        bool travel = false;   // Tab (pressée cette image) : allumer ou éteindre le mode voyage
        bool brake = false;    // X : ralentir jusqu'à l'arrêt
        float agile = 0.0f;    // du glissement doux, fait pour se poser (0), au vif (1 : ShipComponent::agileStrafe)
        // Manche (le pointeur de la souris) : -1 à 1, lacet vers la gauche, tangage nez vers le haut. Une vitesse de
        // rotation demandée, en fraction de ShipComponent::turnRate, gardée tant que le manche reste incliné.
        float stickYaw = 0.0f;
        float stickPitch = 0.0f;
        // Haut du lieu où est le vaisseau piloté (dans le monde, unitaire ; opposé à la gravité du dehors), pour
        // ShipComponent::levelAssist ; nul sans gravité (pas d'aide).
        Math::Vector3f up{};
        // Part de l'aide à plat ici, de 0 à 1 : entière à bord d'un vaisseau porteur et près du sol d'une planète,
        // nulle en orbite et dans l'espace, où il n'y a pas d'horizon à suivre (Ships::GetLevelWeight).
        float level = 1.0f;
        // Densité de l'air là où il est (0 dans l'espace, 1 au sol d'une atmosphère comme celle de la Terre) :
        // ShipComponent::airGrip.
        float air = 0.0f;
        // Planète la plus proche, à moins de deux rayons : sa verticale ici (unitaire, monde ; nulle loin de toute
        // planète) et la distance à sa limite (haut de l'atmosphère, ou le sol sans atmosphère). En mode voyage, le
        // vaisseau ne s'en approche pas plus vite qu'il ne peut ralentir avant d'y arriver.
        Math::Vector3f planetUp{};
        float planetDistance = 0.0f;
        // Distance au centre de cette planète (0 : inconnue). Avec l'aide à plat, l'assiette et la vitesse du vaisseau
        // suivent la courbure : à plat, il garde son altitude au lieu de piquer peu à peu vers le sol.
        float planetCenter = 0.0f;
    };

    // Où vole un vaisseau par rapport à la planète la plus proche (Engine::GetFlightState) : altitude au-dessus du sol
    // (ou de la mer qui le recouvre), verticale du lieu (unitaire, monde) et densité de l'air (0 dans l'espace, voir
    // ShipInput::air).
    struct FlightState
    {
        bool nearPlanet = false; // à moins de deux rayons d'une planète ; sinon seul air est rempli
        double altitude = 0.0;
        Math::Vector3d up;
        float air = 0.0f;
        double boundary = 0.0; // distance au haut de l'atmosphère, ou à l'altitude sans atmosphère (ShipInput::planetDistance)
        double center = 0.0;   // distance au centre de la planète (ShipInput::planetCenter)
        // Nord du lieu (unitaire, monde, perpendiculaire à up) : vers le pôle de la planète (son axe y local, fixe
        // puisque les planètes ne tournent pas) ; nul sur un pôle. Cap du HUD.
        Math::Vector3d north;
        // Normale du sol sous le vaisseau (unitaire, monde), mesurée sur quelques mètres sous GroundNormalAltitude ;
        // au-dessus, égale à up. Pente du sol pour l'aide à l'atterrissage.
        Math::Vector3d groundNormal;
        static constexpr double GroundNormalAltitude = 300.0;
    };

    // Vol des vaisseaux : pilotage du vaisseau aux commandes et moteurs des autres. La physique (PhysicsWorld) les
    // déplace ensuite selon ShipComponent::velocity et angularVelocity.
    namespace Ships {
        // piloted : vaisseaux aux commandes d'un joueur (voir GetPilotedShip), chacun avec ses commandes ; les autres
        // coupent leurs moteurs. Pendant le jeu, après Seats::Update et avant la physique.
        FLUX_SIM_API void Update(Scene& scene, std::span<const std::pair<Entity, ShipInput>> piloted, double deltaSeconds);
        // Un seul vaisseau piloté (NullEntity : aucun).
        FLUX_SIM_API void Update(Scene& scene, Entity piloted, double deltaSeconds, const ShipInput& input);

        // Poussée au-delà de celle d'une vitesse constante, de 0 (vitesse tenue, ralentissement, arrêt) à 1 (accélération,
        // boost, mode voyage) : les flammes s'animent plus vite.
        FLUX_SIM_API float GetSurge(const ShipComponent& ship);

        // Vaisseau du poste de pilotage où le joueur est assis, NullEntity sinon.
        FLUX_SIM_API Entity GetPilotedShip(const Scene& scene, Entity player);
        // ShipInput::level près d'une planète, selon la distance à sa limite (FlightState::boundary : le haut de
        // l'atmosphère, ou le sol sans atmosphère) : 1 jusqu'à 2 km au-dessus, puis de moins en moins jusqu'à 10 km.
        FLUX_SIM_API float GetLevelWeight(double boundary);
        // Vitesse (monde, m/s) d'un vaisseau, ou du vaisseau qui porte l'entité ; nulle hors de tout vaisseau (le
        // décor ne bouge pas seul). Visée en avance des armes et des missiles.
        FLUX_SIM_API Math::Vector3f GetWorldVelocity(const Scene& scene, Entity entity);
    }
}
