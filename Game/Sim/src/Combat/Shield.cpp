#include "Combat/Shield.hpp"

#include <Flux/Scene/ComponentRegistry.hpp>
#include <Flux/Scene/Scene.hpp>

#include <algorithm>
#include <cmath>

namespace Game {
    using namespace Flux;

    void RegisterShield(ComponentRegistry& registry) {
        registry.Register<ShieldComponent>("shield", "Bouclier")
            .Field("capacity", "Capacité (points de dégâts)", &ShieldComponent::capacity, {.speed = 1.0, .min = 0.0, .max = 1.0e9, .decimals = 0})
            .Replicated() // barres de bouclier sur les clients
            .Field("rechargeTime", "Recharge complète (s, 0 : aucune)", &ShieldComponent::rechargeTime, {.speed = 0.5, .min = 0.0, .max = 1.0e5, .decimals = 1})
            .Field("charge", "Charge (0 à 1)", &ShieldComponent::charge, {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Replicated();
    }
}

namespace Game::Shields {
    using namespace Flux;

    float GetPoints(const ShieldComponent& shield) {
        return std::max(shield.capacity, 0.0f) * std::clamp(shield.charge, 0.0f, 1.0f);
    }

    float Absorb(ShieldComponent& shield, float damage) {
        const float points = GetPoints(shield);
        if (damage >= points) {
            shield.charge = 0.0f;
            return damage - points;
        }
        if (damage > 0.0f) {
            shield.charge = (points - damage) / shield.capacity;
        }
        return 0.0f;
    }

    void Recharge(Scene& scene, double deltaSeconds) {
        // Vitesse proportionnelle à racine(charge) - charge, résolue exactement : racine(charge) se rapproche de 1 de
        // façon exponentielle. Le résultat ne dépend pas du pas, et un bouclier vide repart.
        constexpr double Rate = 5.3; // 99 % au bout de rechargeTime : -ln(1 - racine(0,99))
        constexpr float Full = 0.999f; // au-delà, plein : sinon il changerait encore, et serait répliqué, longtemps
        for (const auto [entity, shield] : scene.GetRegistry().view<ShieldComponent>().each()) {
            if (shield.charge >= 1.0f || shield.rechargeTime <= 0.0f) {
                continue;
            }
            const double missing = 1.0 - std::sqrt(static_cast<double>(std::max(shield.charge, 0.0f)));
            const double root = 1.0 - missing * std::exp(-Rate * deltaSeconds / shield.rechargeTime);
            const float charge = static_cast<float>(root * root);
            shield.charge = charge >= Full ? 1.0f : charge;
        }
    }
}
