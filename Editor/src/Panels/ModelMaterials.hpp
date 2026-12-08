#pragma once

#include <Flux/Assets/LayeredMaterial.hpp>

#include <chrono>
#include <filesystem>
#include <span>
#include <string>

namespace Flux {
    class Engine;
}

namespace FluxEditor {
    class MaterialLibrary;
    class MaterialPanel;

    // Matériaux multicouches d'un modèle : un .fluxmat par matériau du glTF, écrit dans la liste voisine du modèle
    // (Raie.glb : Raie.materiaux.json). Partagé par l'inspecteur (« Matériaux du modèle ») et le visualiseur de modèles.
    // La liste est relue si elle a changé (Contenu, éditeur de texte, l'autre panneau), au plus une fois par seconde.
    class ModelMaterials {
        public:
        // Un champ par matériau (names : ceux du fichier du modèle), « Modifier » ouvre le .fluxmat dans le panneau
        // Matériau. Entre BeginPanel et EndPanel.
        // « Bibliothèque » : la partie reçoit le prochain matériau cliqué dans la bibliothèque.
        void Draw(Flux::Engine& engine, const std::filesystem::path& model, std::span<const std::string> names,
                  bool readOnly, MaterialPanel* materials);
        void SetLibrary(MaterialLibrary* library) { m_library = library; }
        // Écrit `file` (.fluxmat, relatif aux assets) pour le matériau `part` dans la liste voisine du modèle ; les
        // panneaux qui la montrent la relisent (date du fichier).
        static void Assign(Flux::Engine& engine, const std::filesystem::path& model, const std::string& part, const std::string& file);

        private:
        void Reload(const std::filesystem::path& listPath);

        std::filesystem::path m_path;
        std::filesystem::file_time_type m_time{};
        std::chrono::steady_clock::time_point m_checked{};
        Flux::MaterialList m_list;
        MaterialLibrary* m_library = nullptr;
    };
}
