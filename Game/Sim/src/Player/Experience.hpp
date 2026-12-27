#pragma once

// Progression par l'action : ce que fait le personnage donne de l'expérience, qui fait monter une note. Chaque
// progression (un attribut, un skill) a sa courbe et sa propre expérience ; il n'y a pas de niveau du personnage.
namespace Game::Experience {
    struct Curve
    {
        float cost = 1.0f;      // expérience pour passer de la note reference à la suivante
        float reference = 1.0f;
        float growth = 1.5f;    // chaque point coûte d'autant plus que le précédent
        float max = 10.0f;      // note où l'on n'apprend plus
    };

    // Expérience pour passer de rating à la note suivante.
    float GetCost(const Curve& curve, float rating);
    // Ajoute gained à l'expérience de la note en cours ; vrai si la note a monté.
    bool Gain(const Curve& curve, float& rating, float& experience, float gained);
}
