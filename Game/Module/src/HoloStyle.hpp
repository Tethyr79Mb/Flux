#pragma once

#include <Flux/UI/Context.hpp>

namespace Flux {
    class Engine;
}

namespace Game {
    // Habillage « hologramme » des fenêtres du jeu : verre bleu-vert aux coins coupés dans un cadre de métal, sections bordées,
    // titres en Rajdhani. Chaque fenêtre garde le sien et l'entoure de PushStyle / PopStyle.
    class HoloStyle {
        public:
        // Montant (crédits, récompense) et ce que le joueur doit faire maintenant : ambre.
        static Flux::Math::LinearColor Amber();
        // Danger, action qui engage.
        static Flux::Math::LinearColor Danger();
        // Emblème de la Concorde, faction du joueur : deux moitiés d'octogone qui tiennent un soleil.
        static void DrawEmblem(Flux::UI::DrawList& list, const Flux::UI::Rect& area, Flux::Math::LinearColor color);

        HoloStyle();
        // La police des titres se charge sur un autre fil : à appeler à chaque image, fenêtre fermée aussi, pour qu'elle soit
        // prête à l'ouverture. Celle du texte sert en attendant. scale : HudView::GetTextScale, si le contenu de la fenêtre suit.
        const Flux::UI::Style& Get(Flux::Engine& engine, float scale = 1.0f);

        private:
        Flux::UI::Style m_style;
        Flux::UI::Style m_scaled;
    };
}
