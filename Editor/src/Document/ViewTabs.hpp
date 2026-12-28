#pragma once

#include <Flux/UI/Context.hpp>
#include <Flux/UI/Icons.hpp>

#include <optional>
#include <span>
#include <string>
#include <vector>

namespace Flux {
    class Engine;
}

namespace FluxEditor {
    class GraphEditor;
    class InterfaceEditor;
    class ModelViewer;
    class SceneDocument;

    // Onglets au-dessus de la vue, comme les onglets de documents de Godot ou d'Unreal : les scènes ouvertes, puis les
    // interfaces et les modèles. Un seul est affiché dans la vue : l'éditeur d'interface ou le visualiseur de modèles la
    // remplace alors ; un onglet de scène y remet la scène, et charge la sienne si c'en est une autre.
    class ViewTabs {
        public:
        // Retourne la place qui reste pour la vue. Après la disposition (EditorLayout::Update), avant les panneaux. Le
        // dernier ouvert (Contenu, outils de Claude) passe devant.
        Flux::UI::Rect Draw(Flux::Engine& engine, const Flux::UI::Rect& view, SceneDocument& document,
                            InterfaceEditor& interfaces, ModelViewer& models, GraphEditor& graphs);

        // Sélecteur d'espace de travail dans la barre d'outils, comme 2D / 3D / Script chez Godot : Scène, Interface,
        // Modèle, Mission (les graphes du jeu). Les trois derniers rouvrent le dernier onglet affiché de leur sorte (grisés
        // s'il n'y en a aucun).
        void DrawWorkspaces(Flux::UI::Context& ui, InterfaceEditor& interfaces, ModelViewer& models, GraphEditor& graphs, bool playing);

        private:
        struct Tab
        {
            std::string label;
            Flux::UI::Icon icon = Flux::UI::Icon::Scene;
            bool closable = true;
        };
        struct Clicks
        {
            std::optional<int> clicked;
            std::optional<int> closed;
        };
        // Barre d'onglets (tabs[active] choisi) en haut de view ; rest : la place en dessous.
        static Clicks DrawBar(Flux::Engine& engine, const Flux::UI::Rect& view, std::span<const Tab> tabs, int active,
                              Flux::UI::Rect& rest);

        std::vector<Tab> m_tabs; // gardée d'une image à l'autre : pas d'allocation par image
        int m_lastInterface = 0; // dernier onglet affiché de chaque sorte (DrawWorkspaces)
        int m_lastModel = 0;
        int m_lastGraph = 0;
    };
}
