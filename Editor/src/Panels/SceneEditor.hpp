#pragma once

#include "Panels/ModelMaterials.hpp"

#include <Flux/Assets/LayeredMaterial.hpp>
#include <Flux/Core/Uuid.hpp>
#include <Flux/Math/Quaternion.hpp>
#include <Flux/Math/Vector2.hpp>
#include <Flux/Math/Vector3.hpp>
#include <Flux/Scene/Components/Core.hpp>
#include <Flux/Scene/SceneSerializer.hpp>

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Flux {
    class Engine;
    class Scene;

    struct ComponentInfo;
    struct FieldInfo;

    namespace UI {
        class Context;
    }
}

namespace FluxEditor {
    class MaterialLibrary;
    class MaterialPanel;
    class SceneDocument;
    class SearchQuery;
    class UndoHistory;

    // Panneaux « Scènes » et « Inspecteur » de l'éditeur, décrits à chaque frame avec FluxUI. L'onglet Scènes liste
    // les scènes du projet (un clic en ouvre une) ; sous la scène ouverte, ses objets racines rangés par type
    // (Vaisseaux, Personnages, Cubes...), chacun avec ses enfants en arbre.
    // La sélection est retenue par identifiant stable (Uuid) : elle survit au rechargement de la scène
    // et du module de jeu, qui recréent toutes les entités.
    class SceneEditor {
        public:
        // Les actions ponctuelles (créer, supprimer, ajouter un composant) sont enregistrées dans history.
        void Update(Flux::Engine& engine, UndoHistory& history, SceneDocument& document);
        // Vrai si un champ de l'inspecteur a modifié l'entité sélectionnée depuis le dernier appel.
        bool TakeModified() { return std::exchange(m_modified, false); }
        // Champs d'un composant comme dans l'inspecteur, sans en-tête, pour une autre fenêtre (Monde). Vrai si l'un
        // d'eux a changé.
        bool DrawFields(Flux::Engine& engine, const Flux::ComponentInfo& info, void* component);

        // Clé du composant montré par l'inspecteur (vide sans sélection) : celui qu'ouvre le bouton « Code ».
        const std::string& GetInspectedComponent() const { return m_codeComponent; }
        // Entité sélectionnée (Uuid vide si aucune) ; Select(NullEntity) désélectionne.
        Flux::Uuid GetSelection() const { return m_selection; }
        // Déplie aussi ses ancêtres dans la hiérarchie, pour la montrer (sélection faite dans la vue 3D).
        void Select(Flux::Scene& scene, Flux::Entity entity);
        // Supprime l'entité sélectionnée (et ses enfants) au prochain Update : touche Suppr, menu Édition.
        // Sans effet sans sélection ou en mode Jouer.
        bool CanDelete() const { return m_selection && !m_readOnly; }
        void RequestDelete() {
            if (CanDelete()) {
                m_pendingAction = Action::Delete;
            }
        }

        // Panneau où « Modifier » ouvre un matériau du modèle inspecté.
        void SetMaterialPanel(MaterialPanel* panel) { m_materials = panel; }
        void SetMaterialLibrary(MaterialLibrary* library) {
            m_library = library;
            m_modelMaterials.SetLibrary(library);
        }

        // Le personnage sélectionné devient le seul « dirigé par le joueur » (les autres sont décochés, annulable).
        void RequestClaimPlayer() {
            if (m_selection && !m_readOnly) {
                m_pendingAction = Action::ClaimPlayer;
            }
        }

        private:
        enum class Action { None, Delete, AddComponent, RemoveComponent, Move, ClaimPlayer, CreatePrefab, UnlinkPrefab,
                            RevertComponent };

        // Où poser l'entité glissée dans la hiérarchie, par rapport à la ligne survolée. Root : sur le titre d'un
        // groupe (Cubes, Vaisseaux...), elle devient une racine.
        enum class DropZone { Before, After, Inside, Root };

        // Glisser-déposer dans la hiérarchie : change l'ordre (donc l'ordre d'affichage de l'interface à l'écran)
        // ou le parent.
        struct HierarchyDrag
        {
            Flux::Uuid entity;          // ligne tenue (vide : rien)
            Flux::Math::Vector2f pressMouse;
            bool dragging = false;      // la souris s'est éloignée : c'est un glisser-déposer, pas un clic
            Flux::Uuid target;          // ligne survolée cette frame (vide : aucune cible valable)
            DropZone zone = DropZone::Inside;
        };

        void DrawScenes(Flux::Engine& engine, Flux::Scene& scene, SceneDocument& document);
        void DrawObjects(Flux::UI::Context& ui, Flux::Engine& engine, Flux::Scene& scene, const std::string& sceneName);
        void DrawTypeMenu(Flux::UI::Context& ui, Flux::Engine& engine, Flux::Scene& scene);
        void DrawNode(Flux::UI::Context& ui, Flux::Engine& engine, Flux::Scene& scene, Flux::Entity entity);
        void DrawSearchResults(Flux::UI::Context& ui, Flux::Engine& engine, Flux::Scene& scene);
        void DrawInspector(Flux::Engine& engine, Flux::Scene& scene, Flux::Entity selected);
        // Filtre non vide : les champs trouvés de tous les composants, sans onglets.
        void DrawFilteredFields(Flux::Engine& engine, Flux::Scene& scene, Flux::Entity selected);
        // Onglet « Objet » : nom, parent, secteur, prefab, composants qu'on ne peut pas retirer (transformation).
        void DrawObjectTab(Flux::Engine& engine, Flux::Scene& scene, Flux::Entity selected);
        // Prefab de l'entité : exemplaire (ouvrir, délier), pièce, ou bouton pour en créer un ; composants retirés.
        void DrawPrefab(Flux::Engine& engine, Flux::Scene& scene, Flux::Entity selected);
        // Pièce d'un exemplaire de prefab qu'on ne peut ni supprimer ni sortir de son exemplaire (le prefab la
        // referait au chargement) : message et true.
        bool RefuseMemberChange(Flux::Engine& engine, const Flux::Scene& scene, Flux::Entity entity, std::string_view what);
        // group : groupe de champs (onglet) à dessiner, -1 pour tous. filter : seulement les champs dont le libellé
        // le contient (tous si c'est le nom du composant), rien si aucun ; nullptr : tous.
        void DrawComponent(Flux::Engine& engine, const Flux::ComponentInfo& info, void* component, int group = -1,
                           const SearchQuery* filter = nullptr);
        // Menu « ⋮ » d'une section : valeurs par défaut, copier, coller, revenir au prefab, retirer.
        void DrawComponentMenu(Flux::Engine& engine, const Flux::ComponentInfo& info, void* component, int group,
                               bool changed);
        bool DrawField(Flux::Engine& engine, const Flux::ComponentInfo& info, const Flux::FieldInfo& field, void* value);
        bool DrawAnimationChoice(Flux::Engine& engine, const std::string& label, std::string& text);
        // « Matériaux du modèle » sous le Modèle 3D : un matériau multicouche (.fluxmat) par matériau du glTF, écrit
        // dans la liste voisine du modèle (Raie.materiaux.json).
        void DrawModelMaterials(Flux::Engine& engine, Flux::Scene& scene, Flux::Entity selected);
        // Un curseur par forme (morph target) du modèle, poids rangés dans ModelComponent::morphs.
        void DrawModelMorphs(Flux::Engine& engine, Flux::Scene& scene, Flux::Entity selected);
        void ApplyAction(Flux::Engine& engine, Flux::Scene& scene, Flux::Entity selected, UndoHistory& history);

        Flux::Uuid m_selection;
        bool m_modified = false;
        bool m_readOnly = false; // mode Jouer : on regarde, on ne modifie pas
        Flux::Entity m_inspected = Flux::NullEntity; // entité dont l'inspecteur dessine les champs
        MaterialPanel* m_materials = nullptr;
        ModelMaterials m_modelMaterials; // liste des matériaux du modèle inspecté
        MaterialLibrary* m_library = nullptr;
        // Matériau de l'objet choisi dans la bibliothèque (après l'inspecteur), posé à l'image suivante.
        struct ObjectChoice
        {
            Flux::Uuid entity;
            std::string part;
            std::string file;
        };
        std::optional<ObjectChoice> m_objectChoice;
        // Actions demandées pendant le dessin, appliquées après : on ne détruit rien en parcourant l'arbre.
        Action m_pendingAction = Action::None;
        std::string m_pendingComponent; // clé du composant à ajouter, retirer ou remettre comme dans le prefab
        std::string m_openPrefab;       // prefab à ouvrir (chemin dans les assets), après les panneaux
        // Ce que la pièce de prefab inspectée change de son prefab : champs marqués « » », sections « (modifié) ».
        Flux::SceneSerializer::PrefabOverrides m_overrides;
        HierarchyDrag m_hierarchyDrag;
        std::string m_search; // recherche d'objets : vide, l'arbre ; sinon la liste des objets trouvés
        std::string m_typeFilter; // type montré seul (titre de KindOf : « Vaisseaux ») ; vide : tous
        std::string m_filter; // filtre des réglages de l'inspecteur : vide, les onglets ; sinon les champs trouvés
        // Valeurs copiées par le menu d'un composant (SceneSerializer::SaveComponent) et la clé de ce composant.
        std::string m_copied;
        std::string m_copiedKey;
        HierarchyDrag m_pendingMove;       // dépôt à appliquer (Action::Move)
        Flux::Math::Vector2f m_mouse;      // souris de la frame, pour le glisser-déposer
        // Ancêtres à déplier une fois, pour montrer une entité sélectionnée ou créée hors de l'arbre.
        std::unordered_set<Flux::Uuid> m_reveal;
        Flux::Uuid m_revealRoot; // racine dont le groupe est à déplier une fois

        // Angles affichés pour les rotations de l'entité inspectée (clé : "composant/champ") : recalculés seulement
        // si la rotation a changé ailleurs, sinon un glissement franchissant la verticale ferait sauter les valeurs.
        struct Angles
        {
            Flux::Math::Quaternionf source;
            Flux::Math::Vector3f degrees;
        };
        Flux::Uuid m_anglesFor;
        std::unordered_map<std::string, Angles> m_angles;

        // Onglets de l'inspecteur (colonne d'icônes à gauche) : « Objet » (info nullptr), puis un par composant
        // présent, ou un par groupe de champs (ComponentInfo::groups). Refaits à chaque frame, capacité gardée.
        struct InspectorTab
        {
            const Flux::ComponentInfo* info = nullptr;
            void* component = nullptr;
            int group = -1;
        };
        std::vector<InspectorTab> m_tabs;
        std::vector<const Flux::ComponentInfo*> m_present;
        std::vector<const Flux::ComponentInfo*> m_missing;
        // Onglet choisi (clé du composant, clé du groupe ; vides : « Objet »). Gardé quand l'entité inspectée ne l'a
        // pas : en revenant à une planète, on retrouve son onglet « Atmosphère ».
        std::string m_tabComponent;
        std::string m_codeComponent; // voir GetInspectedComponent
        std::string m_tabGroup;
    };
}
