#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace Flux {
    // Mise à l'échelle de l'image (réglage du joueur et de l'éditeur). Natif : la scène est dessinée à la taille de
    // la vue, lissée par notre anticrénelage temporel (shaders/Temporal.slang). FSR : AMD FidelityFX Super Resolution
    // 3.1 ; la scène est dessinée plus petite (GetRenderScale de chaque côté), puis FSR l'agrandit à la taille de la vue
    // en reprenant les images précédentes. Moins de pixels à dessiner : plus d'images/s quand le GPU limite, rien
    // quand c'est le CPU. FSR Natif AA dessine à 100 % : FSR sert seulement d'anticrénelage.
    enum class Upscaling : std::uint8_t { Native, FsrNativeAA, FsrQuality, FsrBalanced, FsrPerformance, FsrUltraPerformance };
    constexpr Upscaling DefaultUpscaling = Upscaling::FsrQuality; // choix de Bruno du 2026-10-25
    constexpr std::size_t UpscalingCount = 6;
    // Dans l'ordre de l'énumération : nom dans les fichiers de réglages, nom à l'écran.
    constexpr std::array<std::string_view, UpscalingCount> UpscalingKeys{"native", "fsr-native-aa", "fsr-quality",
                                                                         "fsr-balanced", "fsr-performance",
                                                                         "fsr-ultra-performance"};
    constexpr std::array<std::string_view, UpscalingCount> UpscalingLabels{"Natif (TAA)", "FSR Natif AA", "FSR Qualité",
                                                                           "FSR Équilibré", "FSR Performance",
                                                                           "FSR Ultra Performance"};
    // Netteté ajoutée par FSR après l'agrandissement (RCAS), de 0 à 1.
    constexpr float DefaultSharpness = 0.5f;

    constexpr bool IsFsr(Upscaling upscaling) {
        return upscaling != Upscaling::Native;
    }

    // Taille dessinée sur taille de la vue, de chaque côté (rapports d'AMD : 1,5 ; 1,7 ; 2 ; 3).
    constexpr float GetRenderScale(Upscaling upscaling) {
        switch (upscaling) {
            case Upscaling::FsrQuality: return 1.0f / 1.5f;
            case Upscaling::FsrBalanced: return 1.0f / 1.7f;
            case Upscaling::FsrPerformance: return 0.5f;
            case Upscaling::FsrUltraPerformance: return 1.0f / 3.0f;
            case Upscaling::Native:
            case Upscaling::FsrNativeAA: break;
        }
        return 1.0f;
    }

    // Taille de vue que FSR 4 traite sans défaut (non documenté par AMD). Avec une autre, le bas de l'image scintillait
    // (vue de 1163 x 658 dans l'éditeur, RX 7700 XT, 2026-12-30), et une taille impaire laissait la dernière ligne et la
    // dernière colonne sans les écrire (2026-12-22).
    constexpr std::uint32_t FsrViewAlignment = 8;

    // Côté d'une vue (pixels) agrandi au multiple de FsrViewAlignment.
    constexpr std::uint32_t AlignFsrView(std::uint32_t size) {
        return (size + FsrViewAlignment - 1) / FsrViewAlignment * FsrViewAlignment;
    }

    // Angle vertical (radians) d'une image de `total` lignes dont les `visible` lignes du milieu couvrent `fov`.
    inline float WidenFov(float fov, std::uint32_t visible, std::uint32_t total) {
        if (visible == total) {
            return fov;
        }
        return 2.0f * std::atan(std::tan(0.5f * fov) * static_cast<float>(total) / static_cast<float>(visible));
    }

    // Ce qui multiplie les dérivées des UV des textures. Le GPU choisit leur niveau de détail pour la petite image
    // dessinée : agrandie, elle serait floue. Biais de mip conseillé par AMD pour FSR, log2(rendu / vue) - 1, soit la
    // moitié du rapport sur les dérivées ; le -1 parce que FSR réunit plusieurs images décalées, plus fines qu'une seule.
    // `detail` : part de ce biais, de 0 (aucun) à 1 (tout).
    inline float GetMipScale(Upscaling upscaling, float detail) {
        return IsFsr(upscaling) ? std::pow(0.5f * GetRenderScale(upscaling), detail) : 1.0f;
    }

    // Part du biais prise par chaque sorte de texture (panneau Moteur, pas enregistrée).
    struct TextureDetail
    {
        float color = 1.0f;
        float relief = 1.0f; // normales, hauteur, métal et rugosité : trop fines, elles font scintiller les reflets
    };
}
