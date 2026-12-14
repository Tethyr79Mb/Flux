#pragma once

#include "Panels/ModelMaterials.hpp"

#include <Flux/Graphics/Camera.hpp>
#include <Flux/Renderer/GBufferView.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/Math/Box3.hpp>
#include <Flux/Math/Vector2.hpp>
#include <Flux/Math/Vector3.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/UI/Context.hpp>

#include <cstddef>
#include <filesystem>
#include <future>
#include <string_view>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Flux {
    class Engine;
}

namespace FluxEditor {
    class MaterialLibrary;
    class MaterialPanel;

    // Visualiseur de modèles, comme le Static Mesh Editor d'Unreal : un double-clic sur un .glb du Contenu l'ouvre dans
    // un onglet au-dessus de la vue (ViewTabs), avec sa propre petite scène (le modèle, un sol, un ciel de studio et
    // son soleil) et sa caméra qui tourne autour de lui. La scène ouverte n'est ni modifiée ni déchargée. Le panneau
    // « Modèle » donne ses chiffres (triangles, taille, matériaux) et règle l'éclairage de l'aperçu.
    // Une seule vue 3D est dessinée à la fois : tant qu'un modèle est affiché, la scène ne l'est pas.
    class ModelViewer {
        public:
        static bool IsModel(const std::filesystem::path& path); // .glb, .gltf
        // Panneau Matériau, ouvert par « Modifier » d'un matériau du modèle.
        void SetMaterialPanel(MaterialPanel* panel) { m_materials = panel; }
        void SetMaterialLibrary(MaterialLibrary* library) { m_modelMaterials.SetLibrary(library); }

        // Ouvre le modèle dans un onglet (ou affiche son onglet s'il est déjà ouvert) et l'affiche.
        void Open(Flux::Engine& engine, const std::filesystem::path& path);

        // Onglets au-dessus de la vue (ViewTabs).
        std::size_t GetTabCount() const { return m_open.size(); }
        std::string GetTabLabel(std::size_t index) const;
        int GetActiveTab() const { return m_active; } // -1 : aucun modèle affiché
        void ShowTab(int index) { m_active = index; }  // -1 : aucun
        void ShowScene() { m_active = -1; }
        void CloseTab(std::size_t index);
        // Vrai une fois après Open : le modèle passe devant l'éditeur d'interface.
        bool TakeOpened() { return std::exchange(m_opened, false); }
        bool IsActive() const { return m_active >= 0; }

        // Modèle affiché : sa scène dans la vue, la caméra à la souris, le panneau « Modèle ». Sans modèle affiché,
        // rend la vue à la scène ouverte. view : la place sous les onglets.
        void Update(Flux::Engine& engine, const Flux::UI::Rect& view);

        // Réglages de l'éclairage, communs à tous les modèles ouverts (un même éclairage pour comparer).
        struct Lighting
        {
            bool studio = true;            // ciel de studio (gris et boîtes à lumière) ; sinon, celui de la scène ouverte
            float luminance = 20000.0f;    // cd/m² du blanc du studio : reflets vifs, fond un peu sous le gris moyen
            float ambient = 2.0f;          // studio : 1 comme en vrai (reflets aussi clairs que le fond), 2 débouche les ombres
            float sunElevation = 50.0f;    // degrés
            float sunAzimuth = 35.0f;
            float sunIlluminance = 60000.0f; // lux
            float exposure = 0.3f;         // stops, sur l'exposition automatique (un peu plus clair que le gris moyen)
            bool ground = true;
        };

        const Lighting& GetLighting() const { return m_lighting; }
        void SetLighting(const Lighting& lighting) {
            m_lighting = lighting;
            m_lightingChanged = true;
        }
        // Outils de Claude (serveur MCP) sur le modèle affiché : caméra (angles en radians comme Camera, distance en
        // mètres ; recadré d'abord si frame), et ce que dit le panneau, en texte. Sans modèle affiché : rien, et
        // Describe le dit.
        void SetOrbit(bool frame, std::optional<float> yaw, std::optional<float> pitch, std::optional<double> distance);
        std::string Describe() const;

        // Le Contenu a déplacé, renommé ou supprimé un fichier (ou un dossier et ce qu'il contient).
        void FileMoved(Flux::Engine& engine, const std::filesystem::path& from, const std::filesystem::path& to);
        void FileDeleted(const std::filesystem::path& path);

        private:
        // Ce que dit le fichier, lu une fois à l'ouverture (géométrie seulement, sans images).
        struct Info
        {
            std::size_t vertices = 0;
            std::size_t triangles = 0;
            std::vector<std::string> materials; // noms des matériaux du fichier, avant leur réunion pour le rendu
            Flux::Math::Box3f bounds{{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}};
            bool animated = false;
            std::vector<std::string> warnings;
            std::string error; // fichier illisible
        };

        // Calculé à part (préparation au rendu, comme le fait le chargement du modèle) : quelques secondes pour une
        // station, sans geler l'éditeur.
        struct Details
        {
            // Triangles du modèle complet puis de chaque niveau simplifié, et l'écart de chaque niveau (m).
            std::vector<std::size_t> lodTriangles;
            std::vector<float> lodErrors;
            // Modèle de collision voisin (Chasseur.glb : Chasseur-collision.glb), relatif aux assets ; vide sans lui.
            std::string collision;
            std::size_t collisionTriangles = 0;
        };

        struct OpenModel
        {
            std::filesystem::path path;
            Info info;
            std::future<Details> pending; // tant que Details se calcule
            Details details;
            bool detailsReady = false;
            std::vector<std::string> lodLabels;           // « Automatique », « Complet », « Niveau 1 »...
            std::vector<std::string_view> lodLabelViews;  // pour ui.Choice, vers lodLabels
            int lodChoice = 0;                            // 0 : automatique, 1 : complet, 2 : niveau 1...
            bool showCollision = false;
            Flux::Scene scene;
            Flux::Entity model = Flux::NullEntity;
            Flux::Entity ground = Flux::NullEntity;
            Flux::Entity sky = Flux::NullEntity;
            Flux::Camera camera;
            // Caméra en orbite : autour de target, à distance mètres, orientée par yaw et pitch (ceux de Camera).
            Flux::Math::Vector3d target;
            double distance = 10.0;
            float yaw = 0.0f;
            float pitch = 0.0f;
        };

        void Load(Flux::Engine& engine, OpenModel& open);
        void ApplyLighting(Flux::Engine& engine, OpenModel& open) const;
        static void Frame(OpenModel& open); // cadre le modèle entier
        void UpdateCamera(Flux::Engine& engine, OpenModel& open, const Flux::UI::Rect& view);
        void DrawPanel(Flux::Engine& engine, OpenModel& open);
        void DrawDetails(Flux::Engine& engine, OpenModel& open);
        // Fichier montré par l'entité du modèle : le modèle, ou son modèle de collision.
        void ShowModelFile(Flux::Engine& engine, OpenModel& open) const;
        static Details ComputeDetails(const std::filesystem::path& path, const std::filesystem::path& assets);

        std::vector<std::unique_ptr<OpenModel>> m_open; // Scene ne se déplace pas : un pointeur par modèle
        // Onglets fermés à cette image, détruits à la suivante : le rendu de l'image lit peut-être encore leur scène.
        std::vector<std::unique_ptr<OpenModel>> m_closed;
        // Vue de rendu de l'aperçu (Renderer::CreateView) : la scène ouverte reste dessinée par la vue principale.
        // Créée au premier modèle montré, détruite quand le dernier onglet se ferme (sa mémoire vidéo).
        std::optional<Flux::Renderer::ViewId> m_viewId;
        int m_active = -1;
        bool m_opened = false;
        bool m_wasActive = false;
        bool m_panelPlaced = false;
        bool m_lightingChanged = false;
        Lighting m_lighting;
        MaterialPanel* m_materials = nullptr;
        ModelMaterials m_modelMaterials;
        // Vue du G-buffer de l'aperçu (couleur de base, normales...).
        Flux::GBufferView m_view = Flux::GBufferView::None;
        // Glissement de la caméra commencé dans la vue (0 : aucun, 1 : tourner, 2 : déplacer).
        int m_drag = 0;
        Flux::Math::Vector2f m_lastMouse{};
    };
}
