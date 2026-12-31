#include "Graph/GraphCanvas.hpp"

#include <Flux/Platform/Input.hpp>
#include <Flux/UI/DrawList.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <format>
#include <utility>

namespace FluxEditor {
    using namespace Flux;
    using Math::LinearColor;
    using Math::Vector2f;

    namespace {
        // Unités du graphe : un pixel au zoom 1, texte de l'éditeur compact.
        constexpr float ReferenceFont = 13.0f;
        constexpr float TextSize = 12.0f;
        constexpr float NodeWidth = 180.0f;
        constexpr float HeaderHeight = 26.0f;
        constexpr float LineHeight = 17.0f;
        constexpr float Padding = 9.0f;
        constexpr float PortRadius = 5.0f;
        constexpr float Grid = 10.0f; // les nœuds s'y alignent
        constexpr std::size_t MaxLines = 3;

        constexpr float PortGrab = 11.0f; // pixels
        constexpr float LinkGrab = 6.0f;
        constexpr float DragThreshold = 3.0f;
        constexpr float MinZoom = 0.2f;
        constexpr float MaxZoom = 2.5f;
        constexpr double MessageSeconds = 4.0;

        const LinearColor SelectionColor = LinearColor::FromSrgb8(255, 165, 40);
        const LinearColor ErrorColor = LinearColor::FromSrgb8(232, 84, 76);
        const LinearColor ActiveColor = LinearColor::FromSrgb8(90, 190, 255);
        const LinearColor DoneColor = LinearColor::FromSrgb8(86, 196, 120);

        double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

        bool Contains(const UI::Rect& rect, Vector2f point) {
            return point.x >= rect.min.x && point.y >= rect.min.y && point.x < rect.max.x && point.y < rect.max.y;
        }

        float Distance(Vector2f a, Vector2f b) { return std::hypot(a.x - b.x, a.y - b.y); }

        LinearColor Faded(LinearColor color, float alpha) {
            color.a *= alpha;
            return color;
        }

        // Courbe d'un lien, de la sortie (à droite) à l'entrée (à gauche), en segments.
        constexpr std::size_t CurvePoints = 25;
        std::array<Vector2f, CurvePoints> Curve(Vector2f a, Vector2f b, float scale) {
            const float reach = std::max(std::abs(b.x - a.x) * 0.5f, std::min(40.0f * scale, Distance(a, b)));
            const Vector2f c = a + Vector2f{reach, 0.0f};
            const Vector2f d = b - Vector2f{reach, 0.0f};
            std::array<Vector2f, CurvePoints> points;
            for (std::size_t i = 0; i < CurvePoints; ++i) {
                const float t = static_cast<float>(i) / static_cast<float>(CurvePoints - 1);
                const float s = 1.0f - t;
                points[i] = a * (s * s * s) + c * (3.0f * s * s * t) + d * (3.0f * s * t * t) + b * (t * t * t);
            }
            return points;
        }

        void DrawCurve(UI::DrawList& list, Vector2f a, Vector2f b, float scale, LinearColor color, float thickness) {
            const auto points = Curve(a, b, scale);
            // Un trait plus large et pâle dessous adoucit les bords (AddLine n'est pas anticrénelé).
            for (const auto& [color2, width] : {std::pair{Faded(color, 0.3f), thickness + 1.5f}, std::pair{color, thickness}}) {
                for (std::size_t i = 0; i + 1 < points.size(); ++i) {
                    list.AddLine(points[i], points[i + 1], color2, width);
                }
            }
        }

        float DistanceToSegment(Vector2f point, Vector2f a, Vector2f b) {
            const Vector2f d = b - a;
            const float length = d.x * d.x + d.y * d.y;
            const float t = length > 0.0f ? std::clamp(((point.x - a.x) * d.x + (point.y - a.y) * d.y) / length, 0.0f, 1.0f) : 0.0f;
            return Distance(point, a + d * t);
        }

        Vector2f Snap(Vector2f point) { return {std::round(point.x / Grid) * Grid, std::round(point.y / Grid) * Grid}; }

        void PopCharacter(std::string& text) { // un caractère UTF-8 entier
            while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80) {
                text.pop_back();
            }
            if (!text.empty()) {
                text.pop_back();
            }
        }

        std::string Shorten(const UI::DrawList& list, std::string text, float width) {
            if (list.MeasureText(text, TextSize).x <= width) {
                return text;
            }
            while (!text.empty() && list.MeasureText(text + "...", TextSize).x > width) {
                PopCharacter(text);
            }
            return text + "...";
        }

        void Wrap(const UI::DrawList& list, const std::string& text, float width, std::vector<std::string>& lines) {
            std::string line;
            for (std::size_t begin = 0; begin < text.size();) {
                const std::size_t end = std::min(text.find(' ', begin), text.size());
                const std::string word = text.substr(begin, end - begin);
                const std::string longer = line.empty() ? word : line + ' ' + word;
                if (!line.empty() && list.MeasureText(longer, TextSize).x > width) {
                    lines.push_back(std::move(line));
                    line = word;
                } else {
                    line = longer;
                }
                begin = end + 1;
            }
            if (!line.empty()) {
                lines.push_back(Shorten(list, std::move(line), width)); // un mot seul plus large que le nœud
            }
        }

        // Valeur d'un réglage, en court ; vide : rien à montrer.
        std::string FieldText(const FieldInfo& field, void* settings) {
            const void* value = field.access(settings);
            const std::string unit = field.options.unit.empty() ? std::string() : " " + field.options.unit;
            switch (field.type) {
                case FieldType::Bool: return *static_cast<const bool*>(value) ? "oui" : "non";
                case FieldType::Int: return std::format("{}{}", *static_cast<const std::int32_t*>(value), unit);
                case FieldType::Float: return std::format("{:.{}f}{}", *static_cast<const float*>(value), field.options.decimals, unit);
                case FieldType::Double: return std::format("{:.{}f}{}", *static_cast<const double*>(value), field.options.decimals, unit);
                case FieldType::String: {
                    const std::string& text = *static_cast<const std::string*>(value);
                    if (field.asset == AssetType::None) {
                        return text;
                    }
                    const std::size_t slash = text.rfind('/'); // npos + 1 : depuis le début
                    return text.substr(slash + 1, text.find('.', slash + 1) - slash - 1); // sans dossier ni extension
                }
                case FieldType::Enum: {
                    const auto found = std::ranges::find(field.enumOptions, field.getEnum(value), &EnumOption::value);
                    return found != field.enumOptions.end() ? found->label : std::string();
                }
                default: return {};
            }
        }

        // « Lieu (vide : la station) » : le nom seul, la précision reste dans le panneau.
        std::string_view ShortLabel(const std::string& label) { return std::string_view(label).substr(0, label.find(" (")); }
    }

    void GraphCanvas::Refresh(const GraphKind& kind, GraphDocument& document, const UI::DrawList& list) {
        m_stale = false;
        m_problems = document.FindProblems();
        m_nodes.clear();
        const float width = NodeWidth - 2.0f * Padding;
        for (int index = 0; index < document.GetNodeCount(); ++index) {
            Node& node = m_nodes.emplace_back();
            node.type = document.GetNodeType(index);
            node.position = document.GetNodePosition(index);
            const GraphNodeType& type = kind.nodeTypes[static_cast<std::size_t>(node.type)];
            if (type.settings) {
                for (const FieldInfo& field : type.settings->fields) {
                    if (node.lines.size() == MaxLines || field.options.hidden) {
                        continue;
                    }
                    if (const std::string value = FieldText(field, document.GetNodeSettings(index)); !value.empty()) {
                        node.lines.push_back(Shorten(list, std::format("{} : {}", ShortLabel(field.label), value), width));
                    }
                }
            }
            for (const GraphProblem& problem : m_problems) {
                if (problem.node == index) {
                    Wrap(list, problem.text, width, node.problems);
                }
            }
            node.title = Shorten(list, type.label, node.problems.empty() ? width : width - TextSize); // place de l'icône
            float height = HeaderHeight;
            if (!node.lines.empty()) {
                height += 5.0f + LineHeight * static_cast<float>(node.lines.size()) + 4.0f;
            }
            if (type.outputs.size() > 1) {
                node.outputsTop = height;
                height += LineHeight * static_cast<float>(type.outputs.size()) + 4.0f;
            }
            if (!node.problems.empty()) {
                height += 4.0f + LineHeight * static_cast<float>(node.problems.size()) + 4.0f;
            }
            node.size = {NodeWidth, std::max(height, HeaderHeight + 6.0f)};
        }
        std::erase_if(m_selection, [&](int node) { return node >= static_cast<int>(m_nodes.size()); });
        // Lien sélectionné retiré par ailleurs (annulation).
        const auto exists = [&] {
            const int count = static_cast<int>(m_nodes.size());
            return m_link.from < count && m_link.to < count
                && m_link.output < static_cast<int>(kind.nodeTypes[static_cast<std::size_t>(document.GetNodeType(m_link.from))].outputs.size())
                && std::ranges::contains(document.GetLinks(m_link.from, m_link.output), m_link.to);
        };
        if (m_link.from >= 0 && !exists()) {
            m_link = {};
        }
    }

    void GraphCanvas::SetSelection(std::vector<int> nodes) {
        m_selection = std::move(nodes);
        m_link = {};
    }

    void GraphCanvas::ShowNode(int node) {
        SetSelection({node});
        m_frame = Frame::Node;
        m_frameNode = node;
    }

    bool GraphCanvas::IsSelected(int node) const { return std::ranges::contains(m_selection, node); }

    UI::Rect GraphCanvas::GetNodeRect(int node) const {
        const Node& shown = m_nodes[static_cast<std::size_t>(node)];
        return {ToScreen(shown.position), ToScreen(shown.position + shown.size)};
    }

    Vector2f GraphCanvas::GetInputPoint(int node) const {
        return ToScreen(m_nodes[static_cast<std::size_t>(node)].position + Vector2f{0.0f, HeaderHeight * 0.5f});
    }

    Vector2f GraphCanvas::GetOutputPoint(int node, int output) const {
        const Node& shown = m_nodes[static_cast<std::size_t>(node)];
        // Une seule sortie : dans le bandeau, en face de l'entrée ; plusieurs : une par ligne, avec leur nom.
        const float y = shown.outputsTop == 0.0f ? HeaderHeight * 0.5f : shown.outputsTop + LineHeight * (static_cast<float>(output) + 0.5f);
        return ToScreen(shown.position + Vector2f{shown.size.x, y});
    }

    void GraphCanvas::ApplyFrame() {
        const Frame frame = std::exchange(m_frame, Frame::None);
        if (frame == Frame::None || m_nodes.empty()) {
            return;
        }
        const Vector2f size = m_view.GetSize();
        const float unit = m_scale / m_zoom;
        Vector2f min = m_nodes.front().position;
        Vector2f max = min;
        const auto include = [&](const Node& node) {
            min = {std::min(min.x, node.position.x), std::min(min.y, node.position.y)};
            max = {std::max(max.x, node.position.x + node.size.x), std::max(max.y, node.position.y + node.size.y)};
        };
        if (frame == Frame::Node && m_frameNode < static_cast<int>(m_nodes.size())) {
            const Node& node = m_nodes[static_cast<std::size_t>(m_frameNode)];
            min = max = node.position;
            include(node);
        } else {
            std::ranges::for_each(m_nodes, include);
            const float margin = 60.0f;
            const Vector2f room{std::max(max.x - min.x, 1.0f) * unit + 2.0f * margin, std::max(max.y - min.y, 1.0f) * unit + 2.0f * margin};
            m_zoom = std::clamp(std::min(size.x / room.x, size.y / room.y), MinZoom, 1.0f);
        }
        m_scale = m_zoom * unit;
        m_pan = size * 0.5f - (min + max) * (0.5f * m_scale);
        m_origin = m_view.min + m_pan;
    }

    int GraphCanvas::FindNode(Vector2f mouse) const {
        for (int index = static_cast<int>(m_nodes.size()) - 1; index >= 0; --index) { // le dernier dessiné est devant
            if (Contains(GetNodeRect(index), mouse)) {
                return index;
            }
        }
        return -1;
    }

    bool GraphCanvas::FindPort(const GraphKind& kind, Vector2f mouse, int& node, int& output) const {
        for (int index = static_cast<int>(m_nodes.size()) - 1; index >= 0; --index) {
            const GraphNodeType& type = kind.nodeTypes[static_cast<std::size_t>(m_nodes[static_cast<std::size_t>(index)].type)];
            for (int i = 0; i < static_cast<int>(type.outputs.size()); ++i) {
                if (Distance(GetOutputPoint(index, i), mouse) <= PortGrab) {
                    node = index;
                    output = i;
                    return true;
                }
            }
            if (type.input && Distance(GetInputPoint(index), mouse) <= PortGrab) {
                node = index;
                output = -1;
                return true;
            }
        }
        return false;
    }

    template <typename Visit>
    void GraphCanvas::ForEachLink(const GraphKind& kind, const GraphDocument& document, Visit&& visit) const {
        for (int from = 0; from < static_cast<int>(m_nodes.size()); ++from) {
            const GraphNodeType& type = kind.nodeTypes[static_cast<std::size_t>(m_nodes[static_cast<std::size_t>(from)].type)];
            for (int output = 0; output < static_cast<int>(type.outputs.size()); ++output) {
                for (const int to : document.GetLinks(from, output)) {
                    visit(LinkRef{from, output, to});
                }
            }
        }
    }

    GraphCanvas::LinkRef GraphCanvas::FindLink(const GraphKind& kind, const GraphDocument& document, Vector2f mouse) const {
        LinkRef found;
        float best = LinkGrab;
        ForEachLink(kind, document, [&](const LinkRef& link) {
            const auto points = Curve(GetOutputPoint(link.from, link.output), GetInputPoint(link.to), m_scale);
            for (std::size_t i = 0; i + 1 < points.size(); ++i) {
                if (const float distance = DistanceToSegment(mouse, points[i], points[i + 1]); distance < best) {
                    best = distance;
                    found = link;
                }
            }
        });
        return found;
    }

    bool GraphCanvas::DeleteSelection(GraphDocument& document) {
        if (m_link.from >= 0) {
            document.Unlink(m_link.from, m_link.output, m_link.to);
        } else if (!m_selection.empty()) {
            std::ranges::sort(m_selection, std::ranges::greater{}); // du dernier au premier : les indices restants tiennent
            for (const int node : m_selection) {
                document.RemoveNode(node);
            }
        } else {
            return false;
        }
        SetSelection({});
        m_gesture = Gesture::None;
        m_stale = true;
        return true;
    }

    void GraphCanvas::BeginGesture(const GraphKind& kind, const GraphDocument& document, const Input& input, Vector2f mouse) {
        const bool left = input.WasMouseButtonPressed(MouseButton::Left);
        const bool right = input.WasMouseButtonPressed(MouseButton::Right);
        if (!left && !right && !input.WasMouseButtonPressed(MouseButton::Middle)) {
            return;
        }
        m_startMouse = mouse;
        m_startPan = m_pan;
        m_moved = false;
        if (!left) {
            m_gesture = right ? Gesture::PanOrMenu : Gesture::Pan;
            return;
        }
        if (FindPort(kind, mouse, m_gestureNode, m_gestureOutput)) {
            m_gesture = Gesture::Link;
            return;
        }
        const bool extend = input.IsShiftDown();
        if (const int node = FindNode(mouse); node >= 0) {
            m_link = {};
            if (extend && IsSelected(node)) {
                std::erase(m_selection, node);
                return;
            }
            if (!IsSelected(node)) {
                if (!extend) {
                    m_selection.clear();
                }
                m_selection.push_back(node);
            }
            m_gesture = Gesture::Move;
            m_gestureNode = node;
            m_startPositions.clear();
            for (const int selected : m_selection) {
                m_startPositions.push_back(document.GetNodePosition(selected));
            }
            return;
        }
        if (const LinkRef link = FindLink(kind, document, mouse); link.from >= 0) {
            SetSelection({});
            m_link = link;
            return;
        }
        if (!extend) {
            m_selection.clear();
        }
        m_link = {};
        m_boxSelection = m_selection;
        m_gesture = Gesture::Box;
    }

    void GraphCanvas::ShowMessage(std::string text) {
        m_message = std::move(text);
        m_messageTime = Now();
    }

    bool GraphCanvas::TryLink(GraphDocument& document, LinkRef link) {
        if (auto linked = document.Link(link.from, link.output, link.to); !linked) {
            ShowMessage(std::move(linked.error()));
            return false;
        }
        m_stale = true;
        return true;
    }

    // Lien lâché sur un nœud, ou sur une de ses pastilles.
    bool GraphCanvas::DropLink(const GraphKind& kind, GraphDocument& document, Vector2f mouse, int target) {
        int port = -1;
        int output = -1;
        if (!FindPort(kind, mouse, port, output) || port != target) {
            output = -1;
        }
        const auto typeOf = [&](int node) -> const GraphNodeType& {
            return kind.nodeTypes[static_cast<std::size_t>(m_nodes[static_cast<std::size_t>(node)].type)];
        };
        if (m_gestureOutput >= 0) {
            if (!typeOf(target).input) {
                ShowMessage("aucun lien ne peut mener à cette étape");
                return false;
            }
            return TryLink(document, {m_gestureNode, m_gestureOutput, target});
        }
        // Tiré à l'envers, d'une entrée : la première sortie, sauf si une autre est visée.
        if (typeOf(target).outputs.empty()) {
            ShowMessage("cette étape n'a pas de sortie");
            return false;
        }
        return TryLink(document, {target, std::max(output, 0), m_gestureNode});
    }

    bool GraphCanvas::UpdateGesture(const GraphKind& kind, GraphDocument& document, UI::Context& ui, const Input& input,
                                    Vector2f mouse, bool mouseFree) {
        const MouseButton button = m_gesture == Gesture::PanOrMenu ? MouseButton::Right
                                 : m_gesture == Gesture::Pan       ? MouseButton::Middle
                                                                   : MouseButton::Left;
        const bool released = !input.IsMouseButtonDown(button);
        m_moved = m_moved || Distance(mouse, m_startMouse) > DragThreshold;
        bool changed = false;
        switch (m_gesture) {
            case Gesture::None: return false;
            case Gesture::Pan:
            case Gesture::PanOrMenu:
                if (m_moved) {
                    m_pan = m_startPan + mouse - m_startMouse;
                    m_origin = m_view.min + m_pan;
                } else if (released && m_gesture == Gesture::PanOrMenu) {
                    m_menuPosition = ToGraph(mouse);
                    m_menuNode = FindNode(mouse);
                    m_menuLink = m_menuNode < 0 ? FindLink(kind, document, mouse) : LinkRef{};
                    m_pending = {};
                    if (m_menuNode >= 0 && !IsSelected(m_menuNode)) {
                        SetSelection({m_menuNode});
                    } else if (m_menuLink.from >= 0) {
                        SetSelection({});
                        m_link = m_menuLink;
                    }
                    ui.OpenPopupMenu("graphe", mouse);
                }
                break;
            case Gesture::Move:
                if (m_moved) {
                    // Le nœud tenu s'aligne sur la grille ; les autres gardent leur écart avec lui.
                    const auto held = std::ranges::find(m_selection, m_gestureNode) - m_selection.begin();
                    const Vector2f start = m_startPositions[static_cast<std::size_t>(held)];
                    const Vector2f delta = Snap(start + (mouse - m_startMouse) * (1.0f / m_scale)) - start;
                    for (std::size_t i = 0; i < m_selection.size(); ++i) {
                        const Vector2f position = m_startPositions[i] + delta;
                        Node& node = m_nodes[static_cast<std::size_t>(m_selection[i])];
                        if (position.x != node.position.x || position.y != node.position.y) {
                            node.position = position; // les textes ne changent pas : rien à refaire
                            document.SetNodePosition(m_selection[i], position);
                            changed = true;
                        }
                    }
                } else if (released && !input.IsShiftDown()) {
                    SetSelection({m_gestureNode}); // simple clic dans une sélection : lui seul
                }
                break;
            case Gesture::Box: {
                m_selection = m_boxSelection;
                const UI::Rect box{{std::min(mouse.x, m_startMouse.x), std::min(mouse.y, m_startMouse.y)},
                                   {std::max(mouse.x, m_startMouse.x), std::max(mouse.y, m_startMouse.y)}};
                for (int index = 0; m_moved && index < static_cast<int>(m_nodes.size()); ++index) {
                    const UI::Rect rect = GetNodeRect(index);
                    if (rect.min.x < box.max.x && rect.max.x > box.min.x && rect.min.y < box.max.y && rect.max.y > box.min.y
                        && !IsSelected(index)) {
                        m_selection.push_back(index);
                    }
                }
                break;
            }
            case Gesture::Link:
                if (released && m_moved && mouseFree) {
                    int target = FindNode(mouse);
                    if (int port = -1, output = -1; target < 0 && FindPort(kind, mouse, port, output)) {
                        target = port; // la moitié d'une pastille dépasse du nœud
                    }
                    if (target < 0) {
                        m_menuPosition = ToGraph(mouse);
                        m_menuNode = -1;
                        m_menuLink = {};
                        m_pending = m_gestureOutput >= 0 ? LinkRef{m_gestureNode, m_gestureOutput, -1} : LinkRef{-1, 0, m_gestureNode};
                        ui.OpenPopupMenu("graphe", mouse);
                    } else if (target != m_gestureNode) {
                        changed = DropLink(kind, document, mouse, target);
                    }
                }
                break;
        }
        if (released) {
            m_gesture = Gesture::None;
        }
        return changed;
    }

    bool GraphCanvas::UpdateMenu(const GraphKind& kind, GraphDocument& document, UI::Context& ui) {
        if (!ui.BeginPopupMenu("graphe")) {
            m_pending = {};
            return false;
        }
        bool changed = false;
        if (m_menuNode >= 0) {
            if (ui.MenuItem(m_selection.size() > 1 ? "Supprimer la sélection" : "Supprimer", "Suppr", true, UI::Icon::Trash)) {
                changed = DeleteSelection(document);
            }
            ui.EndMenu();
            return changed;
        }
        const bool insert = m_menuLink.from >= 0;
        if (insert) {
            if (ui.MenuItem("Supprimer le lien", "Suppr", true, UI::Icon::Trash)) {
                changed = DeleteSelection(document);
            }
            ui.Separator();
            ui.TextDisabled("Insérer sur ce lien :");
        }
        const std::string* family = nullptr;
        int chosen = -1;
        for (int index = 0; index < static_cast<int>(kind.nodeTypes.size()); ++index) {
            const GraphNodeType& type = kind.nodeTypes[static_cast<std::size_t>(index)];
            const bool needsInput = insert || m_pending.from >= 0;
            const bool needsOutput = insert || m_pending.to >= 0;
            if ((needsInput && !type.input) || (needsOutput && type.outputs.empty())
                || (type.single && std::ranges::contains(m_nodes, index, &Node::type))) {
                continue;
            }
            if (!family || *family != type.family) {
                family = &type.family;
                ui.TextDisabled(type.family);
            }
            if (ui.MenuItem(type.label)) {
                chosen = index;
            }
        }
        ui.EndMenu();
        if (chosen >= 0) {
            AddNode(document, chosen);
            changed = true;
        }
        return changed;
    }

    void GraphCanvas::AddNode(GraphDocument& document, int type) {
        // Le nœud arrive par la pastille reliée ; inséré sur un lien, il s'y centre.
        Vector2f position = m_menuPosition - Vector2f{0.0f, HeaderHeight * 0.5f};
        if (m_menuLink.from >= 0) {
            position.x -= NodeWidth * 0.5f;
        } else if (m_pending.to >= 0) {
            position.x -= NodeWidth;
        }
        const int node = document.AddNode(type, Snap(position));
        if (m_menuLink.from >= 0) {
            document.Unlink(m_menuLink.from, m_menuLink.output, m_menuLink.to);
            TryLink(document, {m_menuLink.from, m_menuLink.output, node});
            TryLink(document, {node, 0, m_menuLink.to});
        } else if (m_pending.from >= 0) {
            TryLink(document, {m_pending.from, m_pending.output, node});
        } else if (m_pending.to >= 0) {
            TryLink(document, {node, 0, m_pending.to});
        }
        m_pending = {};
        m_stale = true;
        SetSelection({node});
    }

    bool GraphCanvas::Update(const GraphKind& kind, GraphDocument& document, UI::Context& ui, const Input& input, UI::DrawList& list,
                             const UI::Rect& view) {
        if (view.max.x - view.min.x < 1.0f || view.max.y - view.min.y < 1.0f) {
            m_gesture = Gesture::None;
            return false; // vue écrasée par les panneaux
        }
        if (m_stale) {
            Refresh(kind, document, list);
        }
        m_view = view;
        m_scale = m_zoom * ui.GetStyle().fontSize / ReferenceFont;
        m_origin = view.min + m_pan;
        ApplyFrame();

        const Vector2f mouse = input.GetMousePosition();
        const bool mouseFree = !ui.WantsMouse() && Contains(view, mouse);
        if (const float wheel = mouseFree ? input.GetWheelDelta() : 0.0f; wheel != 0.0f) {
            const Vector2f fixed = ToGraph(mouse); // reste sous la souris
            const float unit = m_scale / m_zoom;
            m_zoom = std::clamp(m_zoom * std::pow(1.15f, wheel), MinZoom, MaxZoom);
            m_scale = m_zoom * unit;
            m_pan = mouse - view.min - fixed * m_scale;
            m_origin = view.min + m_pan;
        }
        if (m_gesture == Gesture::None && mouseFree) {
            BeginGesture(kind, document, input, mouse);
        }
        bool changed = UpdateGesture(kind, document, ui, input, mouse, mouseFree);
        if (m_gesture == Gesture::None && !ui.WantsKeyboard() && !input.IsControlDown()) {
            if (input.WasKeyPressed(Key::Delete)) {
                changed |= DeleteSelection(document);
            } else if (input.WasKeyPressed(Key::Escape)) {
                SetSelection({});
            } else if (mouseFree && input.WasLetterPressed('F')) {
                FrameAll(); // à l'image suivante
            }
        }
        changed |= UpdateMenu(kind, document, ui);
        if (m_stale) {
            Refresh(kind, document, list);
        }
        Draw(kind, document, ui.GetStyle(), list, mouse, mouseFree);
        return changed;
    }

    void GraphCanvas::Draw(const GraphKind& kind, const GraphDocument& document, const UI::Style& style, UI::DrawList& list,
                           Vector2f mouse, bool mouseFree) const {
        list.SetClipRect(m_view.min, m_view.max);
        list.AddRect(m_view.min, m_view.max, style.windowBackground);
        // Quadrillage : un trait tous les 50, plus marqué tous les 250 ; de loin, seulement les marqués.
        for (const auto& [step, alpha] : {std::pair{50.0f, 0.03f}, std::pair{250.0f, 0.06f}}) {
            const float spacing = step * m_scale;
            if (spacing < 14.0f) {
                continue;
            }
            const LinearColor color = Faded(style.textDisabled, alpha);
            const auto first = [&](float origin, float edge) { return origin + std::ceil((edge - origin) / spacing) * spacing; };
            for (float x = first(m_origin.x, m_view.min.x); x < m_view.max.x; x += spacing) {
                list.AddRect({std::round(x), m_view.min.y}, {std::round(x) + 1.0f, m_view.max.y}, color);
            }
            for (float y = first(m_origin.y, m_view.min.y); y < m_view.max.y; y += spacing) {
                list.AddRect({m_view.min.x, std::round(y)}, {m_view.max.x, std::round(y) + 1.0f}, color);
            }
        }

        int hoveredPort = -1;
        int hoveredOutput = -1;
        const bool overPort = mouseFree && FindPort(kind, mouse, hoveredPort, hoveredOutput);
        const int hoveredNode = mouseFree ? FindNode(mouse) : -1;
        const LinkRef hoveredLink = mouseFree && !overPort && hoveredNode < 0 && m_gesture == Gesture::None
                                        ? FindLink(kind, document, mouse)
                                        : LinkRef{};
        const float thickness = std::clamp(2.0f * m_scale, 1.0f, 4.0f);
        ForEachLink(kind, document, [&](const LinkRef& link) {
            const LinearColor color = link == m_link ? SelectionColor : link == hoveredLink ? style.text : style.textDisabled;
            DrawCurve(list, GetOutputPoint(link.from, link.output), GetInputPoint(link.to), m_scale, color, thickness);
        });
        for (int index = 0; index < static_cast<int>(m_nodes.size()); ++index) {
            DrawNode(kind, style, list, index, index == hoveredNode);
        }
        if (overPort) {
            const Vector2f point = hoveredOutput < 0 ? GetInputPoint(hoveredPort) : GetOutputPoint(hoveredPort, hoveredOutput);
            list.AddCircle(point, PortRadius * m_scale + 2.0f, SelectionColor);
        }
        // Lien tiré, ou qui attend le choix d'un nœud dans le menu.
        if (m_gesture == Gesture::Link && m_moved) {
            m_gestureOutput >= 0 ? DrawCurve(list, GetOutputPoint(m_gestureNode, m_gestureOutput), mouse, m_scale, SelectionColor, thickness)
                                 : DrawCurve(list, mouse, GetInputPoint(m_gestureNode), m_scale, SelectionColor, thickness);
        } else if (m_pending.from >= 0) {
            DrawCurve(list, GetOutputPoint(m_pending.from, m_pending.output), ToScreen(m_menuPosition), m_scale, SelectionColor, thickness);
        } else if (m_pending.to >= 0) {
            DrawCurve(list, ToScreen(m_menuPosition), GetInputPoint(m_pending.to), m_scale, SelectionColor, thickness);
        }
        if (m_gesture == Gesture::Box && m_moved) {
            const Vector2f min{std::min(mouse.x, m_startMouse.x), std::min(mouse.y, m_startMouse.y)};
            const Vector2f max{std::max(mouse.x, m_startMouse.x), std::max(mouse.y, m_startMouse.y)};
            list.AddRect(min, max, Faded(SelectionColor, 0.12f));
            list.AddRectOutline(min, max, SelectionColor);
        }

        // Défauts du graphe entier, en haut ; lien refusé, en bas.
        const float line = std::round(style.fontSize * 1.5f);
        Vector2f cursor = m_view.min + Vector2f{12.0f, 10.0f};
        for (const GraphProblem& problem : m_problems) {
            if (problem.node < 0) {
                UI::DrawIcon(list, UI::Icon::Error, cursor, style.fontSize);
                list.AddText(cursor + Vector2f{style.fontSize + 6.0f, -1.0f}, problem.text, style.fontSize, style.text);
                cursor.y += line;
            }
        }
        if (!m_message.empty() && Now() - m_messageTime < MessageSeconds) {
            const Vector2f size = list.MeasureText(m_message, style.fontSize);
            const Vector2f min{std::round(0.5f * (m_view.min.x + m_view.max.x - size.x)), m_view.max.y - size.y - 24.0f};
            const Vector2f padding{10.0f, 6.0f};
            list.AddRoundedRect(min - padding, min + size + padding, style.panelBackground, style.frameRounding);
            list.AddRoundedRectOutline(min - padding, min + size + padding, ErrorColor, style.frameRounding);
            list.AddText(min, m_message, style.fontSize, style.text);
        }
        list.ResetClipRect();
    }

    void GraphCanvas::DrawNode(const GraphKind& kind, const UI::Style& style, UI::DrawList& list, int index, bool hovered) const {
        const Node& node = m_nodes[static_cast<std::size_t>(index)];
        const GraphNodeType& type = kind.nodeTypes[static_cast<std::size_t>(node.type)];
        const auto [min, max] = GetNodeRect(index);
        const float port = PortRadius * m_scale;
        if (max.x + port < m_view.min.x || min.x - port > m_view.max.x || max.y < m_view.min.y || min.y > m_view.max.y) {
            return;
        }
        const float radius = 5.0f * m_scale;
        LinearColor background = style.panelBackground;
        background.a = 1.0f;
        list.AddRoundedRect(min, max, background, radius);
        list.AddRoundedRect(min, {max.x, min.y + HeaderHeight * m_scale}, type.color, radius);
        list.AddRect({min.x, min.y + (HeaderHeight - 6.0f) * m_scale}, {max.x, min.y + HeaderHeight * m_scale}, type.color);
        const bool selected = IsSelected(index);
        // Pendant Jouer : un halo autour de l'étape en cours, un contour sur les faites. Le contour habituel reste dessus.
        const std::size_t at = static_cast<std::size_t>(index);
        const GraphNodeState state = at < m_states.size() ? m_states[at] : GraphNodeState::Idle;
        if (state == GraphNodeState::Active || state == GraphNodeState::Done) {
            const bool active = state == GraphNodeState::Active;
            const Vector2f margin{active ? 4.0f : 2.0f, active ? 4.0f : 2.0f};
            list.AddRoundedRectOutline(min - margin, max + margin, active ? ActiveColor : DoneColor, radius + margin.x, active ? 4.0f : 2.0f);
        }
        const LinearColor outline = selected ? SelectionColor : !node.problems.empty() ? ErrorColor : hovered ? style.text : style.panelBorder;
        list.AddRoundedRectOutline(min, max, outline, radius, selected ? 2.0f : 1.0f);

        const float textSize = TextSize * m_scale;
        if (textSize >= 5.0f) { // plus petit : illisible
            const LinearColor light = LinearColor::FromSrgb8(245, 246, 248); // sur le bandeau, dans tous les thèmes
            const auto text = [&](float x, float y, const std::string& value, LinearColor color) {
                list.AddText(min + Vector2f{x, y} * m_scale, value, textSize, color);
            };
            text(Padding, 0.5f * (HeaderHeight - TextSize) - 1.0f, node.title, light);
            // Dit aussi par écrit, au-dessus : la couleur seule ne suffit pas à tout le monde.
            switch (state) {
                case GraphNodeState::Idle: break;
                case GraphNodeState::Active: text(0.0f, -TextSize - 7.0f, "En cours", ActiveColor); break;
                case GraphNodeState::Done: text(0.0f, -TextSize - 7.0f, "Faite", DoneColor); break;
                case GraphNodeState::Stopped: text(0.0f, -TextSize - 7.0f, "Arrêtée", style.textDisabled); break;
            }
            if (!node.problems.empty()) {
                const float size = TextSize * m_scale;
                UI::DrawIcon(list, UI::Icon::Error, {max.x - size - Padding * m_scale, min.y + 0.5f * (HeaderHeight * m_scale - size)}, size);
            }
            float y = HeaderHeight + 5.0f;
            for (const std::string& value : node.lines) {
                text(Padding, y, value, style.text);
                y += LineHeight;
            }
            if (type.outputs.size() > 1) {
                for (std::size_t output = 0; output < type.outputs.size(); ++output) {
                    const std::string& label = type.outputs[output];
                    const float width = list.MeasureText(label, TextSize).x;
                    text(NodeWidth - Padding - width, node.outputsTop + LineHeight * static_cast<float>(output) + 1.0f, label, style.textDisabled);
                }
            }
            y = node.size.y - 4.0f - LineHeight * static_cast<float>(node.problems.size());
            for (const std::string& value : node.problems) {
                text(Padding, y, value, ErrorColor);
                y += LineHeight;
            }
        }
        const auto drawPort = [&](Vector2f center) {
            list.AddCircle(center, port, background);
            list.AddCircle(center, port - std::max(1.0f, 1.5f * m_scale), style.text);
        };
        if (type.input) {
            drawPort(GetInputPoint(index));
        }
        for (int output = 0; output < static_cast<int>(type.outputs.size()); ++output) {
            drawPort(GetOutputPoint(index, output));
        }
    }
}
