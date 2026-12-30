// Composants : textes, images et écrans d'interface.
#pragma once

#include "Flux/Math/Color.hpp"

#include <cstdint>
#include <string>

namespace Flux {
    // Point de l'écran (ou de la vue de l'éditeur) auquel un élément d'interface est accroché.
    enum class ScreenAnchor : std::uint8_t {
        TopLeft,
        Top,
        TopRight,
        Left,
        Center,
        Right,
        BottomLeft,
        Bottom,
        BottomRight,
    };

    // Texte collé à l'écran (titre, menu), dessiné par-dessus la 3D. La transformation de l'entité est ignorée.
    // Taille et décalage sont en pixels d'un écran de 1080 lignes (ScreenUi::ReferenceHeight) : le texte garde
    // la même place dans toutes les résolutions, et dans la vue de l'éditeur.
    struct ScreenTextComponent
    {
        std::string text = "Texte";
        // Police du projet (.ttf, .otf), chemin relatif au dossier des assets (« Polices/Orbitron.ttf ») ; vide, ou
        // fichier illisible : Arimo, la police de l'interface.
        std::string font;
        float size = 64.0f;
        Math::LinearColor color{1.0f, 1.0f, 1.0f};
        ScreenAnchor anchor = ScreenAnchor::Center; // aussi le point du texte placé sur l'ancre (centre sur centre...)
        float offsetX = 0.0f; // vers la droite
        float offsetY = 0.0f; // vers le bas
    };

    // Manière dont une image à l'écran occupe la vue.
    enum class ScreenImageFit : std::uint8_t {
        Size,    // largeur et hauteur données (ou celles du fichier), placée par l'ancre et le décalage
        Stretch, // étirée sur toute la vue, proportions perdues
        Cover,   // couvre toute la vue en gardant ses proportions, le surplus est rogné (fond d'écran)
    };

    // Image collée à l'écran (logo, fond d'écran), dessinée par-dessus la 3D comme ScreenTextComponent, avec les
    // mêmes unités (pixels d'un écran de 1080 lignes).
    struct ScreenImageComponent
    {
        std::string image; // chemin relatif au dossier des assets du projet, avec des « / » (textures/logo.png)
        Math::LinearColor tint{1.0f, 1.0f, 1.0f}; // multiplie les couleurs de l'image (blanc : inchangées)
        float opacity = 1.0f;
        ScreenImageFit fit = ScreenImageFit::Size;
        // 0 : taille du fichier (1 pixel de l'image = 1 pixel de référence) ; une seule à 0 : proportions gardées.
        float width = 0.0f;
        float height = 0.0f;
        ScreenAnchor anchor = ScreenAnchor::Center;
        float offsetX = 0.0f;
        float offsetY = 0.0f;
    };

    // Interface construite dans l'éditeur d'interface (fichier .fluxui : fenêtres, boutons, cases...), affichée à
    // l'écran par-dessus la 3D comme les textes et les images. Pendant le jeu, elle réagit à la souris.
    struct InterfaceComponent
    {
        std::string file; // chemin relatif au dossier des assets, avec des « / » (interfaces/Menu.fluxui)
    };

    // Écran posé dans la scène (tableau de bord d'un cockpit, borne) : rectangle de width x height m centré sur l'entité,
    // face visible vers +z (l'avant d'un vaisseau est vers -z : un écran devant le pilote le regarde sans rotation).
    // L'interface `file` y est dessinée à chaque image où il est vu, dans une texture de `resolution` lignes (colonnes
    // selon ses proportions), lue comme sa lumière propre : lisible quelle que soit l'exposition, comme un vrai écran.
    struct WorldScreenComponent
    {
        std::string file; // interface (.fluxui), relative au dossier des assets
        float width = 0.4f;
        float height = 0.3f;
        std::int32_t resolution = 512;
        float luminance = 250.0f; // cd/m² du blanc (un écran de bureau : 250 ; en plein soleil : 1000)
        float roughness = 0.15f;  // vitre de l'écran : 0 miroir, 1 mate
    };

    // Étiquette flottante : un texte accroché à un point de la scène (le nom d'un matériau au-dessus de sa sphère),
    // dessiné à plat face à l'écran et toujours de la même taille, par-dessus la 3D (les objets devant ne le cachent
    // pas). Taille en pixels d'un écran de 1080 lignes, comme ScreenTextComponent.
    struct WorldLabelComponent
    {
        std::string text = "Étiquette";
        float size = 24.0f;
        Math::LinearColor color{1.0f, 1.0f, 1.0f};
        float height = 0.0f;      // m, le long du haut de l'entité (son +y tourné) : au-dessus de l'objet
        float maxDistance = 0.0f; // m ; au-delà, cachée ; 0 : visible de partout
        bool background = true;   // fond sombre derrière le texte, lisible sur un ciel clair
    };
}
