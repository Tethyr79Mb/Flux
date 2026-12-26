// Composants : ce que toute entité ou toute scène peut avoir. Inclus presque partout : y garder peu de choses.
#pragma once

#include "Flux/Core/Uuid.hpp"
#include "Flux/Math/Quaternion.hpp"
#include "Flux/Math/Vector3.hpp"
#include "Flux/Math/WorldPosition.hpp"

#include <entt/entity/entity.hpp>

#include <string>
#include <utility>
#include <vector>

namespace Flux {
    using Entity = entt::entity;
    inline constexpr Entity NullEntity = entt::null;

    // Identifiant stable, sauvegardé : sert aux références entre entités (parent, cibles, undo).
    struct IdComponent
    {
        Uuid id;
    };

    struct NameComponent
    {
        std::string name;
    };

    // Transformation locale : relative au parent, ou au secteur pour une racine.
    // La position est en double pour rester précise jusqu'aux bords d'un secteur (1 million de km).
    struct TransformComponent
    {
        Math::Vector3d position;
        Math::Quaternionf rotation;
        Math::Vector3f scale{1.0f, 1.0f, 1.0f};
    };

    // Secteur d'une entité racine (absent : secteur 0). Voir Math::WorldPosition.
    struct SectorComponent
    {
        Math::Vector3i64 sector;
    };

    // Liens de la hiérarchie, en liste chaînée : aucune allocation par enfant. Les racines sont aussi chaînées entre elles.
    // Géré par Scene uniquement (CreateEntity, SetParent, DestroyEntity).
    struct HierarchyComponent
    {
        Entity parent = NullEntity;
        Entity firstChild = NullEntity;
        Entity lastChild = NullEntity; // ajout en fin de liste sans la parcourir
        Entity nextSibling = NullEntity;
        Entity previousSibling = NullEntity;
    };

    // Passe à une autre scène après un délai ou sur confirmation du joueur (écran de démarrage) : voir SceneChange.
    // Seulement pendant le jeu (Ars Solaris.exe, ou le mode Jouer de l'éditeur).
    struct SceneChangeComponent
    {
        std::string scene;     // scène à charger, relative au dossier des assets (scenes/Demo.scene.json)
        float delay = 3.0f;    // secondes ; 0 : pas de délai
        bool onConfirm = true; // aussi au clic gauche, sur Entrée ou Espace
        float elapsed = 0.0f;  // temps écoulé depuis le chargement de la scène (non enregistré)
    };

    // Exemplaire d'un prefab (fichier .prefab.json des assets : un objet tout monté, un vaisseau avec ses pièces), sur
    // sa racine. Ses pièces (PrefabLinkComponent) viennent du fichier à chaque chargement de la scène : modifier le
    // prefab modifie tous ses exemplaires. La scène n'enregistre que ce qui diffère du prefab (position, réglages
    // changés sur cet exemplaire, entités et composants ajoutés).
    struct PrefabInstanceComponent
    {
        std::string prefab; // relatif aux assets
    };

    // Exemplaire dont le prefab était introuvable ou illisible au chargement de la scène : gardé vide, avec son
    // PrefabInstanceComponent. Ses différences avec le prefab (texte JSON, vide s'il n'y en a pas) sont réécrites
    // telles quelles à l'enregistrement : il revient en entier quand le fichier du prefab revient.
    struct MissingPrefabComponent
    {
        std::string overrides;
    };

    // Pièce d'un exemplaire de prefab (sa racine comprise) : l'entité du prefab dont elle vient. Son identifiant dans
    // la scène est tiré de celui de l'exemplaire et de `source` : le même à chaque chargement.
    struct PrefabLinkComponent
    {
        Entity instance = NullEntity; // racine de l'exemplaire (PrefabInstanceComponent)
        Uuid source;                  // identifiant de l'entité dans le fichier du prefab
    };

    // Composants d'un fichier de scène dont le type n'est pas enregistré (module de jeu absent ou ancien) :
    // gardés tels quels (clé, texte JSON) et réécrits à la sauvegarde, pour ne jamais perdre de données.
    // `fields` : champs inconnus d'un composant connu (scène enregistrée sur une autre branche ou un moteur plus
    // récent) ; le composant est chargé sans eux, ils sont remis à la sauvegarde (clé du composant, objet JSON).
    struct UnknownComponentsComponent
    {
        std::vector<std::pair<std::string, std::string>> components;
        std::vector<std::pair<std::string, std::string>> fields;
    };
}
