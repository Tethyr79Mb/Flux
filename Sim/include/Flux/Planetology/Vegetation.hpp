#pragma once

#include "Flux/SimExport.hpp"
#include "Flux/Math/Color.hpp"

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace Flux::Planetology {
    // Une espèce d'arbre (fichier .espece.json) : à quoi il ressemble. Chaque variante a ses trois modèles (près,
    // simplifié, loin) ; le reste est commun.
    struct TreeSpecies
    {
        struct Variant
        {
            std::string model, lodModel, farModel; // relatifs au dossier des assets
            float weight = 1.0f; // part relative dans l'espèce (poids 2 : deux fois plus d'arbres que poids 1)
            bool collision = true; // faux : pas de tronc pour cette variante (branches tombées d'une espèce de troncs)
        };
        std::vector<Variant> variants;
        float minScale = 0.7f, maxScale = 1.3f; // x le modèle
        float maxSlope = 30.0f;                 // degrés
        float tint = 0.1f;                      // écart de teinte d'un arbre à l'autre (0 : aucun)
        // Forme propre à chaque arbre (Planetology::GetTreeShape), pas pour une plante : écart de largeur (0,2 : de 80 à
        // 120 % de celle du modèle, à hauteur égale) et inclinaison la plus forte (degrés ; la plupart restent presque droits).
        float widthVariation = 0.0f, lean = 0.0f;
        // Tronc pour la collision (capsule droite du pied jusqu'à trunkHeight), en mètres à la taille du modèle.
        float trunkRadius = 0.35f, trunkHeight = 20.0f;
        // Tronc couché (bois mort au sol) : la capsule, de longueur trunkHeight, est posée sur le sol le long de l'axe x
        // du modèle, centrée sur son origine, et suit la pente comme le modèle.
        bool lying = false;
        // Distance voulue entre deux arbres (m) : une place sur k×k de la grille du semis garde un arbre, arrondi à
        // la case la plus proche (environ 6 m, Planetology/TreeSowing).
        float spacing = 12.0f;
        Math::LinearColor canopyColor{0.02f, 0.045f, 0.012f, 1.0f}; // cimes vues de loin
        // Litière au pied (relatif au dossier des assets, vide : aucune) : modèle d'un carré à plat dont le moteur prend
        // la texture (répétée tous les 1,5 m) et le rayon (x la taille de l'arbre), projetée sur le sol en décalque.
        std::string litter;
        // Plante du sous-bois (fougère, buisson) : garde sa taille (pas VegetationBiome::understoryScale, fait pour
        // réduire un arbre en jeune arbre) et n'a pas d'imposteur (rien au-delà de VegetationComponent::farDistance).
        bool plant = false;
    };

    // Un biome (fichier .biome.json) : où il pousse et quelles espèces.
    struct VegetationBiome
    {
        static constexpr std::uint32_t MaxSpecies = 4; // shaders/PlanetClimate.slang
        float plains = 1.0f, hills = 1.0f, mountains = 1.0f; // part prise dans chaque zone du relief (Terrain::Zones)
        float minAltitude = -100.0f, maxAltitude = 100.0f;   // % du relief, au-dessus du niveau zéro
        float minTemperature = -100.0f, maxTemperature = 100.0f; // °C
        float minHumidity = -1.0f, maxHumidity = 2.0f;
        // Sol (géologie) : préférence de 0 à 1 pour chaque roche-mère (Lithology dans shaders/PlanetClimate.slang) et
        // profondeur de la terre (SoilDepth : 0 roche à nu, 1 sol épais). Par défaut, tout convient.
        float granite = 1.0f, limestone = 1.0f, sandstone = 1.0f, basalt = 1.0f;
        float minSoil = 0.0f, maxSoil = 1.0f;
        float cover = 0.5f;   // part couverte de forêts
        float density = 0.4f; // part des places occupée dans une forêt
        float scale = 1.0f;   // taille des arbres, x celle de l'espèce
        float spacing = 1.0f; // espacement des arbres, x celui de l'espèce
        float grove = 200.0f; // taille des bosquets d'une même espèce (m)
        struct Share
        {
            std::string species; // chemin du .espece.json
            float share = 1.0f;
        };
        std::vector<Share> species; // MaxSpecies au plus
        // Sous-bois : un second étage semé sur sa propre grille entre les arbres (jeunes arbres, buissons), MaxSpecies
        // espèces au plus. Les mêmes fichiers d'espèces que les arbres : un jeune épicéa est l'épicéa à petite échelle.
        float understoryDensity = 0.0f; // part des places occupée dans une forêt (moins hors des forêts)
        float understoryScale = 0.3f;   // taille, x celle de l'espèce
        std::vector<Share> understory;
    };

    // Lecture : valeurs absentes prises par défaut, valeurs hors limites ramenées dedans.
    FLUX_SIM_API std::expected<TreeSpecies, std::string> ParseTreeSpecies(std::string_view text);
    FLUX_SIM_API std::expected<VegetationBiome, std::string> ParseVegetationBiome(std::string_view text);
    // Écriture (éditeur) : relue par Parse… à l'identique.
    FLUX_SIM_API std::string WriteTreeSpecies(const TreeSpecies& species);
    FLUX_SIM_API std::string WriteVegetationBiome(const VegetationBiome& biome);

    // Aperçu d'un réglage pas encore enregistré (éditeur) : text est lu à la place du fichier path (relatif au dossier
    // des assets, avec des « / ») par les planètes, dès l'image suivante. Texte vide : le fichier redevient la
    // référence. Chaque appel fait resemer les arbres visibles : à espacer pendant un glisser.
    FLUX_SIM_API void SetVegetationPreview(std::string_view path, std::string text);
}
