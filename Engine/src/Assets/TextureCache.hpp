#pragma once

#include "Flux/Assets/Image.hpp"
#include "Flux/Export.hpp"

#include <cstdint>
#include <filesystem>
#include <vector>

namespace Flux {
    // Images des modèles compressées en BC7 (BC5 pour les normales) avec tous leurs mips, gardées sur disque : la compression d'une 4096 prend
    // plusieurs secondes, elle n'est faite qu'une fois par contenu d'image. Le fichier est nommé d'après une empreinte
    // des pixels et des réglages : une image modifiée a une autre empreinte, une image copiée dans deux modèles
    // n'est compressée qu'une fois, et rien ne dépend du chemin ni de la date.

    // Ce que l'image porte, qui décide des mips et de la mesure d'erreur de la compression.
    enum class TextureUse : std::uint8_t {
        Color, // couleur sRGB : mips moyennés en lumière, erreur pesée comme l'œil la voit
        Data, // rugosité, occlusion, masques, normales avec hauteur : BC7, mips et erreur canal par canal
        Normal, // carte de normales seule (rouge, vert ; ni hauteur ni autre usage) : BC5, z recalculé par le shader
    };

    struct CompressedTexture
    {
        std::vector<std::uint8_t> blocks; // BC7 ou BC5 (Normal), niveaux à la suite (BC7MipsSize) ; vide : échec
        std::uint32_t levels = 0;
    };

    // alphaCutoff > 0 (couleur d'un matériau à seuil, feuillage) : mips qui gardent la couverture de l'alpha
    // (BuildMipChain). cacheDirectory vide : sans cache. threads : fils qui compressent, celui-ci compris.
    // Appelée depuis plusieurs fils à la fois sans risque, même pour la même image.
    FLUX_API CompressedTexture CompressTexture(const ImageData& image, TextureUse use, float alphaCutoff,
                                               const std::filesystem::path& cacheDirectory, unsigned threads);
}
