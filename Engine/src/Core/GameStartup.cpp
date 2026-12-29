#include "Flux/Core/GameStartup.hpp"

#include "Flux/Audio/AudioSystem.hpp"
#include "Flux/Core/Engine.hpp"
#include "Flux/Core/GameModule.hpp"
#include "Flux/Core/Log.hpp"
#include "Flux/Core/Project.hpp"
#include "Flux/Platform/Console.hpp"
#include "Flux/Platform/Dialogs.hpp"
#include "Flux/Platform/Filesystem.hpp"
#include "Flux/Platform/Window.hpp"
#include "Flux/Renderer/Renderer.hpp"

#include <utility>

namespace Flux {
    GameStartup::GameStartup(std::filesystem::path moduleFile) : m_moduleFile(std::move(moduleFile)) {}

    GameStartup::GameStartup(GameEntryPoints linkedGame) : m_linkedGame(linkedGame) {}

    int GameStartup::Run() {
        Platform::UseUtf8Console();
        // Console fermée : la boucle s'arrête et les réglages sont enregistrés comme avec la croix de la fenêtre. Le
        // gardien prévient Windows tout à la fin, quel que soit le chemin de sortie.
        Platform::CatchConsoleClose();
        struct CloseGuard
        {
            ~CloseGuard() { Platform::ConsoleCloseHandled(); }
        } closeGuard;
        const std::filesystem::path directory = Platform::GetExecutableDirectory();

        // Le projet est copié à côté de l'exe par le build : ses chemins relatifs pointent vers bin/assets.
        auto project = ProjectFile::Load(directory / "Game.fluxproject");
        if (!project) {
            Log::Error("Projet : {}", project.error());
            return 1;
        }

        // Un fichier de réglages abîmé ne bloque pas le jeu : valeurs par défaut, et il sera réécrit à la fermeture.
        const std::filesystem::path settingsPath = GameSettingsFile::GetPath();
        GameSettings settings;
        std::error_code error;
        if (!std::filesystem::exists(settingsPath, error)) {
            // Premier lancement : le fichier existe tout de suite, pour qui veut le modifier à la main.
            if (auto saved = GameSettingsFile::Save(settings, settingsPath); !saved) {
                Log::Warning("Réglages : {}", saved.error());
            }
        } else if (auto loaded = GameSettingsFile::Load(settingsPath)) {
            settings = *loaded;
        } else {
            Log::Warning("Réglages : {} ; valeurs par défaut", loaded.error());
        }

        Engine engine({.title = project->name,
                       .windowSize = settings.windowSize,
                       .maximized = settings.maximized,
                       .fullscreen = settings.fullscreen,
                       .showDebugOverlay = settings.showEngineStats,
                       .freeCamera = false,
                       .vsync = settings.vsync,
                       .swapchainImages = settings.swapchainImages,
                       .temporalAA = settings.temporalAA,
                       .upscaling = settings.upscaling,
                       .sharpness = settings.sharpness,
                       .fieldOfView = settings.fieldOfView,
                       .hudScale = settings.hudScale,
                       .groundDetail = settings.groundDetail,
                       .cloudQuality = settings.cloudQuality,
                       .vegetationDistance = settings.vegetationDistance,
                       .modelDetail = settings.modelDetail,
                       .ambientOcclusion = settings.ambientOcclusion,
                       .contactShadows = settings.contactShadows,
                       .bloom = settings.bloom,
                       .volume = settings.volume});
        engine.SetProject(*project);

        int result = 0;
        {
            // Détruit avant le moteur : le jeu se désenregistre d'un moteur encore entier.
            auto game = m_linkedGame.registerGame
                ? std::expected<GameModule, std::string>(GameModule::Link(m_linkedGame))
                : GameModule::Load(directory / m_moduleFile, GameModule::LoadMode::Direct);
            if (!game) {
                Log::Error("Module de jeu : {}", game.error());
                return 1;
            }
            game->Register(engine); // enregistre les composants du jeu : la scène de démarrage peut les utiliser

            // Scène absente ou refusée : le jeu démarre quand même, sur une scène vide.
            if (auto loaded = engine.LoadScene(project->GetStartupScenePath()); !loaded) {
                Log::Error("Scène de démarrage : {}", loaded.error());
                Platform::ShowError(engine.GetWindow(), "Scène de démarrage", loaded.error()); // le journal n'est pas visible
            }
            // Pas de reprise automatique de la partie sauvegardée : la scène de démarrage du jeu (menu principal) la
            // propose (« Continuer »), par Engine::GetGameSaves.
            result = engine.Run();
        }

        // Fenêtre encore ouverte (le moteur ne la ferme qu'en se détruisant) : sa taille et son état sont lisibles. Pas
        // si le moteur n'a pas démarré (fenêtre ou GPU indisponibles) : il n'y a rien à relire.
        if (result != 0) {
            return result;
        }
        if (auto saved = GameSettingsFile::Save(ReadBack(engine, settings), settingsPath); !saved) {
            Log::Warning("Réglages : {}", saved.error());
        }
        return result;
    }

    GameSettings GameStartup::ReadBack(Engine& engine, GameSettings settings) {
        const Window& window = engine.GetWindow();
        if (window.IsOpen()) {
            const Math::Vector2i size = window.GetRestoredSize();
            if (size.x > 0 && size.y > 0) {
                settings.windowSize = size; // réduite (taille 0) : on garde la précédente
            }
            settings.maximized = window.IsMaximized();
            settings.fullscreen = window.IsFullscreen();
        }
        settings.vsync = engine.GetRenderer().IsVSyncEnabled();
        settings.swapchainImages = engine.GetRenderer().GetSwapchainImages();
        settings.temporalAA = engine.GetRenderer().IsTemporalAAEnabled();
        settings.upscaling = engine.GetRenderer().GetUpscaling();
        settings.sharpness = engine.GetRenderer().GetSharpness();
        settings.fieldOfView = engine.GetFieldOfView();
        settings.hudScale = engine.GetHudScale();
        settings.groundDetail = engine.GetRenderer().GetGroundDetail();
        settings.cloudQuality = engine.GetRenderer().GetCloudQuality();
        settings.vegetationDistance = engine.GetRenderer().GetVegetationDistance();
        settings.modelDetail = engine.GetRenderer().GetModelDetail();
        settings.ambientOcclusion = engine.GetRenderer().GetAmbientOcclusion();
        settings.contactShadows = engine.GetRenderer().GetContactShadows();
        settings.bloom = engine.GetRenderer().GetBloom() > 0.0f;
        settings.volume = engine.GetAudio().GetMasterVolume();
        return settings;
    }
}
