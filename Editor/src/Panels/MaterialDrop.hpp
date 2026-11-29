#pragma once

#include <Flux/Assets/Model.hpp>
#include <Flux/Math/Vector2.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/UI/Context.hpp>

#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace Flux {
    class Engine;
}

namespace FluxEditor {
    class ContentBrowser;
    class SceneEditor;

    // Matériau multicouche (.fluxmat) glissé du Contenu et lâché sur un modèle de la vue 3D : il est branché sur le
    // matériau du triangle sous la souris (liste voisine du modèle, comme « Matériaux du modèle »). Pendant le
    // glissement, le nom de ce matériau suit la souris.
    class MaterialDrop {
        public:
        // Avant ContentBrowser::Update, qui oublie le glissement à la frame du relâchement.
        void Update(Flux::Engine& engine, SceneEditor& sceneEditor, const ContentBrowser& files, const Flux::UI::Rect& view);

        private:
        struct Target
        {
            std::string model;    // champ du ModelComponent touché
            std::string material; // nom du matériau du glb
        };

        // Triangles du modèle (sans images ni préparation : les noms des matériaux restent ceux du glb), lus une fois
        // par glissement ; nullptr s'il est illisible.
        const Flux::ModelData* GetModel(Flux::Engine& engine, const std::string& model);
        std::optional<Target> FindTarget(Flux::Engine& engine, Flux::Math::Vector2f mouse, const Flux::UI::Rect& view);

        std::unordered_map<std::string, std::optional<Flux::ModelData>> m_models;
        std::vector<Flux::RelativeTransform> m_transforms; // gardé d'une frame à l'autre : pas d'allocation
        std::optional<Target> m_target;
        Flux::Math::Vector2f m_lastMouse{-1.0f, -1.0f};
        bool m_active = false; // un .fluxmat est glissé
    };
}
