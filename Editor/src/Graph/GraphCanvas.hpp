#pragma once

#include <Flux/Core/GraphDocument.hpp>
#include <Flux/Math/Vector2.hpp>
#include <Flux/UI/Context.hpp>

#include <span>
#include <string>
#include <vector>

namespace Flux {
    class Input;

    namespace UI {
        class DrawList;
    }
}

namespace FluxEditor {
    // Vue d'un graphe de nœuds, sans rien savoir de ce qu'il décrit (missions, plus tard animations, dialogues) :
    //   molette : zoom autour de la souris ; clic droit ou du milieu glissé : déplacer la vue ; F : tout voir ;
    //   clic, Maj + clic, cadre tiré dans le vide : sélection ; nœud glissé : déplacé avec la sélection ;
    //   d'une pastille à un nœud : lien ; lâché dans le vide, ou clic droit : menu des nœuds à ajouter ;
    //   Suppr : retire la sélection (nœuds ou lien).
    // Sans Engine ni fichier : les tests la pilotent avec une souris simulée.
    class GraphCanvas {
        public:
        // À appeler à chaque image, après le panneau de réglages (un champ en saisie est validé avant que la sélection
        // change). Dessine dans list, limité à view. true : le graphe vient de changer.
        bool Update(const Flux::GraphKind& kind, Flux::GraphDocument& document, Flux::UI::Context& ui, const Flux::Input& input,
                    Flux::UI::DrawList& list, const Flux::UI::Rect& view);

        // Le graphe a changé hors de la vue (réglage, annulation) : textes et défauts seront refaits.
        void Invalidate() { m_stale = true; }
        // Le graphe vient d'être relu (annulation) : les indices du geste et du menu en cours ne valent plus.
        void Reset() {
            m_gesture = Gesture::None;
            m_menuNode = -1;
            m_menuLink = {};
            m_pending = {};
            SetSelection({});
            m_stale = true;
        }
        // Un geste est en cours : la modification n'est pas finie (un seul pas d'annulation).
        bool IsInteracting() const { return m_gesture != Gesture::None; }

        const std::vector<int>& GetSelection() const { return m_selection; }
        void SetSelection(std::vector<int> nodes);
        bool DeleteSelection(Flux::GraphDocument& document);
        bool HasSelection() const { return !m_selection.empty() || m_link.from >= 0; }
        void FrameAll() { m_frame = Frame::All; }
        void ShowNode(int node); // le sélectionne et l'amène au centre
        const std::vector<Flux::GraphProblem>& GetProblems() const { return m_problems; }

        // Pendant Jouer : où en est chaque nœud, un état par nœud ; vide : rien à montrer. À donner avant Update.
        void SetStates(std::span<const Flux::GraphNodeState> states) { m_states.assign(states.begin(), states.end()); }

        // Place à l'écran, à la dernière image (tests).
        Flux::UI::Rect GetNodeRect(int node) const;
        Flux::Math::Vector2f GetInputPoint(int node) const;
        Flux::Math::Vector2f GetOutputPoint(int node, int output) const;

        private:
        struct LinkRef
        {
            int from = -1;
            int output = 0;
            int to = -1;
            bool operator==(const LinkRef&) const = default;
        };
        // Ce qui se dessine d'un nœud, refait seulement quand le graphe change. Tailles en unités du graphe.
        struct Node
        {
            int type = 0;
            std::string title;
            std::vector<std::string> lines;    // réglages
            std::vector<std::string> problems; // renvoyés à la ligne
            float outputsTop = 0.0f; // 0 : une seule sortie, dans le bandeau
            Flux::Math::Vector2f position;
            Flux::Math::Vector2f size;
        };
        enum class Gesture { None, Pan, PanOrMenu, Move, Box, Link };
        enum class Frame { None, All, Node };

        void Refresh(const Flux::GraphKind& kind, Flux::GraphDocument& document, const Flux::UI::DrawList& list);
        void ApplyFrame();
        Flux::Math::Vector2f ToScreen(Flux::Math::Vector2f point) const { return m_origin + point * m_scale; }
        Flux::Math::Vector2f ToGraph(Flux::Math::Vector2f point) const { return (point - m_origin) * (1.0f / m_scale); }
        int FindNode(Flux::Math::Vector2f mouse) const;
        template <typename Visit>
        void ForEachLink(const Flux::GraphKind& kind, const Flux::GraphDocument& document, Visit&& visit) const;
        LinkRef FindLink(const Flux::GraphKind& kind, const Flux::GraphDocument& document, Flux::Math::Vector2f mouse) const;
        // Pastille sous la souris ; output -1 : l'entrée.
        bool FindPort(const Flux::GraphKind& kind, Flux::Math::Vector2f mouse, int& node, int& output) const;
        bool IsSelected(int node) const;

        void BeginGesture(const Flux::GraphKind& kind, const Flux::GraphDocument& document, const Flux::Input& input,
                          Flux::Math::Vector2f mouse);
        bool UpdateGesture(const Flux::GraphKind& kind, Flux::GraphDocument& document, Flux::UI::Context& ui, const Flux::Input& input,
                           Flux::Math::Vector2f mouse, bool mouseFree);
        bool TryLink(Flux::GraphDocument& document, LinkRef link);
        bool DropLink(const Flux::GraphKind& kind, Flux::GraphDocument& document, Flux::Math::Vector2f mouse, int target);
        void ShowMessage(std::string text);
        bool UpdateMenu(const Flux::GraphKind& kind, Flux::GraphDocument& document, Flux::UI::Context& ui);
        void AddNode(Flux::GraphDocument& document, int type);

        void Draw(const Flux::GraphKind& kind, const Flux::GraphDocument& document, const Flux::UI::Style& style,
                  Flux::UI::DrawList& list, Flux::Math::Vector2f mouse, bool mouseFree) const;
        void DrawNode(const Flux::GraphKind& kind, const Flux::UI::Style& style, Flux::UI::DrawList& list, int index, bool hovered) const;

        std::vector<Node> m_nodes;
        std::vector<Flux::GraphProblem> m_problems;
        std::vector<Flux::GraphNodeState> m_states;
        bool m_stale = true;
        std::vector<int> m_selection;
        LinkRef m_link; // lien sélectionné ; from -1 : aucun

        // Vue : pixels par unité, et place du point (0, 0) du graphe par rapport au coin de la vue.
        float m_zoom = 1.0f;
        Flux::Math::Vector2f m_pan;
        Flux::UI::Rect m_view{};
        float m_scale = 1.0f;          // m_zoom, et la taille du texte de l'éditeur
        Flux::Math::Vector2f m_origin; // écran
        Frame m_frame = Frame::All;
        int m_frameNode = -1;

        Gesture m_gesture = Gesture::None;
        Flux::Math::Vector2f m_startMouse;
        Flux::Math::Vector2f m_startPan;
        std::vector<Flux::Math::Vector2f> m_startPositions; // de m_selection
        std::vector<int> m_boxSelection;                    // avant le cadre (Maj)
        bool m_moved = false;
        int m_gestureNode = -1;
        int m_gestureOutput = -1; // Link : sortie d'où part le lien, -1 : parti d'une entrée

        // Menu ouvert : où ajouter, et ce qu'il faut relier au nouveau nœud.
        Flux::Math::Vector2f m_menuPosition;
        int m_menuNode = -1;
        LinkRef m_menuLink;
        LinkRef m_pending; // from ou to seul : lien lâché dans le vide

        std::string m_message; // lien refusé, montré quelques secondes
        double m_messageTime = 0.0;
    };
}
