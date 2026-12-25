#pragma once

#include "Panels/ThumbnailAtlas.hpp"

#include <Flux/Graphics/Camera.hpp>
#include <Flux/Math/Box3.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/Scene/Scene.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <future>
#include <optional>
#include <string>

namespace Flux {
    class Engine;
}

namespace FluxEditor {
    // Dessine les vignettes des modèles et des matériaux demandées par la planche (ThumbnailAtlas::TakeRenderRequest),
    // une à la fois, dans le studio du visualiseur (même ciel, même angle de trois quarts ; le sol sous un modèle, une
    // sphère seule pour un matériau : Engine/assets/editeur/Sphere.glb), par une vue hors écran de 256 pixels. Le modèle est attendu chargé (images comprises), puis l'image laissée se poser (exposition
    // automatique, anticrénelage) avant d'être lue par le CPU et rendue à la planche, qui la garde sur le disque.
    //
    // Coût : la vue (ses pipelines et sa mémoire vidéo) n'existe que pendant qu'il y a des vignettes à dessiner, et
    // une demi-seconde à une seconde de dessin par modèle, une seule fois tant que le fichier ne change pas.
    class ModelThumbnails {
        public:
        // Une fois par image, avant le rendu (DrawView doit précéder BeginFrame).
        void Update(Flux::Engine& engine, ThumbnailAtlas& atlas);

        private:
        enum class Step
        {
            Idle,    // rien à dessiner
            Bounds,  // lecture de la géométrie du modèle (taille, pour le cadrage), sur un autre fil
            Draw,    // modèle chargé par le rendu, image qui se pose
            Read,    // lecture de l'image demandée, attendue
        };

        void Start(Flux::Engine& engine, const Flux::Math::Box3f& bounds);
        void Finish(ThumbnailAtlas& atlas, std::optional<Flux::ImageData> image);

        Step m_step = Step::Idle;
        ThumbnailAtlas::RenderRequest m_request;
        std::future<std::expected<Flux::Math::Box3f, std::string>> m_bounds;
        Flux::Scene m_scene; // vit tant que la vue la dessine : Render la lit après Update
        Flux::Entity m_model = Flux::NullEntity;
        Flux::Entity m_ground = Flux::NullEntity;
        Flux::Camera m_camera;
        std::optional<Flux::Renderer::ViewId> m_view;
        int m_frames = 0;       // images dessinées pour ce modèle
        int m_settledFrames = 0; // images de suite sans modèle en chargement
        std::chrono::steady_clock::time_point m_idleSince{};
    };
}
