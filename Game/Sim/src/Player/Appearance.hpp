#pragma once

#include <Flux/Scene/Components/Core.hpp>

#include <cstddef>
#include <string>
#include <string_view>

namespace Flux {
    class ComponentRegistry;
    class Scene;
}

// Apparence du personnage, choisie dans le menu de création : les poids de ses formes (ModelComponent::morphs), gardés
// dans Joueur.json, envoyés au serveur pour rejoindre (Join), appliqués à son personnage. Le texte vient du client :
// le serveur le nettoie avant de s'en servir.
namespace Game {
    // Zone cliquable du visage dans le menu de création : un enfant du personnage, posé sur un os de la tête
    // (BoneAttachmentComponent). Un clic dessus ouvre la fenêtre d'interface de ce nom, qui porte ses curseurs.
    struct FaceZoneComponent
    {
        std::string window; // nom de la fenêtre de l'interface (élément .fluxui)
        float radius = 0.03f; // mètres : le clic doit tomber dans cette sphère, vue à l'écran
    };

    // Enregistre FaceZoneComponent (« faceZone »).
    void RegisterFaceZone(Flux::ComponentRegistry& registry);

    namespace Appearance {
        inline constexpr std::size_t MaxShapes = 64;
        inline constexpr std::size_t MaxNameLength = 64;
        inline constexpr float MinWeight = -1.0f;
        inline constexpr float MaxWeight = 1.0f;

        // Texte « nom=poids » par ligne, borné : au plus MaxShapes formes aux noms de MaxNameLength octets au plus,
        // poids ramenés entre MinWeight et MaxWeight ; poids illisibles, infinis et noms vides ou trop longs retirés.
        std::string Sanitize(std::string_view text);
        // Pose l'apparence (nettoyée) sur le modèle du personnage ; false s'il n'a pas de modèle.
        bool Apply(Flux::Scene& scene, Flux::Entity character, std::string_view text);
    }
}
