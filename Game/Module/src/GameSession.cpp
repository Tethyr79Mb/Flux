#include "GameSession.hpp"

#include "Player/Wallet.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Core/GameSaves.hpp>
#include <Flux/Scene/Scene.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace Game {
    namespace {
        using namespace Flux;

        constexpr const char* ContinueFunction = "Continuer la partie";
        constexpr const char* NewGameFunction = "Nouvelle partie";
        constexpr const char* AutosaveSystem = "Partie : sauvegarde automatique";

        constexpr const char* MainMenuFunction = "Menu principal";
        constexpr const char* LeaveSystem = "Partie : retour au menu";
        constexpr const char* ResetSystem = "Partie : scène remplacée";
        constexpr const char* OptionsWindow = "Options";
        constexpr const char* CreditsData = "Partie : crédits"; // dans la sauvegarde, pour le menu principal

        // Ce que le joueur avait la dernière fois qu'on l'a regardé : un changement de crédits est un progrès.
        struct Progress
        {
            Entity player = NullEntity;
            std::int32_t credits = 0;
        };

        struct Session
        {
            Progress progress;
            bool kept = false;    // la partie en cours est dans une sauvegarde : reprise, ou sauvegardée depuis son début
            bool written = false; // la sauvegarde demandée par le retour au menu est faite
            bool leaving = false;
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

        void ReturnToMainMenu(Engine& engine, Session& session, const std::function<bool(Engine&)>& leaveServer) {
            // Fermée d'abord : le menu a la même fenêtre, dont l'état passerait d'une scène à l'autre.
            engine.SetInterfaceWindowOpen(OptionsWindow, false);
            if (engine.GetScenePath().filename() == std::filesystem::path(MainMenuScene).filename()) {
                return; // on y est déjà : fermer les options suffit
            }
            const Entity player = engine.GetPlayer();
            const bool playing = player != NullEntity && engine.GetScene().IsValid(player);
            if (leaveServer(engine) || !playing || (!session.kept && FindSavedGame())) {
                engine.RequestScene(std::string(MainMenuScene));
                return;
            }
            // Le moteur change de scène avant de sauvegarder : demandées à la même image, c'est le menu qui serait
            // sauvegardé. La scène attend donc l'image suivante (FinishLeaving).
            session.written = false;
            session.leaving = true;
            engine.GetGameSaves().RequestSave(std::string(AutoSlot));
        }

        void FinishLeaving(Engine& engine, Session& session) {
            if (!std::exchange(session.leaving, false)) {
                return;
            }
            if (session.written) {
                engine.RequestScene(std::string(MainMenuScene));
            } // sinon le moteur a dit pourquoi à l'écran : la partie continue plutôt que d'être perdue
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

    void RegisterGameSession(Engine& engine, std::function<bool(Engine&)> leaveServer) {
        auto session = std::make_shared<Session>();
        engine.RegisterInterfaceFunction(ContinueFunction, ContinueGame);
        engine.RegisterInterfaceFunction(NewGameFunction, StartNewGame);
        // La scène les garde déjà ; à part, le menu les lit sans charger la partie.
        engine.AddGameSaveData(
            CreditsData,
            [session](Engine& e) {
                session->kept = session->written = true;
                const Entity player = e.GetPlayer();
                return player != NullEntity && e.GetScene().IsValid(player) ? Wallet::Format(Wallet::GetCredits(e.GetScene(), player))
                                                                          : std::string{};
            },
            [session](Engine&, std::string_view) { session->kept = true; });
        engine.AddGameSystem(Engine::GameStage::Hud, AutosaveSystem, [session](Engine& e, double) { Autosave(e, session->progress); });
        engine.RegisterInterfaceFunction(MainMenuFunction, [session, leave = std::move(leaveServer)](Engine& e) {
            ReturnToMainMenu(e, *session, leave);
        });
        engine.AddGameSystem(Engine::GameStage::Frame, LeaveSystem, [session](Engine& e, double) { FinishLeaving(e, *session); });
        // Avant la reprise d'une sauvegarde, qui remet kept.
        engine.AddGameSystem(Engine::GameStage::Reset, ResetSystem, [session](Engine&, double) { *session = {}; });
    }

    void UnregisterGameSession(Engine& engine) {
        engine.UnregisterInterfaceFunction(ContinueFunction);
        engine.UnregisterInterfaceFunction(NewGameFunction);
        engine.UnregisterInterfaceFunction(MainMenuFunction);
        for (const char* system : {AutosaveSystem, LeaveSystem, ResetSystem}) {
            engine.RemoveGameSystem(system);
        }
        engine.RemoveGameSaveData(CreditsData);
    }
}
