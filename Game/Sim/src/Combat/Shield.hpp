#pragma once

namespace Flux {
    class ComponentRegistry;
    class Scene;
}

namespace Game {
    // Bouclier d'un vaisseau, sur la même entité que ses points de vie (HealthComponent, sans lesquels il ne sert à
    // rien) : il encaisse les dégâts avant la coque et remonte seul, tout le temps, même sous le feu. La coque, elle,
    // ne se répare qu'au terminal ou après un remorquage.
    struct ShieldComponent
    {
        float capacity = 300.0f;    // points de dégâts encaissés quand il est plein
        float rechargeTime = 60.0f; // s, de vide à presque plein (99 %)
        // Part restante (0 à 1) : une part, pour que changer la capacité n'oblige pas à la corriger.
        float charge = 1.0f;
    };

    void RegisterShield(Flux::ComponentRegistry& registry);

    // Couches traversées par un coup, dans l'ordre : bouclier, puis coque (Weapons::ApplyHits). Chacune rend ce
    // qu'elle n'a pas arrêté.
    namespace Shields {
        // Points de dégâts que le bouclier peut encore encaisser.
        float GetPoints(const ShieldComponent& shield);
        // Retire les dégâts au bouclier et rend ceux qui passent à la coque.
        float Absorb(ShieldComponent& shield, float damage);
        // Tous les boucliers de la scène. Après les dégâts du pas. Le plus rapide est à un quart de charge ; presque
        // rien près du plein : un vaisseau acculé tient mieux qu'un vaisseau à peine entamé ne se refait.
        void Recharge(Flux::Scene& scene, double deltaSeconds);
    }
}
