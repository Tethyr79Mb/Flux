#pragma once

#include <Flux/Scene/ComponentRegistry.hpp>

#include <string>

namespace Flux {
    class Engine;
}

namespace FluxEditor {
    // Réglage d'un champ décrit par le registre (composant d'un objet, nœud d'un graphe) : curseur, texte, liste,
    // fichier... true si la valeur change. Les champs qui dépendent de l'objet inspecté (rotation, animation) sont à
    // l'inspecteur (SceneEditor::DrawField).
    bool DrawFieldWidget(Flux::Engine& engine, const std::string& label, const Flux::FieldInfo& field, void* value);
}
