#pragma once

#include "Graph/GraphCanvas.hpp"
#include "Graph/GraphSheet.hpp"

#include <Flux/UI/Context.hpp>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace Flux {
    class Engine;
}

namespace FluxEditor {
    // Éditeur des fichiers en graphe de nœuds déclarés par le jeu (EditorExtensions::AddGraphKind) : les missions. Un
    // double-clic dans le Contenu ouvre un onglet au-dessus de la vue, comme une interface : le graphe au centre
    // (GraphCanvas), un panneau au nom de la sorte (« Mission ») pour ses réglages, ses défauts et le nœud sélectionné.
    class GraphEditor {
        public:
        void Open(Flux::Engine& engine, const std::filesystem::path& path);
        bool IsActive() const { return m_active >= 0; }
        void ShowScene() { m_active = -1; }

        // Onglets au-dessus de la vue (ViewTabs).
        std::size_t GetTabCount() const { return m_open.size(); }
        std::string GetTabLabel(std::size_t index) const; // nom, « * » si modifié
        Flux::UI::Icon GetTabIcon(std::size_t index) const { return m_open[index]->icon; }
        int GetActiveTab() const { return m_active; } // -1 : aucun affiché
        void ShowTab(int index) { m_active = index; }
        void CloseTab(Flux::Engine& engine, std::size_t index); // propose d'enregistrer d'abord
        bool TakeOpened() { return std::exchange(m_opened, false); }

        // Après les autres éditeurs de la vue : il la reprend s'il affiche un graphe.
        void Update(Flux::Engine& engine, const Flux::UI::Rect& view);
        // Ctrl+S, Ctrl+Z, Ctrl+Y quand un graphe est affiché.
        void HandleShortcuts(Flux::Engine& engine);
        void DrawFileMenuItems(Flux::UI::Context& ui, Flux::Engine& engine);
        void DrawEditMenuItems(Flux::UI::Context& ui);
        void DrawToolBarItems(Flux::UI::Context& ui, Flux::Engine& engine);

        // Le jeu lit les fichiers : au début de Jouer, propose d'enregistrer ce qui ne l'est pas.
        void OfferSaveBeforePlay(Flux::Engine& engine);
        bool ConfirmClose(Flux::Engine& engine); // false si l'utilisateur annule

        // Contenu a déplacé, renommé ou supprimé un fichier (ou un dossier et ce qu'il contient).
        void FileMoved(const std::filesystem::path& from, const std::filesystem::path& to, const std::string& oldReference,
                       const std::string& newReference);
        void FileDeleted(const std::filesystem::path& path);
        // Remplace oldReference (un fichier, ou un dossier) dans les champs « fichier » du graphe ; true si changé.
        static bool ReplaceReferences(const Flux::GraphKind& kind, Flux::GraphDocument& document, const std::string& oldReference,
                                      const std::string& newReference);

        // Le code des graphes part avec la DLL du jeu : à rendre avant de la décharger, à refaire avec la nouvelle.
        void ReleaseGame();
        void RestoreGame(Flux::Engine& engine);

        private:
        struct OpenGraph
        {
            std::filesystem::path path; // vide : fichier supprimé, à enregistrer sous un autre nom
            std::filesystem::file_time_type savedTime{};
            Flux::UI::Icon icon = Flux::UI::Icon::File;
            std::string kindName;
            std::string extension;
            std::string error; // le jeu recompilé ne sait plus le lire
            GraphSheet sheet;
            GraphCanvas canvas;

            std::string GetName() const;
        };

        OpenGraph* GetActive() { return m_active >= 0 ? m_open[static_cast<std::size_t>(m_active)].get() : nullptr; }
        bool Save(Flux::Engine& engine, OpenGraph& open);
        bool ConfirmSave(Flux::Engine& engine, OpenGraph& open);
        void Undo(bool redo);
        void ReloadIfChanged(OpenGraph& open);
        // Pendant Jouer : où en est chaque nœud du graphe affiché, dans m_states ; vide si le jeu ne le déroule pas.
        void WatchGame(Flux::Engine& engine, OpenGraph& open);
        void DrawPanel(Flux::Engine& engine, OpenGraph& open);

        std::vector<std::unique_ptr<OpenGraph>> m_open;
        int m_active = -1;
        bool m_opened = false;
        const OpenGraph* m_shown = nullptr; // affiché à l'image précédente
        std::chrono::steady_clock::time_point m_lastCheck{};
        std::vector<Flux::GraphNodeState> m_states;
    };
}
