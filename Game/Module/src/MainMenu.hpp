#pragma once

namespace Flux {
    class Engine;
}

// Menu principal (scenes/Menu.scene.json) : un dessin du jeu dans le cadre de Interfaces/MenuPrincipal.fluxui, qui remplit la
// vue. Souris, flèches et Entrée, ou croix et A de la manette.
namespace Game {
    void RegisterMainMenu(Flux::Engine& engine);
    void UnregisterMainMenu(Flux::Engine& engine);
}
