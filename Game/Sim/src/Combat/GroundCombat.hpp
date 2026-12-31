#pragma once

#include <Flux/Math/Color.hpp>
#include <Flux/Scene/Components/Core.hpp>

#include <cstdint>
#include <string>

namespace Flux {
    class ComponentRegistry;
    class Scene;
    class Simulation;
}

// Combat à pied : pillards menés par le jeu (personnages non joueurs qui marchent vers le joueur et lui tirent
// dessus) et points de vie du joueur à pied. Les projectiles et les dégâts sont ceux des vaisseaux
// (Weapons::ApplyHits) ; un joueur tombé à 0 est évacué au point d'apparition (Rescue::Evacuate).
namespace Game {
    // Sur un personnage non joueur (CharacterComponent) : il repère le joueur à pied le plus proche à moins de
    // sightRange mètres, court vers lui, marche à portée de tir, s'arrête à keepDistance mètres et tire de la poitrine.
    struct RaiderComponent
    {
        float sightRange = 90.0f;       // m
        float fireRange = 50.0f;        // m
        float keepDistance = 15.0f;     // m
        float fireRate = 1.2f;          // coups par seconde
        float damage = 7.0f;            // par coup
        float projectileSpeed = 250.0f; // m/s
        float spread = 1.2f;            // °, écart des coups autour de la cible (à la course, on les évite)
        Flux::Math::LinearColor color{1.0f, 0.25f, 0.2f}; // traçante
        std::string sound = "Sons/CoupDeFeu.wav"; // coup de feu
        // Pendant le jeu (non enregistrés) : temps avant le prochain coup, joueur visé, tirage de l'écart.
        float cooldown = 0.0f;
        Flux::Entity target = Flux::NullEntity;
        std::uint32_t noise = 0;
        std::uint32_t unheardShots = 0; // comme HandWeaponComponent
    };

    void RegisterGroundCombat(Flux::ComponentRegistry& registry);

    namespace GroundCombat {
        // Points de vie d'un joueur à pied, donnés à son personnage au premier pas qui le voit sans.
        inline constexpr float PlayerHealth = 100.0f;
        // Sans coup reçu depuis RegenDelay secondes, il en regagne RegenRate par seconde (à l'abri, il récupère).
        inline constexpr float RegenDelay = 6.0f;
        inline constexpr float RegenRate = 10.0f;

        // Étape BeforePhysics : points de vie des joueurs, cible et marche de chaque pillard (AddCharacterInput).
        void Move(Flux::Simulation& simulation, double deltaSeconds);
        // Étape AfterPhysics : les pillards à portée tirent sur leur cible.
        void Fire(Flux::Simulation& simulation, double deltaSeconds);
        // Fin du jeu : délais et cibles oubliés.
        void Reset(Flux::Scene& scene);
    }
}
