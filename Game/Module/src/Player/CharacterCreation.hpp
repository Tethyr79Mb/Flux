#pragma once

namespace Flux {
    class Engine;
}

// Menu de création du personnage (scène CharacterCreation, ouverte depuis la Sélection). La scène porte le personnage
// et des zones du visage (FaceZoneComponent, enfants posés sur l'os de la tête) : la zone sous la souris s'éclaire, un
// clic ouvre sa fenêtre de curseurs (liaisons « Forme : <nom> », une par forme du modèle). Clic droit glissé : tourner
// autour du visage ; molette : approcher. Boutons (fonctions C++) : « Personnage aléatoire », « Réinitialiser le
// personnage », « Valider le personnage » (apparence gardée dans Joueur.json, envoyée au serveur pour rejoindre).
namespace Game {
    void RegisterCharacterCreation(Flux::Engine& engine);
    void UnregisterCharacterCreation(Flux::Engine& engine);
}
