#include "GameSession.hpp"

#include "Player/Wallet.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Core/GameSaves.hpp>
#include <Flux/Scene/Scene.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace Game {
    namespace {
        using namespace Flux;

        constexpr const char* ContinueFunction = "Continuer la partie";
        constexpr const char* NewGameFunction = "Nouvelle partie";
        constexpr const char* AutosaveSystem = "Partie : sauvegarde automatique";

        constexpr const char* CreditsData = "Partie : crédits"; // dans la sauvegarde, pour le menu principal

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

    std::optional<SavedGame> FindSavedGame() {
        std::string slot = FindLatestSave();
        if (slot.empty()) {
            return std::nullopt;
        }
        std::string credits = GameSaves::ReadData(slot, CreditsData).value_or(std::string{});
        return SavedGame{std::move(slot), std::move(credits)};
    }

    void ContinueGame(Engine& engine) {
        if (const std::string slot = FindLatestSave(); !slot.empty()) {
            engine.GetGameSaves().RequestLoad(slot);
        } else {
            StartNewGame(engine); // rien à reprendre
        }
    }

    void StartNewGame(Engine& engine) {
        // L'ancienne partie reste sauvegardée jusqu'au premier progrès de la nouvelle : un clic de trop ne perd rien.
        engine.RequestScene(std::string(NewGameScene));
    }

    void RegisterGameSession(Engine& engine) {
        engine.RegisterInterfaceFunction(ContinueFunction, ContinueGame);
        engine.RegisterInterfaceFunction(NewGameFunction, StartNewGame);
        // La scène les garde déjà ; à part, le menu les lit sans charger la partie.
        engine.AddGameSaveData(
            CreditsData,
            [](Engine& e) {
                const Entity player = e.GetPlayer();
                return player != NullEntity && e.GetScene().IsValid(player) ? Wallet::Format(Wallet::GetCredits(e.GetScene(), player))
                                                                          : std::string{};
            },
            nullptr);
        auto progress = std::make_shared<Progress>();
        engine.AddGameSystem(Engine::GameStage::Hud, AutosaveSystem, [progress](Engine& e, double) { Autosave(e, *progress); });
    }

    void UnregisterGameSession(Engine& engine) {
        engine.UnregisterInterfaceFunction(ContinueFunction);
        engine.UnregisterInterfaceFunction(NewGameFunction);
        engine.RemoveGameSystem(AutosaveSystem);
        engine.RemoveGameSaveData(CreditsData);
    }
}
