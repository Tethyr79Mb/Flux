// Composants : le ciel, le monde de la scène, le soleil et les orbites.
#pragma once

#include "Flux/Math/Color.hpp"

#include <cstdint>
#include <string>

namespace Flux {
    // Ciel de la scène, autour de tout et à l'infini : un fond, la lumière ambiante et ce que reflètent les surfaces
    // lisses, plus le soleil (lumière principale et ses ombres) s'il n'y a pas de SunComponent. Généré (nébuleuse, bande galactique, étoiles) ou
    // tiré d'une image panoramique. Un seul ciel compte ; sans ciel, pas de fond (couleur unie), une lumière ambiante
    // grise et le soleil par défaut.
    struct SkyComponent
    {
        // Panorama (image 2:1, projection équirectangulaire) relatif aux assets ; vide : ciel généré.
        std::string image;
        // Luminance du fond (le blanc du panorama, ou la nébuleuse générée), en cd/m², comme celle de la lumière qu'il
        // donne. Le vrai ciel de nuit est bien plus sombre (0,001) : 20, avec l'exposition qui s'arrête à EV100 3, le
        // montre comme avant les unités physiques dans le noir de l'espace, et une planète éclairée en vue l'efface.
        float luminance = 20.0f;
        // Lumière ambiante et reflets : multiplie ce que le ciel éclaire (un ciel sombre éclaire peu).
        float ambient = 3.0f;
        // Ciel généré : le même pour une même graine.
        std::int32_t seed = 1;
        Math::LinearColor nebulaColor{0.30f, 0.10f, 0.45f};
        Math::LinearColor nebulaColor2{0.05f, 0.25f, 0.45f};
        float nebula = 0.6f;   // 0 : aucune nébuleuse, 1 : très dense
        float galaxy = 0.5f;   // bande de la galaxie (une traînée laiteuse sur un grand cercle)
        float stars = 0.5f;    // 0 : aucune étoile, 1 : beaucoup
        float starBrightness = 1.0f;
        // Soleil : d'où vient sa lumière, en degrés (hauteur au-dessus de l'horizon, direction autour de la verticale).
        float sunElevation = 63.0f;
        float sunAzimuth = 53.0f;
        Math::LinearColor sunColor{1.0f, 0.96f, 0.9f};
        float sunIlluminance = 116000.0f; // lux, sur une surface face au soleil (le Soleil vu de la Terre : 100 000 à 120 000)
        float sunSize = 1.5f;       // diamètre apparent du disque, en degrés
        // Exposition. Automatique : l'image s'éclaircit dans le noir et s'assombrit face au soleil, comme l'œil, entre
        // ses bornes en EV100 (plein soleil 15, ciel couvert 12, intérieur éclairé 7, pleine lune -2).
        bool autoExposure = true;
        float exposure = 0.0f;  // décalage de l'exposition automatique, en stops ; sans elle, réglage fixe : EV100 = 14,4 - exposure
        // Scène la plus sombre suivie (au-delà, l'image s'assombrit). Plus bas, dans le noir de l'espace, l'exposition
        // s'ouvrait tant que le reflet d'une verrière voilait tout l'écran.
        float minEv100 = 3.0f;
        float maxEv100 = 17.0f; // scène la plus claire suivie (au-delà, l'image se brûle) ; dans l'espace, au plus le plein soleil
        float adaptationSpeed = 3.0f; // par seconde, vers plus clair (3 : presque fini en une seconde) ; 3 fois moins vite vers plus sombre
        // Dans l'espace (hors de l'air d'une planète et d'un Intérieur), l'œil ne s'habitue pas au noir plus de ce nombre
        // de stops sous le gris moyen au soleil : le côté nuit d'une planète reste sombre.
        float spaceAdaptation = 3.0f;
        // Occlusion ambiante (GTAO, si les réglages graphiques l'activent) : la lumière ambiante assombrie dans les coins,
        // sous et entre les objets. Portée des obstacles (m), force (0 : aucune, 1 : normale), part de la fin de la
        // portée où un obstacle compte de moins en moins.
        float occlusionRadius = 2.0f;
        float occlusionIntensity = 1.0f;
        float occlusionFalloff = 0.6f;
        // Ombres de contact du soleil (si les réglages graphiques les activent, sans ray tracing) : distance cherchée vers
        // le soleil (m) et épaisseur supposée des objets vus (m), derrière laquelle la lumière passe.
        float contactShadowLength = 0.3f;
        float contactShadowThickness = 0.05f;
    };

    // Réglages du monde de la scène (comme les World Settings d'Unreal) : la gravité et l'air hors des planètes et des
    // vaisseaux, qui ont les leurs. Un seul compte ; sans lui, comme ses valeurs par défaut.
    struct WorldComponent
    {
        float gravity = 9.81f; // m/s², vers le -y du monde ; 0 : apesanteur (l'espace)
        float air = 0.0f;      // densité de l'air : 0 aucun, 1 comme au sol sur Terre (le vaisseau y est porté)
        // Freinage par l'air, ici comme dans l'atmosphère des planètes : la vitesse de chute qu'un objet simulé ou un
        // personnage ne dépasse pas dans un air comme sur Terre, sous 9,81 m/s². Plus d'air ou moins de gravité :
        // il tombe moins vite.
        float terminalSpeed = 55.0f; // m/s (un parachutiste à plat)
    };

    // Soleil : l'étoile de la scène, un objet posé dans l'espace (loin : la Terre est à 150 millions de km du sien). Sa
    // lumière, ses ombres et son disque dans le ciel viennent de sa position : sur une planète, il est haut à midi d'un
    // côté, se lève ou se couche sur le bord, et il fait nuit de l'autre côté. Il remplace le soleil du Ciel (hauteur
    // et direction) ; un seul compte. Ni lui ni la planète ne bougent pendant le jeu : pas de cycle jour / nuit.
    // Reflets du soleil dans l'objectif de la caméra.
    enum class SunRays : std::uint8_t {
        Star,   // branches d'étoile fines autour du disque
        Streak, // long trait horizontal de la couleur du disque, comme dans EVE Online
        None,
    };

    struct SunComponent
    {
        Math::LinearColor color{1.0f, 0.96f, 0.9f};    // couleur du disque vu dans le ciel
        Math::LinearColor lightColor{1.0f, 1.0f, 1.0f}; // couleur de la lumière (blanche, comme celle du Soleil)
        float illuminance = 116000.0f; // lux, sur une surface face à lui (le Soleil vu de la Terre : 100 000 à 120 000)
        float size = 0.53f;      // diamètre apparent du disque, en degrés (le Soleil vu de la Terre)
        SunRays rays = SunRays::Star;
    };

    // Orbite autour du Soleil de la scène (SunComponent), pour ranger un système autour de son étoile comme dans EVE
    // Online : l'objet (une planète, en général) est à `distance` millions de km du soleil, à `angle` degrés autour de
    // lui dans le plan horizontal (0 : vers +x) et `inclination` degrés au-dessus. Rien ne tourne pendant le jeu.
    // Distance nulle : prise de la position actuelle (Orbits::Update). Un enfant (une lune, enfant de sa planète) tourne
    // autour de son parent, dans le plan de son équateur. Ce qui est posé près d'une planète sans en être l'enfant ne
    // la suit pas quand l'orbite change.
    struct OrbitComponent
    {
        double distance = 0.0;
        double angle = 0.0;
        double inclination = 0.0;
    };
}
