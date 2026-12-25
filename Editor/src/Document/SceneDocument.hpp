#pragma once

#include <expected>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace Flux {
    class Engine;

    namespace UI {
        class Context;
    }
}

namespace FluxEditor {
    // Fichier de la scène éditée : barre de menus « Fichier », raccourcis clavier, titre de la fenêtre,
    // et confirmation avant de perdre des modifications (nouvelle scène, ouverture, fermeture).
    class SceneDocument {
        public:
        // Raccourcis Ctrl+N/O/S ; à appeler à chaque frame, avant les panneaux.
        void HandleShortcuts(Flux::Engine& engine);
        // Éléments du menu « Fichier » (ouvert par l'appelant, qui y ajoute les siens) : scènes, puis Quitter.
        void DrawSceneMenuItems(Flux::UI::Context& ui, Flux::Engine& engine);
        void DrawQuitMenuItem(Flux::UI::Context& ui, Flux::Engine& engine);
        // Boutons de la barre d'outils : nouvelle scène, ouvrir, enregistrer.
        void DrawToolBarItems(Flux::UI::Context& ui, Flux::Engine& engine);
        // Titre de la fenêtre : nom de la scène, étoile si modifiée, projet.
        void UpdateTitle(Flux::Engine& engine);
        // Pendant le jeu : ni ouverture, ni enregistrement (la scène est une copie jetable).
        void SetLocked(bool locked) { m_locked = locked; }
        bool IsLocked() const { return m_locked; }
        // Vrai si une autre scène a remplacé la scène éditée (nouvelle, ouverte) depuis le dernier appel.
        bool TakeReplaced() { return std::exchange(m_replaced, false); }
        // Une modification faite dans l'éditeur (pas l'animation du jeu) : le titre prend une étoile.
        void MarkModified() { m_modified = true; }
        // Fermeture de la fenêtre ou « Quitter » : false si l'utilisateur annule.
        bool ConfirmClose(Flux::Engine& engine);
        // Ouvre une scène (panneau « Contenu »), après avoir proposé d'enregistrer les modifications.
        void OpenFile(Flux::Engine& engine, const std::filesystem::path& path);
        // Ouvre une scène sans rien demander (démarrage de l'éditeur) ; false et message d'erreur en cas d'échec.
        bool Load(Flux::Engine& engine, const std::filesystem::path& path);
        // Pareil, sans fenêtre d'erreur (outils de Claude) : le message d'erreur est rendu.
        std::expected<void, std::string> TryLoad(Flux::Engine& engine, const std::filesystem::path& path);
        bool IsModified() const { return m_modified; }
        const std::filesystem::path& GetPath() const { return m_path; }
        // Le fichier de la scène ouverte a été supprimé : la scène reste en mémoire, sans titre et à enregistrer.
        void ForgetFile(const std::filesystem::path& path);
        // Le fichier de la scène ouverte a été renommé : la suite s'enregistre sous le nouveau nom.
        void FileRenamed(const std::filesystem::path& from, const std::filesystem::path& to);

        // Scènes ouvertes, en onglets au-dessus de la vue (ViewTabs), dans l'ordre d'ouverture. Une seule est chargée :
        // un onglet la remplace par la sienne (en proposant d'enregistrer d'abord). Chemin vide : la scène sans titre,
        // qui n'a d'onglet que tant qu'elle est affichée.
        const std::vector<std::filesystem::path>& GetOpenScenes() const { return m_openScenes; }
        int GetActiveScene() const;
        void ShowScene(Flux::Engine& engine, std::size_t index);
        // Onglets de la session précédente (EditorSession), au démarrage, après le chargement de la scène affichée :
        // seuls leurs chemins sont repris, une scène n'est lue qu'à l'ouverture de son onglet. La scène affichée garde
        // le sien (à sa place dans la liste, sinon en tête).
        void RestoreOpenScenes(const std::vector<std::filesystem::path>& scenes);
        // Ferme l'onglet ; celui de la scène affichée passe d'abord à sa voisine. Le dernier onglet reste.
        void CloseScene(Flux::Engine& engine, std::size_t index);

        private:
        void NewScene(Flux::Engine& engine);
        void Open(Flux::Engine& engine);
        bool Save(Flux::Engine& engine);
        bool SaveAs(Flux::Engine& engine);
        bool WriteTo(Flux::Engine& engine, const std::filesystem::path& path);
        // Propose d'enregistrer les modifications ; false si l'utilisateur annule (ou si l'enregistrement échoue).
        bool ConfirmDiscard(Flux::Engine& engine);
        std::filesystem::path DialogDirectory(const Flux::Engine& engine) const;
        // m_path vient de changer (previous avant) : son onglet prend la place de celui d'avant s'il n'en a pas.
        void TrackOpenScene(const std::filesystem::path& previous);

        std::filesystem::path m_path; // vide : scène jamais enregistrée par l'éditeur
        std::vector<std::filesystem::path> m_openScenes;
        bool m_modified = false;
        bool m_locked = false;
        bool m_replaced = false;
        std::string m_title;          // dernier titre donné à la fenêtre
    };
}
