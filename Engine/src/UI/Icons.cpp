// Pictogrammes de l'éditeur : glyphes de la police d'icônes, dans l'atlas de la police de l'interface.
#include "Flux/UI/Icons.hpp"

#include "Flux/Graphics/Font.hpp"
#include "Flux/UI/DrawList.hpp"

#include <cmath>

namespace Flux::UI {
    using Math::LinearColor;
    using Math::Vector2f;

    namespace {
        // Familles d'objets : la même couleur dans la scène, le Contenu et l'inspecteur, pour reconnaître d'un coup
        // d'œil un vaisseau, une lumière ou une planète. Teintes claires et peu saturées, lisibles sur les fonds sombres.
        const LinearColor FolderColor = LinearColor::FromSrgb8(214, 176, 98);
        const LinearColor SceneColor = LinearColor::FromSrgb8(232, 128, 108);
        const LinearColor ModelColor = LinearColor::FromSrgb8(236, 160, 80);
        const LinearColor PrefabColor = LinearColor::FromSrgb8(96, 160, 244);
        const LinearColor CharacterColor = LinearColor::FromSrgb8(126, 210, 122);
        const LinearColor ShipColor = LinearColor::FromSrgb8(94, 200, 232);
        const LinearColor LightColor = LinearColor::FromSrgb8(240, 206, 90);
        const LinearColor SoundColor = LinearColor::FromSrgb8(120, 214, 190);
        const LinearColor SkyColor = LinearColor::FromSrgb8(162, 142, 240);
        const LinearColor InterfaceColor = LinearColor::FromSrgb8(104, 214, 168);
        const LinearColor VegetationColor = LinearColor::FromSrgb8(122, 200, 110);
        const LinearColor PlayColor = LinearColor::FromSrgb8(110, 220, 132);
        const LinearColor StopColor = LinearColor::FromSrgb8(232, 96, 96);
        const LinearColor InfoColor = LinearColor::FromSrgb8(96, 150, 236);
        const LinearColor WarningColor = LinearColor::FromSrgb8(240, 200, 80);
    }

    LinearColor GetIconColor(Icon icon, LinearColor neutral) {
        switch (icon) {
            case Icon::Folder:
            case Icon::Content:
                return FolderColor;
            case Icon::Scene:
            case Icon::SceneChange:
                return SceneColor;
            case Icon::Cube:
            case Icon::Model:
                return ModelColor;
            case Icon::Prefab:
                return PrefabColor;
            case Icon::Character:
                return CharacterColor;
            case Icon::Ship:
            case Icon::Wave:
                return ShipColor;
            case Icon::Light:
                return LightColor;
            case Icon::Sound:
                return SoundColor;
            case Icon::Sky:
            case Icon::Planet:
            case Icon::Atmosphere:
            case Icon::Orbit:
                return SkyColor;
            case Icon::Text:
            case Icon::Image:
            case Icon::Window:
            case Icon::Frame:
            case Icon::Button:
            case Icon::Checkbox:
            case Icon::Slider:
            case Icon::ProgressBar:
            case Icon::Tabs:
            case Icon::ScrollArea:
            case Icon::Dropdown:
                return InterfaceColor;
            case Icon::Tree:
            case Icon::Biome:
                return VegetationColor;
            case Icon::Mountain:
            case Icon::Crater:
            case Icon::Erosion:
                return FolderColor; // famille du relief
            case Icon::Thermometer:
                return SceneColor;
            case Icon::Play:
                return PlayColor;
            case Icon::Stop:
            case Icon::Error:
                return StopColor;
            case Icon::Info:
                return InfoColor;
            case Icon::Warning:
                return WarningColor;
            default:
                return neutral;
        }
    }

    void DrawIcon(DrawList& list, Icon icon, Vector2f min, float size, LinearColor neutral) {
        const Glyph* glyph = list.GetFont().FindIcon(static_cast<int>(icon));
        if (!glyph) {
            return;
        }
        // Le glyphe est dessiné dans le carré [0, 1] x [-1, 0] de son em (ligne de base en bas) : décalé d'un em vers
        // le bas pour tomber dans [min, min + size]. Coin arrondi au pixel : des traits fins restent nets.
        const Vector2f origin{std::round(min.x), std::round(min.y) + size};
        list.AddGlyph(*glyph, origin, size, GetIconColor(icon, neutral));
    }
}
