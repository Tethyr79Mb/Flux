#pragma once

#include <Flux/Math/WorldPosition.hpp>
#include <Flux/Scene/Components/Core.hpp>

#include <array>
#include <optional>

namespace Flux {
    class ComponentRegistry;
    class PhysicsWorld;
    class Scene;
}

// Tourelles orientables des vaisseaux : un socle qui tourne, des canons qui montent et descendent, chacun à vitesse
// fixe. Une cible qui file plus vite que ça à travers le ciel leur échappe, comme la « vitesse de poursuite » d'EVE Online.
namespace Game {
    // Sur l'embase de la tourelle, fixe sur le vaisseau : son +y sort de la coque, son -z est l'avant au repos. En
    // dessous : le socle (son enfant), puis l'emport (HardpointComponent, enfant du socle, sur l'axe des canons), puis
    // les armes. Les armes n'y pivotent pas elles-mêmes : leur cône et leur pivotement ne servent pas.
    struct TurretComponent
    {
        float turnRate = 40.0f;  // °/s, sur chacun des deux axes, toujours la même
        float minPitch = -10.0f; // °, canons au plus bas
        float maxPitch = 85.0f;  // °, canons au plus haut
        // Pendant le jeu : angles du socle (vers la gauche) et des canons (vers le haut), en degrés. Envoyés aux clients.
        float yaw = 0.0f;
        float pitch = 0.0f;
        // Pendant le jeu (non enregistrés) : canons sur la cible ; ce que montre un client, qui suit les angles reçus ;
        // hauteur la plus basse par azimut (tous les 15°) à laquelle les canons ne touchent pas le vaisseau.
        bool aligned = false;
        std::optional<std::array<float, 2>> shown;
        std::optional<std::array<float, 24>> clearance;
    };

    void RegisterTurret(Flux::ComponentRegistry& registry);

    namespace Turrets {
        // Tourelle qui porte cet emport, nullptr si c'est un emport ordinaire.
        TurretComponent* Find(Flux::Scene& scene, Flux::Entity hardpoint);
        // Tourne la tourelle de cet emport vers `direction` (monde ; nulle : retour au repos). Sans physique, rien ne
        // dit où est la coque : seules les butées comptent.
        void Turn(Flux::Scene& scene, Flux::Entity hardpoint, TurretComponent& turret, const Flux::Math::Vector3f& direction,
                  const Flux::PhysicsWorld* physics, float deltaSeconds);
        // Le tir de cette arme ne rencontre ni la coque, ni une autre pièce de son propre vaisseau.
        bool HasClearShot(const Flux::Scene& scene, Flux::Entity weapon, Flux::Entity hardpoint, const Flux::PhysicsWorld& physics);
        // Monde répliqué (client) : les pièces suivent les angles envoyés par le serveur.
        void Animate(Flux::Scene& scene, double deltaSeconds);
        // Nouvelle partie : au repos.
        void Reset(Flux::Scene& scene);
    }
}
