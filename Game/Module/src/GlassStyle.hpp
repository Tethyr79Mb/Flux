#pragma once

#include <Flux/UI/Context.hpp>

namespace Flux {
    class Engine;
}

namespace Game {
    // Habillage « verre » des fenêtres du jeu : fond bleuté translucide, cartes en relief, listes en creux, titres en
    // Rajdhani. Chaque fenêtre garde le sien et l'entoure de PushStyle / PopStyle.
    class GlassStyle {
        public:
        // Montant (crédits, récompense) : ambre, la couleur de ce qui se gagne ou se paie.
        static Flux::Math::LinearColor Money();

        GlassStyle();
        // La police des titres se charge sur un autre fil : à appeler à chaque image, fenêtre fermée aussi, pour qu'elle soit
        // prête à l'ouverture. Celle du texte sert en attendant.
        const Flux::UI::Style& Get(Flux::Engine& engine);

        private:
        Flux::UI::Style m_style;
    };
}
