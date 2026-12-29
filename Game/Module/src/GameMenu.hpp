#pragma once

namespace Flux {
    class Engine;
}

// Menu du jeu : une rangée d'icônes (personnage, missions, options...) ouverte par une touche, cachée le reste du temps pour
// ne rien masquer en pilotant (Bruno, 2026-12-29). Chaque fenêtre a aussi sa touche directe ; une seule est ouverte à la
// fois. Tant que le menu ou une de ses fenêtres est ouvert, le joueur a sa souris (Engine::HoldCursor).
namespace Game {
    void RegisterGameMenu(Flux::Engine& engine);
    void UnregisterGameMenu(Flux::Engine& engine);
}
