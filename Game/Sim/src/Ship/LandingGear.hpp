#pragma once

#include <Flux/Scene/Components/Core.hpp>
#include <Flux/Scene/PlayerCommand.hpp>

#include <string_view>

namespace Flux {
    class ComponentRegistry;
    class Scene;
    class Simulation;
}

// Train d'atterrissage rentrant : le pilote le rentre et le sort (G), les roues n'arrêtent plus rien une fois rentrées.
namespace Game {
    // Sur l'entité du train (enfant direct du vaisseau) : son modèle animé porte un AnimatorComponent (animation « rentrer »,
    // du train sorti au train rentré) et ses enfants sont les collisions des roues.
    struct LandingGearComponent
    {
        bool raised = false;   // demandé rentré
        float duration = 2.0f; // s, d'un bout à l'autre
        // Pendant le jeu (non enregistrés) : où il en est, de 0 (sorti) à 1 (rentré) ; négatif avant le premier pas.
        float progress = -1.0f;
        // Posé sur le ventre, il se déploie en soulevant le vaisseau.
        bool lifting = false;
    };

    // Levier du cockpit (enfant direct du même vaisseau), qui tourne autour de son x avec le train.
    struct LandingGearLeverComponent
    {
        float angle = -40.0f; // degrés, train rentré
        float turned = 0.0f;  // degrés déjà donnés à sa rotation : enregistré avec elle (sauvegarde en vol)
    };

    void RegisterLandingGear(Flux::ComponentRegistry& registry);

    namespace LandingGear {
        inline constexpr std::string_view Action = "Train d'atterrissage";

        // Train du vaisseau, nullptr s'il n'en a pas qui rentre.
        const LandingGearComponent* Find(const Flux::Scene& scene, Flux::Entity ship);

        // Étape BeforePhysics : la touche des pilotes, puis les trains. Posé ou amarré, il ne rentre pas ; il sort seul
        // pour l'amarrage automatique, et quand le vaisseau se pose sur le ventre (il le soulève alors).
        void Update(Flux::Simulation& simulation, Flux::InputActionId action, double deltaSeconds);
        // Le mouvement seul, vers raised : monde répliqué d'un client, où le serveur décide.
        void Animate(Flux::Scene& scene, double deltaSeconds);
        // Fin du jeu : roues et levier comme dans l'éditeur.
        void Reset(Flux::Scene& scene);
    }
}
