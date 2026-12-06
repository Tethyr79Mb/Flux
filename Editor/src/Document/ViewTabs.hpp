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
    class InterfaceEditor;
    class ModelViewer;

    // Onglets au-dessus de la vue, comme les onglets d'éditeurs d'Unreal : la scène, puis les interfaces et les modèles
    // ouverts. Un seul est affiché dans la vue : l'éditeur d'interface ou le visualiseur de modèles la remplace alors.
    class ViewTabs {
        public:
        // Rien sans interface ni modèle ouverts ; retourne la place qui reste pour la vue. Après la disposition
        // (EditorLayout::Update), avant les panneaux. Le dernier ouvert (Contenu, outils de Claude) passe devant.
        Flux::UI::Rect Draw(Flux::Engine& engine, const Flux::UI::Rect& view, InterfaceEditor& interfaces,
                                   ModelViewer& models);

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
    };
}
