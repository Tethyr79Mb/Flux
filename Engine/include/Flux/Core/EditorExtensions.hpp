#pragma once

#include "Flux/Core/GraphDocument.hpp"
#include "Flux/Export.hpp"
#include "Flux/Scene/Components/Core.hpp"
#include "Flux/UI/Icons.hpp"

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Flux {
    class Scene;

    // Objet que le jeu ajoute au panneau Placer de l'éditeur (chasseur armé, station à quais...). L'éditeur ne connaît
    // pas les composants du jeu : il crée l'entité, laisse build la remplir, puis la place devant la caméra.
    struct PlaceItem
    {
        std::string category; // catégorie du panneau : une de l'éditeur (« Espace »...) ou une nouvelle, à la suite
        std::string label;    // ligne du panneau et nom du pas d'annulation
        std::string name;     // nom de l'entité créée
        UI::Icon icon = UI::Icon::Cube;
        double distance = 5.0; // m devant la caméra : de quoi le voir en entier
        // Posé à l'horizontale, tourné vers la caméra et below mètres sous elle (une station : regardée d'en haut,
        // elle s'enfoncerait dans le sol de la scène). Seulement sur un clic : lâché dans la vue, il garde sa rotation.
        bool level = false;
        double below = 0.0;
        // Du bas de l'objet à son origine, en mètres. Ses modèles se chargent en arrière-plan : la première fois, leur
        // boîte est encore inconnue, et un vaisseau aux pattes basses serait posé enfoncé dans le sol.
        double foot = 0.0;
        bool dropToGround = true; // le bouton « Poser au sol » de la vue s'applique (pas à une tour de 4 km)
        std::function<void(Scene& scene, Entity entity)> build;
    };

    // Aimant de l'éditeur : une pièce (une arme) lâchée sur un support (un emport) dans l'onglet Scènes, ou déplacée au
    // gizmo près de lui, s'y fixe : elle devient son enfant, à sa place exacte. Le jeu dit ce qui est pièce ou support,
    // et pourquoi un support refuse une pièce ; l'éditeur cherche le support proche et fixe la pièce.
    struct MountRule
    {
        std::string title; // titre de la fenêtre qui dit le refus (« Emport »)
        std::function<bool(const Scene& scene, Entity entity)> isPart;
        std::function<bool(const Scene& scene, Entity entity)> isMount;
        // Pourquoi le support refuse la pièce (autre genre, trop grande, déjà occupé...), vide s'il l'accepte.
        std::function<std::string(const Scene& scene, Entity part, Entity mount)> refusal;
    };

    // Ce que le jeu ajoute à l'éditeur. Rempli par le jeu (FluxRegisterGame), vidé par GameModule::Unregister avant le
    // déchargement de la DLL : les fonctions build sont dans son code. Le client du jeu le remplit aussi, sans s'en servir.
    class FLUX_API EditorExtensions {
        public:
        void AddPlaceItem(PlaceItem item);
        std::span<const PlaceItem> GetPlaceItems() const { return m_placeItems; }
        const PlaceItem* FindPlaceItem(std::string_view label) const;
        void AddMountRule(MountRule rule);
        // Règle dont `part` est une pièce, nullptr sinon.
        const MountRule* FindMountRule(const Scene& scene, Entity part) const;
        void AddGraphKind(GraphKind kind);
        std::span<const GraphKind> GetGraphKinds() const { return m_graphKinds; }
        // D'après l'extension du nom de fichier ; nullptr si ce n'est pas un graphe.
        const GraphKind* FindGraphKind(std::string_view fileName) const;
        void Clear();

        private:
        std::vector<PlaceItem> m_placeItems;
        std::vector<MountRule> m_mountRules;
        std::vector<GraphKind> m_graphKinds;
    };
}
