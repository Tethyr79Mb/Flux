#pragma once

namespace Flux {
    class Engine;
}

namespace FluxEditor {
    class SceneEditor;
    class UndoHistory;

    // Groupe « Texte » de la barre d'outils : poser un texte à l'écran, puis sa police (celles du dossier Polices/
    // du projet), sa taille et sa couleur, montrées seulement quand un texte est sélectionné (un pas d'annulation
    // chacun ; un texte posé est sélectionné). Les mêmes réglages restent dans l'inspecteur.
    class TextTools {
        public:
        // readOnly : mode Jouer, rien à poser ni à modifier.
        void DrawToolBarItems(Flux::Engine& engine, SceneEditor& sceneEditor, UndoHistory& history, bool readOnly);

        private:
        void Place(Flux::Engine& engine, SceneEditor& sceneEditor, UndoHistory& history);
    };
}
