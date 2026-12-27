#include "Player/Wallet.hpp"

#include <Flux/Scene/ComponentRegistry.hpp>
#include <Flux/Scene/Scene.hpp>

#include <algorithm>
#include <limits>

namespace Game {
    void RegisterWallet(Flux::ComponentRegistry& registry) {
        registry.Register<WalletComponent>("wallet", "Portefeuille")
            .Field("credits", "Crédits", &WalletComponent::credits, {.speed = 10.0, .min = 0.0, .max = 2.0e9, .decimals = 0})
            .Replicated();
    }

    namespace Wallet {
        std::int32_t GetCredits(const Flux::Scene& scene, Flux::Entity character) {
            const auto* wallet = scene.IsValid(character) ? scene.TryGet<WalletComponent>(character) : nullptr;
            return wallet ? wallet->credits : 0;
        }

        std::int32_t Add(Flux::Scene& scene, Flux::Entity character, std::int32_t amount) {
            if (!scene.IsValid(character)) {
                return 0;
            }
            auto* wallet = scene.TryGet<WalletComponent>(character);
            if (!wallet) {
                wallet = &scene.Add<WalletComponent>(character);
            }
            const std::int64_t total = std::int64_t{wallet->credits} + amount;
            wallet->credits = static_cast<std::int32_t>(std::clamp<std::int64_t>(total, 0, std::numeric_limits<std::int32_t>::max()));
            return wallet->credits;
        }

        std::string Format(std::int32_t credits) {
            const std::string digits = std::to_string(std::max(credits, 0));
            std::string text;
            for (std::size_t i = 0; i < digits.size(); ++i) {
                if (i > 0 && (digits.size() - i) % 3 == 0) {
                    text += " ";
                }
                text += digits[i];
            }
            return text + " cr";
        }
    }
}
