// Composants : les vaisseaux, leurs sièges et leurs réacteurs.
#pragma once

#include "Flux/Math/Color.hpp"
#include "Flux/Math/Vector3.hpp"

namespace Flux {
    // Réacteur : la flamme qui brûle dans la tuyère et en sort vers le +z de l'entité (l'arrière d'un vaisseau qui
    // regarde vers son -z), plus la lueur qu'elle jette autour. Son origine est au centre de la sortie de la tuyère ;
    // width et height donnent la taille de la sortie (une tuyère rectangulaire fait une flamme plate). Sur un vaisseau
    // (ShipComponent parent), elle suit la poussée de ses moteurs (ShipComponent::throttle) : au ralenti, retirée au
    // fond ; à fond (boost, mode voyage), des langues dépassent. Un effet de rendu, sans collision.
    struct ThrusterComponent
    {
        Math::LinearColor color{0.25f, 0.5f, 1.0f};
        Math::LinearColor warpColor{1.0f, 0.13f, 0.05f}; // en warp (ShipComponent::warpLevel)
        float width = 2.3f;      // m, sortie de la tuyère
        float height = 0.8f;     // m
        // En diamètres de la tuyère (la racine de width x height), pour aller à tous les vaisseaux : ce qui dépasse à
        // pleine poussée (0 : flamme cloisonnée) et la profondeur de la tuyère où elle brûle.
        float reach = 1.1f;
        float depth = 1.1f;
        float intensity = 1.0f;  // éclat de la flamme
        // Poussée montrée en vol quand les moteurs ne poussent pas (en freinant) ; à l'arrêt, la flamme est éteinte.
        float idle = 0.15f;
        float lightLumens = 8.0e6f; // flux de la lumière jetée autour à pleine poussée, en lumens (0 : aucune)
    };

    // Siège : le joueur s'y assoit (touche F, à moins de `reach` mètres de lui) et s'en relève (F). Son origine est
    // au sol, là où se posent les pieds du personnage, et il regarde vers son -z : le personnage assis aussi. Debout,
    // on en sort à un demi-mètre devant. Un siège d'un autre vaisseau que celui du joueur (ou du dehors) le fait
    // monter à bord : avec une grande portée, F près du vaisseau met directement au poste de pilotage. Le poste de pilotage dirige le vaisseau au-dessus de lui (ShipComponent) :
    // souris pour virer et cabrer, Z/S pour pousser en avant ou en arrière, Q/D pour glisser sur les côtés, Maj/Ctrl
    // pour monter et descendre, A/E pour rouler, Espace pour s'arrêter ; vue depuis l'œil du pilote (V : vue extérieure).
    struct SeatComponent
    {
        bool pilot = false;
        Math::Vector3f eye{0.0f, 1.3f, -0.35f}; // œil du personnage assis dans le repère du siège (vue cockpit)
        // Où le personnage se retrouve debout en se relevant, dans le repère du siège : un demi-mètre devant par
        // défaut (là où finit l'animation « se lever »), derrière dans un cockpit trop étroit pour passer devant.
        Math::Vector3f exit{0.0f, 0.0f, -0.5f};
        float reach = 1.5f; // m, distance du personnage au siège pour s'y asseoir
    };

    // Vaisseau ou station : un repère physique à lui. Ses descendants (sol, murs, caisses, personnages) sont simulés
    // dans son repère, avec une gravité artificielle vers son -y (le sol du pont) : on y marche pendant qu'il vole ou
    // tourne, sans glisser. Sa propre collision, s'il en a une, reste dans le repère de son parent (sa coque).
    // Pendant le jeu, il avance et tourne selon sa vitesse, que le pilote change depuis un poste de pilotage
    // (SeatComponent::pilot) ; la vitesse enregistrée est celle du départ.
    struct ShipComponent
    {
        float gravity = 9.81f;         // m/s², gravité artificielle ; 0 : apesanteur à bord
        Math::Vector3f velocity;       // m/s, dans les axes du vaisseau (-z : vers l'avant)
        Math::Vector3f angularVelocity; // °/s autour de ses axes (y : virer, x : tangage, z : roulis)
        float maxSpeed = 100.0f;       // m/s, en marche avant (le quart en arrière)
        float acceleration = 10.0f;    // m/s², moteurs à fond
        // Rotation commandée par le pilote, par axe (x : tangage, y : lacet, z : roulis) : vitesse au plus (°/s), et
        // accélération (°/s²) avec laquelle les propulseurs la prennent ou l'arrêtent. Une accélération faible donne
        // un vaisseau lourd, qui met du temps à entrer dans un virage et à en sortir.
        Math::Vector3f turnRate{30.0f, 25.0f, 50.0f};
        Math::Vector3f turnAcceleration{60.0f, 50.0f, 100.0f};
        float strafeSpeed = 10.0f;     // m/s, glissement sur les côtés, montée et descente (décoller, se poser)
        // Glissement vif (ShipInput::agile), pour esquiver : sa vitesse, en part de maxSpeed (jamais
        // sous strafeSpeed), et la poussée des propulseurs de côté, en multiple de acceleration. Cette poussée rattrape
        // aussi la dérive des virages.
        float agileStrafe = 0.3f;
        float agileThrust = 2.0f;
        // Aide au pilotage là où il y a une gravité (planète, sol) : sans roulis commandé, les ailes reviennent à plat
        // (ShipComponent::levelRate), et le lacet tourne autour de la verticale du lieu. Éteinte par défaut (le vaisseau
        // garde l'assiette qu'on lui donne) ; touche H en vol. Allumée, elle s'efface en orbite (ShipInput::level).
        bool levelAssist = false;
        float levelRate = 1.5f;        // 1/s : vitesse de retour à plat (1,5 : l'inclinaison fond de 78 % par seconde)
        // Dans l'atmosphère d'une planète : vitesse à laquelle l'air range sa vitesse derrière son nez (1/s, au sol,
        // moins haut où l'air est moins dense ; comme un avion porté par ses ailes). Dans l'espace, rien : il garde
        // son inertie.
        float airGrip = 2.0f;
        // Boost (Maj tenue) : vitesse max et accélération multipliées d'autant, le vaisseau fonce vers l'avant ;
        // relâché, il revient à sa vitesse max.
        float boost = 2.0f;
        // Mode voyage (Tab : allumer, éteindre) : monte en régime en travelSpoolTime secondes jusqu'à travelFactor fois
        // sa vitesse max et son accélération ; il vire alors plus lentement (le tiers) et sa vitesse suit son nez.
        // Dans l'espace et la haute atmosphère, de plus en plus bridé à mesure que l'air s'épaissit ; l'air épais (vers
        // 6 km d'altitude sur Terre), le frein ou un atterrissage le coupent.
        float travelFactor = 10.0f;
        float travelSpoolTime = 3.0f;
        // Sans pilote, il tombe avec la gravité du lieu (planète, monde) jusqu'à se poser ; décoché : il reste où il
        // est (station, vaisseau amiral en orbite). Seulement à la racine de la scène et avec une collision.
        bool fallsWithoutPilot = true;
        // Pendant le jeu (non enregistrés) : posé sur le décor (ni rotation ni déplacement à plat), et vitesse de
        // croisière vers l'avant que le pilote a choisie (m/s ; négative : en arrière).
        bool grounded = false;
        float cruiseSpeed = 0.0f;
        bool travel = false;     // mode voyage demandé
        float travelLevel = 0.0f; // régime du mode voyage, de 0 (éteint) à 1
        // Poussée des moteurs vers l'avant, de 0 (coupés) à 1 (boost, mode voyage) : flammes des réacteurs
        // (ThrusterComponent). Retombe à 0 sans pilote.
        float throttle = 0.0f;
        // Régime du warp, de 0 (éteint) à 1 (chargé), tenu par le jeu : couleur des flammes (ThrusterComponent).
        float warpLevel = 0.0f;
        // Mené par un système du jeu (pilote automatique, warp) : le pilote ne le commande pas (Ships::Update), il ne
        // tombe pas et la physique ne le laisse pas au repos.
        bool autopilot = false;
        // Sans collision ni sol cherché sous lui (warp lancé : des milliers de km par image).
        bool passThrough = false;
    };
}
