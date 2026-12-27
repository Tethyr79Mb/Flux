#include "Player/Experience.hpp"

#include <algorithm>
#include <cmath>

namespace Game::Experience {
    float GetCost(const Curve& curve, float rating) {
        return curve.cost * std::pow(curve.growth, rating - curve.reference);
    }

    bool Gain(const Curve& curve, float& rating, float& experience, float gained) {
        if (rating >= curve.max) {
            experience = 0.0f;
            return false;
        }
        experience += std::max(gained, 0.0f);
        bool raised = false;
        for (float cost = GetCost(curve, rating); experience >= cost && rating < curve.max; cost = GetCost(curve, rating)) {
            experience -= cost;
            rating = std::min(rating + 1.0f, curve.max);
            raised = true;
        }
        return raised;
    }
}
