#include "GameSession.hpp"

#include "Player/Wallet.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Core/GameSaves.hpp>
#include <Flux/Scene/Scene.hpp>

#include <cstdint>
#include <memory>
#include <string>

namespace Game {
    namespace {
        using namespace Flux;

        constexpr const char* ContinueFunction = "Continuer la partie";
        constexpr const char* NewGameFunction = "Nouvelle partie";
        constexpr const char* AutosaveSystem = "Partie : sauvegarde automatique";

        // Ce que le joueur avait la dernière fois qu'on l'a regardé : un changement de crédits est un progrès.
        struct Progress
        {
            Entity player = NullEntity;
            std::int32_t credits = 0;
        };

        // La sauvegarde la plus récente entre la sauvegarde automatique et la rapide (F8).
        std::string FindLatestSave() {
            for (const std::string& slot : GameSaves::List()) {
                if (slot == AutoSlot || slot == GameSaves::QuickSlot) {
                    return slot;
                }
            }
            return {};
        }

        // Après chaque gain ou dépense (mission accomplie, achat, remorquage), la partie est sauvegardée.
        void Autosave(Engine& engine, Progress& progress) {
            const Entity player = engine.GetPlayer();
            const Scene& scene = engine.GetScene();
            if (player == NullEntity || !scene.IsValid(player)) {
                progress.player = NullEntity;
                return;
            }
            const std::int32_t credits = Wallet::GetCredits(scene, player);
            if (player == progress.player && credits != progress.credits) {
                engine.GetGameSaves().RequestSave(std::string(AutoSlot));
            }
            progress = {player, credits};
        }
    }

    void RegisterGameSession(Engine& engine) {
        engine.RegisterInterfaceFunction(ContinueFunction, [](Engine& e) {
            if (const std::string slot = FindLatestSave(); !slot.empty()) {
                e.GetGameSaves().RequestLoad(slot);
            } else {
                e.RequestScene(std::string(NewGameScene)); // rien à reprendre : une partie neuve
            }
        });
        engine.RegisterInterfaceFunction(NewGameFunction, [](Engine& e) {
            // L'ancienne partie reste sauvegardée jusqu'au premier progrès de la nouvelle : un clic de trop ne perd rien.
            e.RequestScene(std::string(NewGameScene));
        });
        auto progress = std::make_shared<Progress>();
        engine.AddGameSystem(Engine::GameStage::Hud, AutosaveSystem, [progress](Engine& e, double) { Autosave(e, *progress); });
    }

    void UnregisterGameSession(Engine& engine) {
        engine.UnregisterInterfaceFunction(ContinueFunction);
        engine.UnregisterInterfaceFunction(NewGameFunction);
        engine.RemoveGameSystem(AutosaveSystem);
    }
}
