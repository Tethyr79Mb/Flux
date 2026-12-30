#pragma once

#include "Platform/BuildTools.hpp"

#include <Flux/Core/GameModule.hpp>

#include <expected>
#include <filesystem>
#include <future>
#include <string>

namespace Flux {
    class Engine;
}

namespace FluxEditor {
    class GraphEditor;
    class SceneEditor;

    // Le module du jeu (GameModule.dll) chargé par l'éditeur, et les boutons « Recompiler le jeu » et « Code » de la
    // barre d'outils. Recompiler compile la cible GameModule en arrière-plan, puis recharge la DLL en gardant la scène
    // éditée (sauvegardée en texte, relue avec les nouveaux composants). À déclarer après le moteur : détruit avant lui.
    class GameBuild {
        public:
        // Ses graphes ouverts tournent avec le code du module : rendus avant qu'il parte (rechargement, fermeture).
        explicit GameBuild(GraphEditor& graphs) : m_graphs(graphs) {}
        ~GameBuild();

        // Premier chargement, avant la scène de démarrage : elle peut utiliser les composants du jeu.
        std::expected<void, std::string> Load(Flux::Engine& engine, const std::filesystem::path& path);

        // En début d'image, avant les panneaux : recharge le module quand sa compilation a réussi (en jeu : à l'arrêt).
        void Update(Flux::Engine& engine, bool playing);
        void DrawToolBarItems(Flux::Engine& engine, const SceneEditor& sceneEditor, bool playing);

        bool IsBuilding() const { return m_build.valid(); }

        private:
        void Rebuild();
        void Reload(Flux::Engine& engine);

        GraphEditor& m_graphs;
        std::filesystem::path m_path;
        Flux::GameModule m_module;
        std::future<BuildTools::BuildResult> m_build; // attendue par son destructeur si l'éditeur se ferme pendant
        bool m_reloadPending = false;                 // compilé pendant le jeu : rechargé à l'arrêt
    };
}
