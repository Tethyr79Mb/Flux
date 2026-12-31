#pragma once

#include <Flux/Scene/Components/Core.hpp>

#include <string>
#include <string_view>

namespace Flux {
    class Engine;
}

// Infos de vol du vaisseau piloté (sorties du moteur le 2026-11-01) : HUD en anneau autour du réticule (vitesse mesurée,
// mode voyage, altitude, vitesse verticale et air près d'une planète d'après Engine::GetFlightState, cap, horizon, vecteur
// vitesse, aide d'atterrissage ; touche K pour le masquer), et en bas de l'écran un message bref et les lignes des autres
// systèmes du jeu (navigation, armes).
namespace Game::FlightInfo {
    // Dernières mesures du vaisseau piloté, pour les écrans du cockpit (valeurs liées « Vol : … », CockpitScreens).
    struct Readout
    {
        bool piloting = false;
        bool nearPlanet = false;
        double speed = 0.0;
        double altitude = 0.0;
        double vertical = 0.0;
        float air = 0.0f;
        float travel = 0.0f;   // mode voyage, de 0 à 1
        float throttle = 0.0f; // poussée des moteurs, de 0 à 1
        float hull = 0.0f;     // points de vie restants, de 0 à 1
        // Près d'une planète seulement. Radians ; assiette positive nez en l'air, roulis positif penché à droite.
        float pitch = 0.0f;
        float roll = 0.0f;
        int heading = -1; // cap depuis le nord vers l'est, en degrés ; -1 : aucun (pôle, nez à la verticale, espace)
        float gear = -1.0f; // train, de 0 (sorti) à 1 (rentré) ; -1 : il ne rentre pas
        Flux::Entity ship = Flux::NullEntity;
    };
    const Readout& GetReadout();

    // Lignes ajoutées sous les infos de vol, une source chacune (nom choisi par le système, dans l'ordre du premier
    // appel) ; vide : aucune. Gardées jusqu'au prochain appel, effacées avec la scène.
    void SetExtra(std::string_view source, std::string_view text);
    // Message bref sous les infos de vol (« Warp coupé »...), effacé après quelques secondes de jeu.
    void ShowMessage(std::string message);
}

namespace Game {
    // Avant les autres affichages du jeu : les infos de vol sont dessinées dessous.
    void RegisterFlightInfo(Flux::Engine& engine);
    void UnregisterFlightInfo(Flux::Engine& engine);
}
