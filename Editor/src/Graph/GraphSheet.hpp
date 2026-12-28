#pragma once

#include <Flux/Core/GraphDocument.hpp>

#include <cstddef>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace FluxEditor {
    // Un graphe ouvert et son historique (un texte par pas), sans fichier ni affichage. Le code du graphe est dans la
    // DLL du jeu : Release le rend avant qu'elle parte, Restore le refait avec la nouvelle.
    class GraphSheet {
        public:
        std::expected<void, std::string> Open(const Flux::GraphKind& kind, std::string_view text);

        // Utilisables seulement si IsReady.
        bool IsReady() const { return m_document != nullptr; }
        const Flux::GraphKind& GetKind() const { return *m_kind; }
        Flux::GraphDocument& GetDocument() { return *m_document; }

        void MarkChanged() { m_changed = true; }
        // Met l'état modifié dans l'historique ; à appeler une fois le geste fini.
        void Commit();
        bool CanUndo() const { return IsReady() && (m_changed || m_position > 0); }
        bool CanRedo() const { return IsReady() && !m_changed && m_position + 1 < m_steps.size(); }
        // false : rien à faire. Les indices des nœuds ne valent plus.
        bool Undo();
        bool Redo();

        // Texte à enregistrer, puis à confirmer une fois écrit.
        std::string GetText();
        void MarkSaved() { m_saved = m_steps[m_position]; }
        void ForgetSaved() { m_saved.clear(); } // fichier supprimé : à enregistrer de nouveau
        bool IsModified() const { return !m_steps.empty() && (m_changed || m_steps[m_position] != m_saved); }

        // Le contenu a changé sans l'utilisateur (un fichier désigné a été renommé, dans le fichier enregistré aussi) :
        // l'historique, qui parle des anciens noms, repart d'ici.
        void Rebase();

        void Release();
        std::expected<void, std::string> Restore(const Flux::GraphKind* kind);

        private:
        bool Show(std::size_t position);

        static constexpr std::size_t MaxSteps = 200;

        const Flux::GraphKind* m_kind = nullptr;
        std::unique_ptr<Flux::GraphDocument> m_document;
        std::vector<std::string> m_steps; // m_steps[m_position] est l'état affiché
        std::size_t m_position = 0;
        std::string m_saved;
        bool m_changed = false; // modifié depuis le dernier pas
    };
}
