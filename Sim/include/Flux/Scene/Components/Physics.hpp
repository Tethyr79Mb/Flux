// Composants : les collisions.
#pragma once

#include "Flux/Math/Vector3.hpp"

#include <cstdint>
#include <string>

namespace Flux {
    enum class ColliderShape : std::uint8_t {
        Box,     // size
        Sphere,  // radius
        Capsule, // radius et height, debout selon y
        Mesh,    // triangles d'un modèle glTF (mesh, sinon le modèle de l'entité) : décor ou coque, jamais simulé
    };

    // Collision et physique (Jolt) d'une entité, pendant le jeu seulement. La forme est dans le repère de l'entité :
    // elle suit sa transformation, échelle comprise. Comme « Simulate Physics » d'Unreal : sans simulation, l'entité
    // est un décor immobile (sol, mur) ; avec, elle tombe et se cogne. Un objet simulé doit être une racine de la
    // hiérarchie (sans parent) ou un enfant direct d'un vaisseau (ShipComponent) : la physique réécrit sa position et
    // sa rotation.
    struct ColliderComponent
    {
        ColliderShape shape = ColliderShape::Box;
        Math::Vector3f size{1.0f, 1.0f, 1.0f}; // boîte : le cube unité par défaut, comme le maillage Cube
        float radius = 0.5f;
        float height = 2.0f; // capsule : hauteur totale, extrémités arrondies comprises
        Math::Vector3f center; // décalage du centre de la forme
        // Maillage : fichier .glb/.gltf relatif aux assets du projet, souvent une version simplifiée du modèle
        // (sols, parois, marches). Vide : le modèle affiché (ModelComponent) de l'entité.
        std::string mesh;

        bool simulatePhysics = false;
        // N'arrête que la caméra qui suit le joueur (verrière d'un cockpit) : personnages et objets la traversent.
        bool cameraOnly = false;
        // Décor que le jeu déplace (plateforme d'ascenseur, porte) : il emporte les personnages posés dessus et pousse
        // les objets. Dans un vaisseau, il ne compte pas dans l'enveloppe qui le fait buter sur le sol.
        bool movable = false;
        float mass = 0.0f;          // kg, objet simulé ; 0 : d'après le volume (densité de 1000 kg/m³, celle de l'eau)
        float friction = 0.5f;
        float restitution = 0.0f;   // rebond : 0 aucun, 1 parfait
        float gravityFactor = 1.0f; // 0 : flotte (dans l'espace)
        // Pendant le jeu (non enregistré) : false, comme sans collision (roue d'un train rentré) ; réglages gardés.
        bool enabled = true;
    };
}
