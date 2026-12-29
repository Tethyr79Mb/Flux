#pragma once

#include "Flux/Math/Color.hpp"
#include "Flux/Math/Vector2.hpp"
#include "Flux/Scene/ComponentRegistry.hpp"
#include "Flux/Scene/Components/Core.hpp"
#include "Flux/UI/Icons.hpp"

#include <expected>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Fichiers en graphe de nœuds (missions...) que l'éditeur sait ouvrir sans connaître ce qu'ils décrivent : le jeu
// déclare une GraphKind (EditorExtensions::AddGraphKind) et un GraphDocument, l'éditeur fait le reste (dessin, liens,
// réglages, annulation, enregistrement).
namespace Flux {
    class Scene;

    // Sorte de nœud.
    struct GraphNodeType
    {
        std::string label;
        std::string family; // titre du groupe dans le menu d'ajout ; les nœuds d'une famille se suivent
        Math::LinearColor color; // bandeau du nœud
        bool input = true;       // des liens peuvent y mener
        bool single = false;     // un seul par graphe (le départ)
        std::vector<std::string> outputs;        // libellés, un par sortie
        const ComponentInfo* settings = nullptr; // réglages, affichés comme les champs d'un composant
    };

    // Défaut signalé sur un nœud ; node -1 : le graphe entier.
    struct GraphProblem
    {
        int node = -1;
        std::string text;
    };

    // Graphe ouvert dans l'éditeur. Les nœuds sont désignés par leur indice, valable jusqu'au prochain RemoveNode ou
    // Read.
    class GraphDocument {
        public:
        virtual ~GraphDocument() = default;

        // Remplace tout le contenu ; en cas d'erreur, il ne change pas.
        virtual std::expected<void, std::string> Read(std::string_view text) = 0;
        virtual std::string Write() const = 0;

        // Réglages du graphe lui-même (titre...).
        virtual const ComponentInfo& GetSettingsInfo() const = 0;
        virtual void* GetSettings() = 0;

        virtual int GetNodeCount() const = 0;
        virtual int GetNodeType(int node) const = 0;              // indice dans GraphKind::nodeTypes
        virtual const std::string& GetNodeId(int node) const = 0; // gardé par Write et Read
        virtual Math::Vector2f GetNodePosition(int node) const = 0;
        virtual void SetNodePosition(int node, Math::Vector2f position) = 0;
        virtual void* GetNodeSettings(int node) = 0;
        // Nœuds où mène cette sortie.
        virtual std::span<const int> GetLinks(int node, int output) const = 0;

        virtual int AddNode(int type, Math::Vector2f position) = 0;
        virtual void RemoveNode(int node) = 0; // avec ses liens
        // Refusé, avec la raison : rien ne change.
        virtual std::expected<void, std::string> Link(int from, int output, int to) = 0;
        virtual void Unlink(int from, int output, int to) = 0;

        virtual std::vector<GraphProblem> FindProblems() const = 0;
    };

    // Où en est un nœud du graphe que le jeu déroule pendant Jouer.
    enum class GraphNodeState { Idle, Active, Done, Stopped };

    // Sorte de fichier.
    struct GraphKind
    {
        std::string name;     // « Mission » : titre du panneau de réglages
        std::string newLabel; // « Nouvelle mission » : menu du Contenu
        std::string extension; // « .fluxmission »
        UI::Icon icon = UI::Icon::File;
        std::vector<GraphNodeType> nodeTypes;
        std::function<std::unique_ptr<GraphDocument>()> create; // graphe neuf, de quoi commencer
        // Pendant Jouer : l'état de chaque nœud de document pour ce joueur, si le jeu déroule asset (chemin dans les
        // assets) ; false sinon. Facultatif. states garde sa mémoire d'une image à l'autre.
        std::function<bool(Scene& scene, Entity player, std::string_view asset, const GraphDocument& document,
                           std::vector<GraphNodeState>& states)> watch;
    };
}
