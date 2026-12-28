#pragma once

#include "Flux/Export.hpp"
#include "Flux/Math/Color.hpp"
#include "Flux/Math/Vector2.hpp"

namespace Flux::UI {
    class DrawList;

    // Pictogrammes de l'éditeur, tirés de la police Lucide (assets/fonts/Icons.ttf, Engine/tools/MakeIconFont.py) et
    // rendus en MSDF dans l'atlas de la police de l'interface : nets à toutes les tailles, des lignes d'arbre (13 pixels)
    // aux vignettes (48 pixels). Un seul style de trait ; la couleur dit la famille (vaisseaux, lumières, planètes...).
    enum class Icon {
        None,
        Folder,
        File,
        Scene,       // fichier de scène : un clap
        Cube,
        Model,       // modèle 3D : un cube orange
        Prefab,      // prefab (fichier ou exemplaire dans la scène) : un cube bleu vif
        Character,
        Ship,
        Collider,    // boîte en fil de fer
        Seat,
        Text,
        Image,
        SceneChange, // flèche vers une autre scène
        Light,       // ampoule
        Sound,       // haut-parleur et ondes
        Sky,         // ciel étoilé : un disque bleu nuit, une lune et des étoiles
        Planet,      // planète ocre avec un anneau
        Component,   // composant du jeu, sans pictogramme à lui
        Empty,       // objet sans composant
        Window,      // fenêtre d'interface (aussi un fichier .fluxui) : barre de titre et fond
        Frame,       // cadre d'interface
        Button,
        Checkbox,
        Slider,
        ProgressBar, // barre de progression d'interface, remplie aux deux tiers
        Tabs,        // onglets d'interface : trois onglets, le premier choisi, sur une page
        ScrollArea,  // zone de défilement : des lignes et un ascenseur à droite
        Dropdown,    // liste déroulante : un champ avec sa flèche, deux choix dessous
        // Commandes et panneaux de l'éditeur.
        Play,      // triangle vert
        Pause,     // deux barres
        Stop,      // carré rouge
        Plus,
        Camera,
        Inspector, // trois réglettes
        Place,     // un cube et un plus : poser des objets
        Content,   // dossier ouvert : fichiers du projet
        Search,    // loupe
        Console,   // terminal : « >_ »
        Save,      // disquette
        Undo,      // flèche courbe vers la gauche
        Redo,      // flèche courbe vers la droite
        Move,      // quatre flèches : déplacer
        Rotate,    // cercle fléché : tourner
        Scale,     // petit carré dans un grand, flèche en diagonale : mettre à l'échelle
        Settings,  // roue dentée
        Up,        // flèche vers le haut : dossier parent
        Grid,      // grille au sol, vue en perspective
        DropToGround, // flèche vers le bas posée sur un trait de sol : poser au sol
        // Messages de la console : information, avertissement, erreur.
        Info,      // disque bleu, « i »
        Warning,   // triangle jaune, « ! »
        Error,     // disque rouge, croix
        // Ajoutés ensuite (à la fin : les valeurs d'avant ne changent pas pour le module du jeu).
        Tree,      // sapin : espèce d'arbre (fichier .espece.json)
        Biome,     // sapin et feuillu sur une colline : biome (fichier .biome.json)
        // Onglets de l'inspecteur (groupes de réglages d'une planète...).
        Mountain,    // deux sommets enneigés : relief
        Ground,      // couches de sol (herbe, terre, roche) : couleurs et textures du sol
        Thermometer, // climat (températures, humidité)
        Wave,        // vagues : océan
        Atmosphere,  // planète entourée d'un halo bleu
        Cloud,
        Orbit,       // soleil et planète sur son ellipse
        // Catégories de la fenêtre Paramètres.
        Monitor,     // écran sur son pied : graphismes
        Keyboard,    // clavier : touches
        // Menu d'un composant dans l'inspecteur.
        More,        // trois points verticaux : ouvre un menu
        Reset,       // flèche circulaire : valeurs par défaut
        Copy,
        Paste,
        Trash,       // corbeille : retirer
        // Panneau Scène.
        Eye,         // œil : objet visible
        EyeOff,      // œil barré : objet caché
        Filter,      // entonnoir de lignes : filtrer par type
        Code,        // chevrons « </> » : ouvrir le code source
        Build,       // marteau : recompiler
        List,        // lignes à puces : affichage en liste
        // Modificateurs du relief d'une planète (onglets de l'inspecteur).
        Crater,      // disque marqué en son centre : cratères
        Erosion,     // gouttes d'eau : érosion
        Experiment,  // fiole : réglage à l'essai
        Graph,       // deux cases reliées : fichier en graphe de nœuds (mission)
    };

    // Couleur propre à l'icône (famille d'objets, état d'une commande), ou neutral pour une icône sans famille.
    FLUX_API Math::LinearColor GetIconColor(Icon icon, Math::LinearColor neutral);

    // Dessine l'icône dans le carré [min, min + size], dans sa couleur (GetIconColor). Rien si la police de l'interface
    // n'a pas de pictogrammes (tests sans GPU).
    FLUX_API void DrawIcon(DrawList& list, Icon icon, Math::Vector2f min, float size,
                           Math::LinearColor neutral = Math::LinearColor::FromSrgb8(176, 183, 196));
}
