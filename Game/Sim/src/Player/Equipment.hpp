#pragma once

#include <Flux/Scene/PlayerCommand.hpp>
#include <Flux/Scene/Components/Core.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Flux {
    class ComponentRegistry;
    class Scene;
    class Simulation;
}

// Équipement du personnage (vêtements, armures, casque) : un objet par emplacement. Un objet est un prefab dont la
// racine porte EquipmentItemComponent (ses emplacements) et, en général, un modèle qui suit le squelette du parent
// (ModelComponent::followParent). Porté, il devient un enfant du personnage ; le serveur seul le crée ou le retire,
// les clients le reçoivent avec le personnage (EntitySpawn).
namespace Game {
    enum class EquipmentSlot : std::uint8_t {
        Helmet,
        Torso,
        Legs,
        Feet,
        Hands,
        Back,
        Count,
    };
    // Noms dans les fichiers et l'inspecteur, dans l'ordre de EquipmentSlot.
    inline constexpr std::array<std::string_view, static_cast<std::size_t>(EquipmentSlot::Count)> EquipmentSlotNames{
        "Casque", "Torse", "Jambes", "Pieds", "Mains", "Dos"};

    // Racine du prefab d'un objet d'équipement.
    struct EquipmentItemComponent
    {
        // Emplacements occupés, par leur nom, séparés par des espaces : « Torse Jambes Pieds Mains » pour une
        // combinaison intégrale. Porter l'objet retire ceux qui occupaient l'un d'eux.
        std::string slots;
    };

    // Cheveux d'un personnage (enfant, en général posé sur l'os de la tête) : sous un casque, le modèle plaqué
    // (Cheveux-Casque.glb) remplace la coiffure, qui traverserait le casque.
    struct HairComponent
    {
        std::string model;       // coiffure sans casque
        std::string helmetModel; // sous un casque ; vide : la même
    };

    void RegisterEquipment(Flux::ComponentRegistry& registry);

    namespace Equipment {
        // Objets acceptés : dans ce dossier des assets seulement (le chemin vient du client).
        inline constexpr std::string_view ItemFolder = "Prefabs/Equipement/";
        inline constexpr std::string_view ItemExtension = ".prefab.json";
        inline constexpr std::size_t MaxPathLength = 128;
        // Combinaison de vol, mise ou ôtée par une touche en attendant l'inventaire.
        inline constexpr std::string_view TestSuit = "Prefabs/Equipement/CombinaisonVol.prefab.json";
        inline constexpr std::string_view TestSuitAction = "Combinaison de vol (essai)";

        // Bits des emplacements d'un texte « Torse Jambes » (bit i : EquipmentSlot i) ; les noms inconnus ignorés.
        std::uint32_t ParseSlots(std::string_view text);
        std::optional<EquipmentSlot> ParseSlot(std::string_view name);
        // Chemin d'objet acceptable : sous ItemFolder, finissant par ItemExtension, sans « .. » ni « \ ».
        bool IsItemPath(std::string_view path);

        // Objet porté par ce personnage à cet emplacement (enfant direct), NullEntity sinon.
        Flux::Entity FindItem(const Flux::Scene& scene, Flux::Entity character, EquipmentSlot slot);
        // Ce que porte le personnage : le prefab de chaque objet, un par ligne (Joueur.json, Join).
        std::string Describe(const Flux::Scene& scene, Flux::Entity character);

        // Fait porter au personnage l'objet de ce prefab, en retirant ceux qui occupaient ses emplacements. Refusé
        // pour un chemin hors de ItemFolder, un prefab illisible ou sans EquipmentItemComponent ni emplacement connu.
        std::expected<Flux::Entity, std::string> Equip(Flux::Simulation& simulation, Flux::Entity character, std::string_view prefab);
        // Retire l'objet de cet emplacement (et donc de tous ceux qu'il occupe) ; false s'il n'y en avait pas.
        bool Unequip(Flux::Scene& scene, Flux::Entity character, EquipmentSlot slot);
        // Fait porter les objets d'un texte de Describe (venu du client : chaque ligne vérifiée par Equip, au plus
        // une ligne par emplacement lue). Rend le nombre d'objets portés ensuite.
        int Apply(Flux::Simulation& simulation, Flux::Entity character, std::string_view text);
        // Coiffure de chaque HairComponent selon que son personnage (parent) porte un casque ou non.
        void UpdateHair(Flux::Scene& scene);

        Flux::InputActionId DeclareActions(Flux::CommandActions& actions);
        // Touche d'essai : met ou ôte TestSuit au joueur qui l'a pressée. Serveur et solo seulement. Les personnages
        // changés s'ajoutent à changed : le serveur les renvoie aux clients (coiffure comprise).
        void Update(Flux::Simulation& simulation, Flux::InputActionId testSuit, std::vector<Flux::Entity>& changed);
    }
}
