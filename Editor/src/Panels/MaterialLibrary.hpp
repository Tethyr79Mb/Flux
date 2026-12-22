#pragma once

#include <Flux/Assets/Image.hpp>
#include <Flux/Assets/LayeredMaterial.hpp>

#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Flux {
    class Engine;
}

namespace FluxEditor {
    class MaterialPanel;
    class ThumbnailAtlas;

    // Panneau « Bibliothèque de matériaux » : les .fluxmat du dossier Materiaux/ des assets en vignettes, rangés par
    // sous-dossier (catégories), avec une recherche et un filtre par surface. Un clic pose le matériau sur la partie
    // choisie dans « Matériaux du modèle » (bouton « Bibliothèque »), un double-clic l'ouvre dans le panneau Matériau.
    // Vignettes : image de couleur de la première couche, réduite et teinte (pas de rendu : le moteur ne dessine pas
    // encore deux vues à la fois), gardées en PNG dans Cache/Vignettes à côté du projet et refaites quand le matériau
    // ou son image change.
    class MaterialLibrary {
        public:
        // Noms affichés des surfaces, dans l'ordre de SurfaceKind (« Non précisée » d'abord).
        static std::span<const std::string_view> GetSurfaceLabels();

        void SetMaterialPanel(MaterialPanel* panel) { m_materials = panel; }
        // Planche où afficher les vignettes (sans elle, chacune prendrait une des 256 images d'interface du moteur).
        void SetThumbnails(ThumbnailAtlas* thumbnails) { m_thumbnails = thumbnails; }
        // Ce qui recevra le prochain matériau cliqué (une partie d'un modèle ou d'un objet) ; montre le panneau.
        // id : pour IsTarget ; label : affiché en tête du panneau ; assign : pose le .fluxmat (relatif aux assets).
        using AssignFunction = std::function<void(Flux::Engine&, const std::string& file)>;
        void SetTarget(std::string id, std::string label, AssignFunction assign);
        bool IsTarget(std::string_view id) const;
        void Show();
        void Update(Flux::Engine& engine);

        private:
        struct Entry
        {
            std::filesystem::path path;
            std::string relative; // aux assets, « / »
            std::string name;     // sans extension
            std::string category; // sous-dossier de Materiaux/ ; vide : à sa racine
            Flux::SurfaceKind surface = Flux::SurfaceKind::Unspecified;
            std::filesystem::path colorImage; // première couche qui en a une ; vide : la teinte seule
            Flux::Math::LinearColor tint{1.0f, 1.0f, 1.0f, 1.0f};
            std::filesystem::path thumbnail;
            std::filesystem::file_time_type time{};
            bool thumbnailReady = false;
        };
        struct Thumbnail
        {
            std::filesystem::path path;
            bool written = false;
        };

        void Scan(Flux::Engine& engine);
        void UpdateThumbnails();
        static Thumbnail MakeThumbnail(std::filesystem::path colorImage, Flux::Math::LinearColor tint, std::filesystem::path target);

        MaterialPanel* m_materials = nullptr;
        std::vector<Entry> m_entries;
        std::chrono::steady_clock::time_point m_scanned{};
        ThumbnailAtlas* m_thumbnails = nullptr;
        std::future<Thumbnail> m_job; // une vignette à la fois, hors du fil de l'image
        std::filesystem::path m_jobPath;
        std::string m_targetId; // vide : aucune cible
        std::string m_targetLabel;
        AssignFunction m_assign;
        std::string m_search;
        int m_surfaceFilter = -1; // -1 : toutes ; sinon un SurfaceKind
        std::string m_selected;   // relative du dernier cliqué
        bool m_visible = false;
        bool m_placed = false;
        bool m_focus = false;
    };
}
