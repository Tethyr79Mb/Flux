#pragma once

#include "Flux/Export.hpp"
#include "Flux/Platform/SharedLibrary.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>

namespace Flux {
    class Engine;

    // Points d'entrée qu'une DLL de jeu doit exporter (voir FLUX_GAME_MODULE_EXPORT). FluxGameEngineInterface rend
    // l'empreinte des en-têtes publics du moteur vus à sa compilation (EngineInterfaceId) : le jeu a accès à tout
    // le moteur public, une DLL compilée contre d'autres en-têtes est donc refusée.
    using GameEngineInterfaceFn = std::uint64_t (*)();
    using RegisterGameFn   = void (*)(Engine&);
    using UnregisterGameFn = void (*)(Engine&);

    // Le jeu lié dans l'exe (build monolithique, FLUX_MONOLITHIC) : ses fonctions, appelées directement.
    struct GameEntryPoints {
        RegisterGameFn registerGame = nullptr;
        UnregisterGameFn unregisterGame = nullptr;
    };

    class FLUX_API GameModule {
        public:
        enum class LoadMode {
            Direct,     // charge le fichier tel quel (launcher)
            ShadowCopy, // charge une copie pour pouvoir recompiler l'original (éditeur, hot-reload)
        };

        static std::expected<GameModule, std::string> Load(const std::filesystem::path& path, LoadMode mode);
        // Sans DLL ni vérification d'empreinte (moteur et jeu compilés ensemble) ; même enregistrement et
        // désenregistrement qu'un module chargé.
        static GameModule Link(GameEntryPoints entryPoints);

        GameModule() = default;
        ~GameModule();

        GameModule(const GameModule&) = delete;
        GameModule& operator=(const GameModule&) = delete;
        GameModule(GameModule&& other) noexcept;
        GameModule& operator=(GameModule&& other) noexcept;

        void Register(Engine& engine);
        // Appelé aussi par le destructeur : plus aucun objet du jeu ne doit survivre ensuite.
        // Vide la scène et retire les composants enregistrés par le jeu : leur code est dans la DLL (ou, lié dans l'exe,
        // ils ne doivent pas survivre au jeu pour autant).
        void Unregister();

        private:
        void Reset();

        SharedLibrary m_library;
        std::filesystem::path m_shadowCopy;
        RegisterGameFn m_register = nullptr;
        UnregisterGameFn m_unregister = nullptr;
        Engine* m_registeredTo = nullptr;
        std::size_t m_engineComponentCount = 0; // types de composants enregistrés avant le jeu
    };
}

#if defined(_WIN32)
    #define FLUX_GAME_MODULE_EXPORT extern "C" __declspec(dllexport)
#else
    #define FLUX_GAME_MODULE_EXPORT extern "C" __attribute__((visibility("default")))
#endif
