#include "Panels/SceneEditor.hpp"

#include "Document/SceneDocument.hpp"
#include "Document/UndoHistory.hpp"
#include "Panels/AssetPicker.hpp"
#include "Panels/FontList.hpp"
#include "Panels/MaterialLibrary.hpp"
#include "Panels/MaterialPanel.hpp"
#include "Panels/ModelMaterials.hpp"
#include "Panels/Mounts.hpp"
#include "Search.hpp"

#include <Flux/Assets/Model.hpp>
#include <Flux/Core/Engine.hpp>
#include <Flux/Core/Log.hpp>
#include <Flux/Core/Project.hpp>
#include <Flux/Platform/Dialogs.hpp>
#include <Flux/Platform/Filesystem.hpp>
#include <Flux/Platform/Input.hpp>
#include <Flux/Platform/Window.hpp>
#include <Flux/Scene/ComponentRegistry.hpp>
#include <Flux/Scene/Components/Character.hpp>
#include <Flux/Scene/Components/Render.hpp>
#include <Flux/Scene/Components/Sky.hpp>
#include <Flux/Scene/Orbits.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/Scene/SceneSerializer.hpp>
#include <Flux/UI/Context.hpp>
#include <Flux/UI/DrawList.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace FluxEditor {
    using namespace Flux;

    namespace {
        constexpr float DegreesPerRadian = 180.0f / std::numbers::pi_v<float>;
        constexpr float DragThreshold = 4.0f; // pixels avant qu'une ligne tenue devienne un glisser-déposer

        // ancestor est entity ou l'un de ses ancêtres.
        bool IsSelfOrAncestor(const Scene& scene, Entity ancestor, Entity entity) {
            for (; entity != NullEntity; entity = scene.GetParent(entity)) {
                if (entity == ancestor) {
                    return true;
                }
            }
            return false;
        }

        bool IsPlayer(const Scene& scene, Entity entity) {
            const auto* character = scene.TryGet<CharacterComponent>(entity);
            return character && character->player;
        }

        std::string DisplayName(const Scene& scene, Entity entity) {
            const std::string& name = scene.Get<NameComponent>(entity).name;
            return name.empty() ? "(sans nom)" : name;
        }

        constexpr std::string_view SceneExtension = ".scene.json";

        // Groupes de l'onglet Scènes, dans l'ordre d'affichage : le premier composant trouvé donne le type d'une
        // racine (un Chasseur est un vaisseau avant d'être un modèle 3D, un personnage aussi).
        struct Category
        {
            std::string_view key; // du composant (ComponentInfo::key)
            std::string_view title;
            UI::Icon icon;
        };
        constexpr Category Categories[] = {
            {"ship", "Vaisseaux", UI::Icon::Ship},
            {"character", "Personnages", UI::Icon::Character},
            {"model", "Modèles 3D", UI::Icon::Model},
            {"meshRenderer", "Cubes", UI::Icon::Cube},
            {"light", "Lumières", UI::Icon::Light},
            {"sound", "Sons", UI::Icon::Sound},
            {"sky", "Ciel", UI::Icon::Sky},
            {"world", "Monde", UI::Icon::Planet},
            {"sun", "Soleil", UI::Icon::Light},
            {"planet", "Planètes", UI::Icon::Planet},
            {"interior", "Volumes intérieurs", UI::Icon::Collider},
            {"collider", "Collisions", UI::Icon::Collider},
            {"seat", "Sièges", UI::Icon::Seat},
            {"dock", "Quais", UI::Icon::Ship},
            {"missionGiver", "Donneurs de missions", UI::Icon::Character},
            {"interface", "Interfaces", UI::Icon::Window},
            {"screenText", "Textes à l'écran", UI::Icon::Text},
            {"screenImage", "Images à l'écran", UI::Icon::Image},
            {"sceneChange", "Changements de scène", UI::Icon::SceneChange},
        };
        constexpr std::string_view EmptyTitle = "Objets vides";

        // Pictogramme d'un composant (titre de sa section dans l'inspecteur, menu « Ajouter un composant »).
        UI::Icon ComponentIcon(std::string_view key) {
            for (const Category& category : Categories) {
                if (category.key == key) {
                    return category.icon;
                }
            }
            if (key == "animator") {
                return UI::Icon::Character;
            }
            if (key == "transform") {
                return UI::Icon::None;
            }
            if (key == "clouds") {
                return UI::Icon::Cloud;
            }
            if (key == "vegetation") {
                return UI::Icon::Biome;
            }
            if (key == "orbit") {
                return UI::Icon::Orbit;
            }
            // Modificateurs du relief, sur l'entité de la planète : chacun le sien (sinon trois onglets pareils).
            if (key == "craters") {
                return UI::Icon::Crater;
            }
            if (key == "erosion") {
                return UI::Icon::Erosion;
            }
            if (key == "erosionTest") {
                return UI::Icon::Experiment;
            }
            return UI::Icon::Component;
        }

        const std::string ObjectTabLabel = "Objet";

        // Pictogramme d'un onglet de l'inspecteur : « Objet » (info nullptr), un groupe de champs ou un composant.
        UI::Icon TabIcon(const ComponentInfo* info, int group) {
            if (!info) {
                return UI::Icon::Inspector;
            }
            if (group >= 0 && info->key == "planet") {
                constexpr std::pair<std::string_view, UI::Icon> PlanetGroups[] = {
                    {"relief", UI::Icon::Mountain}, {"ground", UI::Icon::Ground}, {"climate", UI::Icon::Thermometer},
                    {"ocean", UI::Icon::Wave},      {"atmosphere", UI::Icon::Atmosphere},
                };
                for (const auto& [key, icon] : PlanetGroups) {
                    if (info->groups[group].key == key) {
                        return icon;
                    }
                }
            }
            return ComponentIcon(info->key);
        }

        // Groupe d'une racine (et icône de toute entité) : sa catégorie ; sinon le nom de son premier composant (ceux
        // du jeu) ; sinon « Objets vides ». rank ordonne les groupes : catégories, composants du jeu, objets vides.
        // Objet Monde (gravité, air) : réglé par la fenêtre Monde, pas montré dans la scène. Un objet qui porte aussi
        // des enfants reste visible, pour qu'on les retrouve.
        bool IsWorldSettings(const Scene& scene, Entity entity) {
            if (!scene.TryGet<WorldComponent>(entity)) {
                return false;
            }
            bool children = false;
            scene.ForEachChild(entity, [&](Entity) { children = true; });
            return !children;
        }

        struct Kind
        {
            int rank;
            std::string title;
            UI::Icon icon;
        };
        Kind KindOf(const Scene& scene, const ComponentRegistry& components, Entity entity) {
            for (int i = 0; i < static_cast<int>(std::size(Categories)); ++i) {
                const ComponentInfo* info = components.Find(Categories[i].key);
                if (info && info->get(scene.GetRegistry(), entity)) {
                    return {i, std::string(Categories[i].title), Categories[i].icon};
                }
            }
            for (std::size_t i = 0; i < components.GetCount(); ++i) {
                const ComponentInfo& info = components.Get(i);
                if (info.removable && info.get(scene.GetRegistry(), entity)) {
                    return {static_cast<int>(std::size(Categories)), info.label, UI::Icon::Component};
                }
            }
            return {static_cast<int>(std::size(Categories)) + 1, std::string(EmptyTitle), UI::Icon::Empty};
        }

        // Genre de l'objet en tête de l'inspecteur, au singulier : le nom du composant qui le range dans son groupe.
        std::string KindLabel(const ComponentRegistry& components, const Kind& kind) {
            if (kind.rank < static_cast<int>(std::size(Categories))) {
                if (const ComponentInfo* info = components.Find(Categories[kind.rank].key)) {
                    return info->label;
                }
            }
            return kind.rank == static_cast<int>(std::size(Categories)) + 1 ? std::string("Objet vide") : kind.title;
        }

        // Champ montré dans l'onglet d'un groupe (-1 : tout le composant) ; un champ hors groupe d'un composant qui en
        // a va dans le premier onglet.
        bool InGroup(const FieldInfo& field, int group) {
            return group < 0 || field.group == group || (field.group < 0 && group == 0);
        }

        // Nom affiché d'une scène : son fichier sans « .scene.json ».
        std::string SceneName(const std::filesystem::path& path) {
            std::string name = Platform::ToUtf8(path.filename());
            if (name.ends_with(SceneExtension)) {
                name.resize(name.size() - SceneExtension.size());
            }
            return name;
        }
    }

    void SceneEditor::Update(Engine& engine, UndoHistory& history, SceneDocument& document) {
        Scene& scene = engine.GetScene();
        // Mode Jouer : la scène du jeu est jetée à l'arrêt, la modifier ne servirait qu'à perdre des changements.
        // On peut toujours sélectionner et regarder les valeurs.
        m_readOnly = engine.GetGameState() != GameState::Stopped;
        // Suppr : l'entité sélectionnée, sauf pendant une saisie (la touche efface alors du texte).
        if (engine.GetWindow().GetInput().WasKeyPressed(Key::Delete) && !engine.GetUi().WantsKeyboard()) {
            RequestDelete();
        }
        Entity selected = m_selection ? scene.FindById(m_selection) : NullEntity;
        DrawScenes(engine, scene, document);
        DrawInspector(engine, scene, selected);
        ApplyAction(engine, scene, selected, history);
        // En dernier : ouvrir le prefab remplace la scène.
        if (!m_openPrefab.empty()) {
            if (const Project* project = engine.GetProject()) {
                document.OpenFile(engine, project->assetsDirectory / Platform::PathFromUtf8(m_openPrefab));
            }
            m_openPrefab.clear();
        }
    }

    void SceneEditor::Select(Scene& scene, Entity entity) {
        m_selection = entity == NullEntity ? Uuid{} : scene.GetId(entity);
        Entity root = entity;
        for (Entity parent = entity == NullEntity ? NullEntity : scene.GetParent(entity); parent != NullEntity;
             parent = scene.GetParent(parent)) {
            m_reveal.insert(scene.GetId(parent));
            root = parent;
        }
        m_revealRoot = root == NullEntity ? Uuid{} : scene.GetId(root);
    }

    void SceneEditor::DrawScenes(Engine& engine, Scene& scene, SceneDocument& document) {
        UI::Context& ui = engine.GetUi();
        const float screenHeight = static_cast<float>(engine.GetWindow().GetSize().y);
        // Position sans ancrage (l'éditeur l'ancre à gauche, en onglet avec « Placer ») : jusqu'en bas.
        const float top = 350.0f + ui.GetMenuBarHeight();
        ui.SetNextPanelIcon(UI::Icon::Scene);
        if (ui.BeginPanel("Scènes", {8.0f, top}, 300.0f, std::max(160.0f, screenHeight - top - 8.0f))) {
            // Les objets se créent dans l'onglet « Placer ».
            if (m_readOnly) {
                ui.TextDisabled("Mode Jouer : scène non modifiable.");
                ui.Separator();
            }
            const Input& input = engine.GetWindow().GetInput();
            m_mouse = input.GetMousePosition();
            m_hierarchyDrag.target = {};

            // Les fichiers de scène sont dans Contenu et s'ouvrent en onglets au-dessus de la vue : ici, l'arbre seul.
            // En haut, la recherche par nom et le filtre par type.
            const UI::Style& style = ui.GetStyle();
            const float filterWidth = std::round(style.fontSize * 0.9f) + 2.0f * style.framePadding.x;
            ui.SearchField("recherche", m_search, "Rechercher un objet...",
                           std::max(60.0f, ui.GetAvailableWidth() - filterWidth - style.itemSpacing));
            ui.SameLine();
            if (ui.Button("##type", UI::Icon::Filter)) {
                ui.OpenPopupMenu("types");
            }
            ui.SetItemTooltip("Filtrer par type");
            DrawTypeMenu(ui, engine, scene);
            if (!m_typeFilter.empty()) {
                ui.TextDisabled("Type : " + m_typeFilter);
            }
            ui.BeginChild("objets", 0.0f, 0.0f);
            if (m_search.empty() && m_typeFilter.empty()) {
                const std::filesystem::path& path = document.GetPath();
                DrawObjects(ui, engine, scene, path.empty() ? std::string("Sans titre") : SceneName(path));
            } else {
                DrawSearchResults(ui, engine, scene);
            }
            ui.EndChild();

            HierarchyDrag& drag = m_hierarchyDrag;
            if (drag.entity) {
                const Math::Vector2f moved = m_mouse - drag.pressMouse;
                drag.dragging |= std::sqrt(moved.x * moved.x + moved.y * moved.y) > DragThreshold;
                if (!input.IsMouseButtonDown(MouseButton::Left)) {
                    if (drag.dragging && drag.target) {
                        m_pendingAction = Action::Move;
                        m_pendingMove = drag;
                    }
                    drag = {};
                }
            }
        }
        ui.EndPanel();
    }

    // Objets de la scène ouverte en arbre, sous un nœud qui porte le nom de la scène : les racines dans l'ordre de la
    // scène (celui de l'affichage de l'interface à l'écran), chacune avec ses enfants.
    void SceneEditor::DrawObjects(UI::Context& ui, Engine& engine, Scene& scene, const std::string& sceneName) {
        bool any = false;
        scene.ForEachRoot([&](Entity root) { any = any || !IsWorldSettings(scene, root); });
        // L'arbre se déplie de lui-même quand il faut montrer une entité (sélectionnée dans la vue 3D).
        if (m_revealRoot) {
            ui.SetNextTreeNodeOpen(true);
            m_revealRoot = {};
        }
        const bool open = ui.TreeNode(sceneName + "###scène", false, !any, true, UI::Icon::Scene).open;
        // Un enfant glissé sur la scène redevient une racine (à la fin).
        HierarchyDrag& drag = m_hierarchyDrag;
        const Entity dragged = drag.dragging ? scene.FindById(drag.entity) : NullEntity;
        if (dragged != NullEntity && scene.GetParent(dragged) != NullEntity && ui.IsMouseOverItem()) {
            drag.target = drag.entity;
            drag.zone = DropZone::Root;
            if (UI::DrawList* list = ui.GetPanelDrawList()) {
                const UI::Rect row = ui.GetItemRect();
                list->AddRectOutline(row.min, row.max, ui.GetStyle().checkMark, 2.0f);
            }
        }
        if (!any) {
            ui.TextDisabled("Scène vide : poser des objets avec l'onglet Placer.");
        }
        if (open) {
            scene.ForEachRoot([&](Entity root) {
                if (!IsWorldSettings(scene, root)) {
                    DrawNode(ui, engine, scene, root);
                }
            });
            ui.TreePop();
        }
    }

    // Types présents dans la scène (ceux des groupes d'avant : Vaisseaux, Lumières...) ; en choisir un ne montre que ses
    // objets, en liste.
    void SceneEditor::DrawTypeMenu(UI::Context& ui, Engine& engine, Scene& scene) {
        if (!ui.BeginPopupMenu("types")) {
            return;
        }
        if (ui.MenuItem("Tous les objets", {}, true, UI::Icon::Scene)) {
            m_typeFilter.clear();
        }
        ui.Separator();
        std::map<std::pair<int, std::string>, UI::Icon> kinds;
        const auto visit = [&](const auto& self, Entity entity) -> void {
            if (!IsWorldSettings(scene, entity)) {
                Kind kind = KindOf(scene, engine.GetComponents(), entity);
                kinds.try_emplace({kind.rank, std::move(kind.title)}, kind.icon);
            }
            scene.ForEachChild(entity, [&](Entity child) { self(self, child); });
        };
        scene.ForEachRoot([&](Entity root) { visit(visit, root); });
        for (const auto& [key, icon] : kinds) {
            if (ui.MenuItem(key.second, {}, true, icon)) {
                m_typeFilter = key.second;
            }
        }
        ui.EndMenu();
    }

    // Objets dont le nom contient la recherche (et du type choisi), de toute la hiérarchie, dans l'ordre de l'arbre ;
    // chacun suivi du chemin de ses parents. Clic : sélectionner ; double-clic : le montrer dans l'arbre (la recherche
    // et le filtre s'effacent).
    void SceneEditor::DrawSearchResults(UI::Context& ui, Engine& engine, Scene& scene) {
        const SearchQuery query(m_search);
        const ComponentRegistry& components = engine.GetComponents();
        Entity reveal = NullEntity;
        bool any = false;
        const auto visit = [&](const auto& self, Entity entity, const std::string& path) -> void {
            const std::string name = DisplayName(scene, entity);
            const Kind kind = KindOf(scene, components, entity);
            if (query.Matches(name) && (m_typeFilter.empty() || kind.title == m_typeFilter) && !IsWorldSettings(scene, entity)) {
                any = true;
                const Uuid id = scene.GetId(entity);
                ui.PushId(id.value);
                const std::string label = path.empty() ? name : name + "   (" + path + ")";
                const UI::Context::TreeNodeResult node = ui.TreeNode(label, id == m_selection, true, false, kind.icon);
                if (node.clicked) {
                    m_selection = id;
                }
                if (node.doubleClicked) {
                    reveal = entity;
                }
                ui.SetItemTooltip("Double-clic : montrer dans la scène");
                ui.PopId();
            }
            const std::string childPath = path.empty() ? name : path + " / " + name;
            scene.ForEachChild(entity, [&](Entity child) { self(self, child, childPath); });
        };
        scene.ForEachRoot([&](Entity root) { visit(visit, root, {}); });
        if (!any) {
            ui.TextDisabled(m_search.empty() ? "Aucun objet de ce type." : "Aucun objet ne s'appelle ainsi.");
        }
        if (reveal != NullEntity) {
            m_search.clear();
            m_typeFilter.clear();
            Select(scene, reveal);
        }
    }

    void SceneEditor::DrawNode(UI::Context& ui, Engine& engine, Scene& scene, Entity entity) {
        const Uuid id = scene.GetId(entity);
        bool leaf = true;
        scene.ForEachChild(entity, [&](Entity) { leaf = false; });

        if (const auto reveal = m_reveal.find(id); reveal != m_reveal.end()) {
            ui.SetNextTreeNodeOpen(true);
            m_reveal.erase(reveal);
        }
        // Portée d'identifiant par entité : plusieurs « Cube » ne se confondent pas, et l'état déplié suit l'entité.
        ui.PushId(id.value);
        // Au bout de la ligne : l'œil des objets qu'on peut cacher (modèle, décalque ; champ « Visible » enregistré),
        // la marque d'un exemplaire de prefab.
        auto* model = scene.TryGet<ModelComponent>(entity);
        auto* decal = scene.TryGet<DecalComponent>(entity);
        const bool visible = (model && model->visible) || (decal && decal->visible);
        const UI::Icon badge = scene.TryGet<PrefabInstanceComponent>(entity) ? UI::Icon::Prefab : UI::Icon::None;
        ui.SetNextTreeNodeExtras(model || decal ? (visible ? UI::Icon::Eye : UI::Icon::EyeOff) : UI::Icon::None, !visible,
                                 badge);
        const UI::Context::TreeNodeResult node = ui.TreeNode(DisplayName(scene, entity), id == m_selection, leaf, false,
                                                             KindOf(scene, engine.GetComponents(), entity).icon);
        if (node.clicked) {
            m_selection = id;
        }
        if (node.buttonClicked && !m_readOnly) {
            if (model) {
                model->visible = !visible;
            }
            if (decal) {
                decal->visible = !visible;
            }
            m_modified = true;
        }
        if (badge != UI::Icon::None) {
            ui.SetItemTooltip("Exemplaire de prefab");
        }
        HierarchyDrag& drag = m_hierarchyDrag;
        if (ui.IsItemActive() && !drag.entity && !m_readOnly) {
            drag = {};
            drag.entity = id;
            drag.pressMouse = m_mouse;
        }
        // Ligne survolée pendant un glissement : haut de la ligne, devant elle ; bas, derrière ; milieu, dedans.
        // Pas sur l'entité glissée ni ses descendants (une entité ne peut pas devenir son propre enfant).
        const Entity dragged = drag.dragging ? scene.FindById(drag.entity) : NullEntity;
        if (dragged != NullEntity && ui.IsMouseOverItem() && !IsSelfOrAncestor(scene, dragged, entity)) {
            const UI::Rect row = ui.GetItemRect();
            const float quarter = (row.max.y - row.min.y) * 0.25f;
            drag.target = id;
            drag.zone = m_mouse.y < row.min.y + quarter   ? DropZone::Before
                      : m_mouse.y >= row.max.y - quarter ? DropZone::After
                                                          : DropZone::Inside;
            if (UI::DrawList* list = ui.GetPanelDrawList()) {
                const Math::LinearColor color = ui.GetStyle().checkMark;
                if (drag.zone == DropZone::Inside) {
                    list->AddRectOutline(row.min, row.max, color, 2.0f);
                } else {
                    const float y = drag.zone == DropZone::Before ? row.min.y : row.max.y;
                    list->AddRect({row.min.x, y - 1.0f}, {row.max.x, y + 1.0f}, color);
                }
            }
        }
        if (node.open) {
            scene.ForEachChild(entity, [&](Entity child) { DrawNode(ui, engine, scene, child); });
            ui.TreePop();
        }
        ui.PopId();
    }

    void SceneEditor::DrawInspector(Engine& engine, Scene& scene, Entity selected) {
        UI::Context& ui = engine.GetUi();
        const Math::Vector2f screen{static_cast<float>(engine.GetWindow().GetSize().x),
                                    static_cast<float>(engine.GetWindow().GetSize().y)};
        // Position sans ancrage (l'éditeur l'ancre à droite) : à droite de la vue. Hauteur fixe : la colonne
        // d'onglets et les réglages vont jusqu'en bas, chacun avec son défilement.
        m_codeComponent.clear();
        ui.SetNextPanelIcon(UI::Icon::Inspector);
        if (ui.BeginPanel("Inspecteur", {std::max(316.0f, screen.x - 752.0f), 8.0f}, 368.0f, std::max(300.0f, screen.y - 16.0f))) {
            m_overrides = {};
            if (selected == NullEntity) {
                ui.TextDisabled("Aucune entité sélectionnée.\nCliquer sur une entité dans l'onglet Scènes.");
            } else {
                // Pièce d'un exemplaire de prefab : ce qui diffère du prefab, relu à chaque image (le texte du prefab
                // est gardé en mémoire tant que son fichier ne change pas). Pas en jeu : rien ne s'y modifie.
                if (!m_readOnly) {
                    m_overrides = SceneSerializer::GetPrefabOverrides(scene, engine.GetComponents(), selected,
                                                                      engine.GetPrefabReader());
                    // La place de l'exemplaire est la sienne, pas une modification du prefab.
                    if (scene.TryGet<PrefabInstanceComponent>(selected)) {
                        std::erase(m_overrides.fields, std::pair<std::string, std::string>{"transform", "position"});
                    }
                }
                const Uuid id = scene.GetId(selected);
                if (m_anglesFor != id) {
                    m_angles.clear();
                    m_anglesFor = id;
                }

                // En-tête : ce qu'est l'objet, puis le filtre des réglages (sur tous ses composants à la fois).
                const ComponentRegistry& registry = engine.GetComponents();
                const Kind kind = KindOf(scene, registry, selected);
                ui.TitleLine(DisplayName(scene, selected), kind.icon, KindLabel(registry, kind));
                ui.SearchField("filtre", m_filter, "Filtrer les réglages");

                // Composants enregistrés (moteur puis jeu) : un onglet chacun, ou un par groupe de champs ; ceux
                // qu'on ne peut pas retirer (la transformation) vont dans l'onglet « Objet ».
                const ComponentRegistry& components = engine.GetComponents();
                m_inspected = selected;
                m_present.clear();
                m_missing.clear();
                m_tabs.clear();
                m_tabs.push_back({});
                std::size_t shown = 0;
                for (std::size_t i = 0; i < components.GetCount(); ++i) {
                    const ComponentInfo& info = components.Get(i);
                    void* component = info.get(scene.GetRegistry(), selected);
                    if (!component) {
                        if (info.removable) {
                            m_missing.push_back(&info);
                        }
                        continue;
                    }
                    m_present.push_back(&info);
                    if (!info.removable) {
                        continue;
                    }
                    const int groups = static_cast<int>(info.groups.size());
                    for (int group = groups > 0 ? 0 : -1; group < groups; ++group) {
                        if (info.key == m_tabComponent && (group < 0 ? m_tabGroup.empty() : info.groups[group].key == m_tabGroup)) {
                            shown = m_tabs.size();
                        }
                        m_tabs.push_back({&info, component, group});
                    }
                }

                // Bouton « Code » : l'onglet affiché, ou sur l'onglet Objet le premier composant de l'objet.
                if (m_tabs[shown].info) {
                    m_codeComponent = m_tabs[shown].info->key;
                } else if (m_tabs.size() > 1) {
                    m_codeComponent = m_tabs[1].info->key;
                }

                if (!m_filter.empty()) {
                    DrawFilteredFields(engine, scene, selected);
                    ui.EndPanel();
                    return;
                }

                // Colonne d'onglets, hors de la portée de l'entité : les réglages de chaque onglet gardent leur
                // défilement d'une entité à l'autre.
                ui.BeginChild("onglets", ui.GetIconTabWidth(), 0.0f);
                for (std::size_t i = 0; i < m_tabs.size(); ++i) {
                    const InspectorTab& tab = m_tabs[i];
                    ui.PushId(static_cast<std::uint64_t>(i));
                    const std::string& label = !tab.info ? ObjectTabLabel
                                             : tab.group < 0 ? tab.info->label
                                                             : tab.info->groups[tab.group].label;
                    if (ui.IconTab(label, TabIcon(tab.info, tab.group), i == shown)) {
                        shown = i;
                        m_tabComponent = tab.info ? tab.info->key : std::string();
                        m_tabGroup = tab.info && tab.group >= 0 ? tab.info->groups[tab.group].key : std::string();
                    }
                    ui.PopId();
                }
                if (!m_missing.empty() && !m_readOnly) {
                    // La liste des composants qui manquent dans un menu, au bout de la colonne.
                    if (ui.IconTab("Ajouter un composant", UI::Icon::Plus, false)) {
                        ui.OpenPopupMenu("ajouter");
                    }
                    if (ui.BeginPopupMenu("ajouter")) {
                        for (const ComponentInfo* info : m_missing) {
                            const auto blocker = std::ranges::find_if(m_present, [&](const ComponentInfo* other) {
                                return info->Excludes(*other);
                            });
                            if (blocker != m_present.end()) {
                                ui.MenuItem(info->label + " (pas avec « " + (*blocker)->label + " »)##" + info->key, {}, false,
                                            ComponentIcon(info->key));
                            } else if (ui.MenuItem(info->label + "##" + info->key, {}, true, ComponentIcon(info->key))) {
                                m_pendingAction = Action::AddComponent;
                                m_pendingComponent = info->key;
                            }
                        }
                        ui.EndMenu();
                    }
                }
                ui.EndChild();

                const InspectorTab& tab = m_tabs[shown];
                ui.SameLine();
                ui.PushId(tab.info ? tab.info->key : std::string_view("objet"));
                ui.PushId(static_cast<std::uint64_t>(tab.group + 1));
                ui.BeginChild("réglages", 0.0f, 0.0f, false);
                ui.PushId(id.value); // un champ en cours de saisie ne passe pas d'une entité à l'autre
                const bool wasPlayer = IsPlayer(scene, selected);
                if (tab.info) {
                    DrawComponent(engine, *tab.info, tab.component, tab.group);
                    if (tab.info->key == "model" && tab.group <= 0) {
                        DrawModelMaterials(engine, scene, selected);
                        DrawModelMorphs(engine, scene, selected);
                    }
                } else {
                    DrawObjectTab(engine, scene, selected);
                }
                // Un seul personnage dirigé par le joueur : cocher la case sur celui-ci la décoche sur les autres.
                if (!wasPlayer && IsPlayer(scene, selected) && !m_readOnly) {
                    m_pendingAction = Action::ClaimPlayer;
                }
                ui.PopId();
                ui.EndChild();
                ui.PopId();
                ui.PopId();
            }
        }
        ui.EndPanel();
    }

    void SceneEditor::DrawFilteredFields(Engine& engine, Scene& scene, Entity selected) {
        UI::Context& ui = engine.GetUi();
        const SearchQuery filter(m_filter);
        ui.BeginChild("filtrés", 0.0f, 0.0f, false);
        ui.PushId(scene.GetId(selected).value);
        bool any = false;
        for (const ComponentInfo* info : m_present) {
            const bool matches = filter.Matches(info->label)
                              || std::ranges::any_of(info->fields, [&](const FieldInfo& field) {
                                     return !field.options.hidden && filter.Matches(field.label);
                                 });
            if (matches) {
                any = true;
                DrawComponent(engine, *info, info->get(scene.GetRegistry(), selected), -1, &filter);
            }
        }
        if (!any) {
            ui.TextDisabled("Aucun réglage ne correspond.");
        }
        ui.PopId();
        ui.EndChild();
    }

    void SceneEditor::DrawObjectTab(Engine& engine, Scene& scene, Entity selected) {
        UI::Context& ui = engine.GetUi();
        const Uuid id = scene.GetId(selected);
        ui.BeginDisabled(m_readOnly);
        m_modified |= ui.InputText(m_overrides.name ? "» Nom###nom" : "Nom###nom", scene.Get<NameComponent>(selected).name);
        ui.LabelText("Identifiant", id.ToString());
        const Entity parent = scene.GetParent(selected);
        ui.LabelText("Parent", parent == NullEntity ? "(racine)" : DisplayName(scene, parent));
        if (parent == NullEntity) {
            // Seules les racines ont un secteur ; secteur 0 = pas de composant (fichier plus lisible).
            const auto* sectorComponent = scene.TryGet<SectorComponent>(selected);
            Math::Vector3i64 sector = sectorComponent ? sectorComponent->sector : Math::Vector3i64{};
            if (ui.DragInt3("Secteur", sector)) {
                m_modified = true;
                if (sector == Math::Vector3i64{}) {
                    scene.Remove<SectorComponent>(selected);
                } else {
                    scene.Add<SectorComponent>(selected, sector);
                }
            }
        }
        ui.EndDisabled();
        DrawPrefab(engine, scene, selected);

        for (const ComponentInfo* info : m_present) {
            if (!info->removable) {
                DrawComponent(engine, *info, info->get(scene.GetRegistry(), selected));
            }
        }
        // Mélange venu d'une ancienne scène (l'inspecteur ne le permet plus) : dire lequel est ignoré.
        for (const ComponentInfo* info : m_present) {
            for (const ComponentInfo* other : m_present) {
                if (info < other && info->Excludes(*other)) {
                    ui.Separator();
                    ui.TextDisabled("« " + info->label + " » et « " + other->label + " » ne vont pas ensemble :\n"
                                    "en retirer un (la physique en ignore un).");
                }
            }
        }
        if (const auto* unknown = scene.TryGet<UnknownComponentsComponent>(selected)) {
            ui.Separator();
            for (const auto& [key, text] : unknown->components) {
                ui.TextDisabled("« " + key + " » : type inconnu, conservé tel quel");
            }
            for (const auto& [key, text] : unknown->fields) {
                ui.TextDisabled("« " + key + " » : champs inconnus de ce moteur, conservés tels quels");
            }
        }
    }

    void SceneEditor::DrawPrefab(Engine& engine, Scene& scene, Entity selected) {
        UI::Context& ui = engine.GetUi();
        const ComponentRegistry& components = engine.GetComponents();
        const auto* link = scene.TryGet<PrefabLinkComponent>(selected);
        if (const auto* instance = scene.TryGet<PrefabInstanceComponent>(selected)) {
            ui.LabelText("Prefab", instance->prefab);
            if (scene.TryGet<MissingPrefabComponent>(selected)) {
                ui.TextDisabled("Prefab introuvable : gardé vide, réglages conservés."); // revient en rouvrant la scène
            } else if (!m_readOnly && !m_overrides.known) {
                ui.TextDisabled("Prefab illisible : les pièces gardent leurs réglages.");
            }
            if (ui.Button("Ouvrir le prefab")) {
                m_openPrefab = instance->prefab;
            }
            if (!m_readOnly) {
                ui.SameLine();
                if (ui.Button("Délier")) {
                    m_pendingAction = Action::UnlinkPrefab;
                }
            }
        } else if (link && scene.IsValid(link->instance)) {
            ui.LabelText("Prefab", "pièce de « " + DisplayName(scene, link->instance) + " »");
        } else if (!m_readOnly && engine.GetProject()) {
            // Un prefab ne contient pas encore d'autre prefab : bouton absent si un exemplaire est dessous.
            bool linked = false;
            const std::function<void(Entity)> check = [&](Entity entity) {
                linked = linked || scene.TryGet<PrefabInstanceComponent>(entity) || scene.TryGet<PrefabLinkComponent>(entity);
                scene.ForEachChild(entity, check);
            };
            check(selected);
            if (!linked && ui.Button("Créer un prefab", UI::Icon::Prefab, true)) {
                m_pendingAction = Action::CreatePrefab;
            }
        }
        // Composants du prefab retirés de cette pièce.
        for (const std::string& key : m_overrides.removed) {
            const ComponentInfo* info = components.Find(key);
            ui.TextDisabled("« " + (info ? info->label : key) + " » retiré (présent dans le prefab)");
            ui.SameLine();
            ui.PushId(key);
            if (ui.Button("Remettre")) {
                m_pendingAction = Action::RevertComponent;
                m_pendingComponent = key;
            }
            ui.PopId();
        }
    }

    bool SceneEditor::RefuseMemberChange(Engine& engine, const Scene& scene, Entity entity, std::string_view what) {
        const auto* link = scene.TryGet<PrefabLinkComponent>(entity);
        if (!link || link->instance == entity || !scene.IsValid(link->instance)) {
            return false;
        }
        Platform::ShowError(engine.GetWindow(), "Prefab",
                            "« " + DisplayName(scene, entity) + " » est une pièce du prefab « " + DisplayName(scene, link->instance)
                                + " » : on ne peut pas la " + std::string(what)
                                + " seule.\n\nModifier le prefab (« Ouvrir le prefab » sur sa racine), ou délier "
                                  "l'exemplaire pour en faire des objets ordinaires.");
        return true;
    }

    void SceneEditor::DrawComponent(Engine& engine, const ComponentInfo& info, void* component, int group,
                                    const SearchQuery* filter) {
        UI::Context& ui = engine.GetUi();
        ui.PushId(info.key); // deux composants peuvent avoir des champs de même libellé
        // Pièce de prefab : section marquée si elle diffère du prefab (identifiant fixe : elle reste dépliée).
        const bool added = std::ranges::contains(m_overrides.added, info.key);
        const bool changed = std::ranges::any_of(m_overrides.fields, [&](const auto& field) { return field.first == info.key; });
        // Onglet d'un groupe : « Planète · Relief » ; le menu porte sur les champs de l'onglet (valeurs par défaut,
        // copier, coller), « Revenir au prefab » et « Retirer » sur tout le composant.
        const std::string title = group < 0 ? info.label : info.label + " · " + info.groups[group].label;
        const std::string header = title + (added ? " (ajouté)" : changed ? " (modifié)" : "") + "###en-tête";
        // Nom du composant cherché : tous ses champs.
        const bool allFields = !filter || filter->Matches(info.label);
        bool menu = false;
        const bool open = ui.CollapsingHeader(header, true, ComponentIcon(info.key), nullptr, &menu);
        if (menu) {
            ui.OpenPopupMenu("menu"); // avant les champs : le menu s'ouvre sous le titre
        }
        if (open) {
            ui.BeginDisabled(m_readOnly); // l'en-tête reste repliable
            for (const FieldInfo& field : info.fields) {
                if (!field.options.hidden && InGroup(field, group) && (allFields || filter->Matches(field.label))) {
                    m_modified |= DrawField(engine, info, field, field.access(component));
                }
            }
            ui.EndDisabled();
        }
        DrawComponentMenu(engine, info, component, group, changed);
        ui.PopId();
    }

    void SceneEditor::DrawComponentMenu(Engine& engine, const ComponentInfo& info, void* component, int group,
                                        bool changed) {
        UI::Context& ui = engine.GetUi();
        if (!ui.BeginPopupMenu("menu")) {
            return;
        }
        const auto inTab = [group](const FieldInfo& field) { return InGroup(field, group); };
        if (ui.MenuItem("Valeurs par défaut", {}, !m_readOnly, UI::Icon::Reset)) {
            const std::shared_ptr<void> defaults = info.create();
            m_modified |= SceneSerializer::LoadComponent(info, component, SceneSerializer::SaveComponent(info, defaults.get(), inTab))
                              .has_value();
        }
        if (ui.MenuItem("Copier les valeurs", {}, true, UI::Icon::Copy)) {
            m_copied = SceneSerializer::SaveComponent(info, component, inTab);
            m_copiedKey = info.key;
        }
        // Collées sur un composant du même type seulement (même onglet ou non : les champs copiés).
        if (ui.MenuItem("Coller les valeurs", {}, !m_readOnly && m_copiedKey == info.key, UI::Icon::Paste)) {
            m_modified |= SceneSerializer::LoadComponent(info, component, m_copied).has_value();
        }
        if (changed && ui.MenuItem("Revenir au prefab", {}, !m_readOnly, UI::Icon::Prefab)) {
            m_pendingAction = Action::RevertComponent;
            m_pendingComponent = info.key;
        }
        if (info.removable) {
            ui.Separator();
            if (ui.MenuItem("Retirer le composant", {}, !m_readOnly, UI::Icon::Trash)) {
                m_pendingAction = Action::RemoveComponent;
                m_pendingComponent = info.key;
            }
        }
        ui.EndMenu();
    }

    bool SceneEditor::DrawFields(Engine& engine, const ComponentInfo& info, void* component) {
        // Pas l'entité inspectée : rien à marquer comme différent d'un prefab.
        SceneSerializer::PrefabOverrides overrides = std::exchange(m_overrides, {});
        engine.GetUi().PushId(info.key);
        bool changed = false;
        for (const FieldInfo& field : info.fields) {
            if (!field.options.hidden) {
                changed |= DrawField(engine, info, field, field.access(component));
            }
        }
        engine.GetUi().PopId();
        m_overrides = std::move(overrides);
        return changed;
    }

    bool SceneEditor::DrawField(Engine& engine, const ComponentInfo& info, const FieldInfo& field, void* value) {
        UI::Context& ui = engine.GetUi();
        const FieldOptions& o = field.options;
        // « » » devant un champ qui diffère du prefab ; identifié par sa clé seule, il ne change pas de widget en
        // devenant modifié au milieu d'un glissement.
        const bool overridden = std::ranges::contains(m_overrides.fields, std::pair<std::string, std::string>{info.key, field.key});
        const std::string label = (overridden ? "» " : "") + field.label + "###" + field.key;
        if (!o.unit.empty()) {
            ui.SetNextUnit(o.unit);
        }
        switch (field.type) {
            case FieldType::Bool:
                return ui.Checkbox(label, *static_cast<bool*>(value));
            case FieldType::Int:
                return ui.DragInt(label, *static_cast<std::int32_t*>(value), static_cast<float>(o.speed), o.min, o.max);
            case FieldType::Float:
                return ui.DragFloat(label, *static_cast<float*>(value), static_cast<float>(o.speed), o.min, o.max, o.decimals);
            case FieldType::Double:
                return ui.DragDouble(label, *static_cast<double*>(value), o.speed, o.min, o.max, o.decimals);
            case FieldType::Vector3f:
                return ui.DragFloat3(label, *static_cast<Math::Vector3f*>(value), static_cast<float>(o.speed), o.min, o.max,
                                     o.decimals);
            case FieldType::Vector3d:
                return ui.DragDouble3(label, *static_cast<Math::Vector3d*>(value), o.speed, o.min, o.max, o.decimals);
            case FieldType::Quaternion: {
                auto& rotation = *static_cast<Math::Quaternionf*>(value);
                auto [cached, created] = m_angles.try_emplace(info.key + '/' + field.key);
                Angles& angles = cached->second;
                if (created || !(rotation == angles.source)) {
                    const Math::Vector3f radians = Math::ToYawPitchRoll(rotation);
                    // Affichés par axe : x = tangage, y = lacet, z = roulis.
                    angles.degrees = Math::Vector3f{radians.y, radians.x, radians.z} * DegreesPerRadian;
                }
                ui.SetNextUnit("°");
                const bool changed = ui.DragFloat3(label, angles.degrees, 0.5f, UI::Context::NoMin, UI::Context::NoMax, 1);
                if (changed) {
                    const Math::Vector3f radians = angles.degrees * (1.0f / DegreesPerRadian);
                    rotation = Math::Normalize(Math::Quaternionf::FromYawPitchRoll(radians.y, radians.x, radians.z));
                }
                angles.source = rotation;
                return changed;
            }
            case FieldType::Color:
                return field.options.alpha ? ui.ColorEdit4(label, *static_cast<Math::LinearColor*>(value))
                                           : ui.ColorEdit3(label, *static_cast<Math::LinearColor*>(value));
            case FieldType::String: {
                auto& text = *static_cast<std::string*>(value);
                if (field.asset == AssetType::Animation) {
                    return DrawAnimationChoice(engine, label, text);
                }
                if (field.asset == AssetType::Font) {
                    return FontChoice(engine, label, text);
                }
                if (field.asset == AssetType::None) {
                    return ui.InputText(label, text);
                }
                bool browse = false;
                bool changed = ui.InputTextBrowse(label, text, browse);
                if (browse) {
                    // Boîte de dialogue modale : la frame attend le choix.
                    if (std::optional<std::string> chosen = ChooseAsset(engine, field.asset, text); chosen && *chosen != text) {
                        text = std::move(*chosen);
                        changed = true;
                    }
                }
                return changed;
            }
            case FieldType::Enum: {
                std::vector<std::string_view> names;
                int index = -1;
                const std::int64_t current = field.getEnum(value);
                for (const EnumOption& option : field.enumOptions) {
                    if (option.value == current) {
                        index = static_cast<int>(names.size());
                    }
                    names.push_back(option.label);
                }
                if (!ui.Choice(label, index, names)) {
                    return false;
                }
                field.setEnum(value, field.enumOptions[static_cast<std::size_t>(index)].value);
                return true;
            }
            case FieldType::EntityRef:
            case FieldType::Byte: break; // état du jeu, jamais dans ComponentInfo::fields
        }
        return false;
    }

    // Liste des animations du modèle de l'entité : on ne tape plus un nom qui n'existe pas. En tête, « (par défaut) »
    // (champ vide : 1re animation, marche figée au repos, marche accélérée en courant) ; un nom absent du fichier
    // reste affiché, marqué.
    bool SceneEditor::DrawAnimationChoice(Engine& engine, const std::string& label, std::string& text) {
        UI::Context& ui = engine.GetUi();
        const std::vector<std::string> animations = engine.GetAnimationNames(m_inspected);
        if (animations.empty()) {
            ui.LabelText(label, text.empty() ? "(modèle sans animation)" : text + " (modèle sans animation)");
            return false;
        }
        const bool known = text.empty() || std::ranges::contains(animations, text);
        const std::string missing = text + " (introuvable)";
        std::vector<std::string_view> names{"(par défaut)"};
        names.insert(names.end(), animations.begin(), animations.end());
        if (!known) {
            names.push_back(missing);
        }
        int index = 0;
        if (!known) {
            index = static_cast<int>(names.size()) - 1;
        } else if (!text.empty()) {
            index = 1 + static_cast<int>(std::ranges::find(animations, text) - animations.begin());
        }
        if (!ui.Choice(label, index, names) || (!known && index == static_cast<int>(names.size()) - 1)) {
            return false;
        }
        text = index == 0 ? std::string{} : animations[static_cast<std::size_t>(index - 1)];
        return true;
    }

    void SceneEditor::DrawModelMaterials(Engine& engine, Scene& scene, Entity selected) {
        UI::Context& ui = engine.GetUi();
        auto* model = scene.TryGet<ModelComponent>(selected);
        const Project* project = engine.GetProject();
        if (!model || model->model.empty() || !project) {
            return;
        }
        const Uuid id = scene.GetId(selected);
        // Matériau choisi dans la bibliothèque à l'image précédente pour cet objet : posé ici, comme un champ modifié
        // (Ctrl+Z l'annule).
        if (m_objectChoice && m_objectChoice->entity == id && !m_readOnly) {
            MaterialList list = ParseObjectMaterials(model->materials);
            const auto entry = std::ranges::find(list, m_objectChoice->part, &std::pair<std::string, std::string>::first);
            if (entry != list.end()) {
                entry->second = m_objectChoice->file;
            } else {
                list.emplace_back(m_objectChoice->part, m_objectChoice->file);
            }
            model->materials = SerializeObjectMaterials(list);
            m_modified = true;
        }
        m_objectChoice.reset();
        const std::vector<std::string> names = engine.GetMaterialNames(selected);
        if (ui.CollapsingHeader("Matériaux du modèle###matériaux", false, UI::Icon::Image)) {
            if (names.empty()) {
                ui.TextDisabled("Modèle pas encore chargé.");
            } else {
                m_modelMaterials.Draw(engine, project->assetsDirectory / Platform::PathFromUtf8(model->model), names, m_readOnly,
                                      m_materials);
            }
        }
        if (!ui.CollapsingHeader("Matériaux de l'objet###matériaux-objet", !model->materials.empty(), UI::Icon::Image)) {
            return;
        }
        ui.TextDisabled("Pour cet objet seulement, à la place de ceux du modèle (un Manta en cuivre, un autre en "
                        "aluminium). Vide : le matériau du modèle. Chaque combinaison est chargée à part.");
        if (names.empty()) {
            ui.TextDisabled("Modèle pas encore chargé.");
            return;
        }
        MaterialList list = ParseObjectMaterials(model->materials);
        bool changed = false;
        ui.BeginDisabled(m_readOnly);
        for (const std::string& name : names) {
            ui.PushId(name);
            const auto entry = std::ranges::find(list, name, &std::pair<std::string, std::string>::first);
            std::string text = entry != list.end() ? entry->second : std::string();
            bool browse = false;
            bool edited = ui.InputTextBrowse(name, text, browse);
            if (browse) {
                if (std::optional<std::string> chosen = ChooseAsset(engine, AssetType::Material, text)) {
                    text = std::move(*chosen);
                    edited = true;
                }
            }
            ui.SetItemTooltip("Vide : le matériau du modèle (liste du modèle ou Blender)");
            if (edited && text != (entry != list.end() ? entry->second : std::string())) {
                if (text.empty()) {
                    list.erase(entry);
                } else if (entry != list.end()) {
                    entry->second = text;
                } else {
                    list.emplace_back(name, text);
                }
                changed = true;
            }
            if (m_library) {
                ui.SameLine();
                const std::string target = std::format("objet:{}#{}", id.value, name);
                const bool chosen = m_library->IsTarget(target);
                if (ui.Button(chosen ? "Bibliothèque *" : "Bibliothèque")) {
                    m_library->SetTarget(target, std::format("« {} » de cet objet seulement", name),
                                         [this, id, name](Engine&, const std::string& file) {
                                             m_objectChoice = ObjectChoice{id, name, file};
                                         });
                }
                ui.SetItemTooltip("Choisir le matériau de cette partie, pour cet objet, dans la bibliothèque");
            }
            ui.PopId();
        }
        ui.EndDisabled();
        if (changed) {
            model->materials = SerializeObjectMaterials(list);
            m_modified = true;
        }
    }

    void SceneEditor::DrawModelMorphs(Engine& engine, Scene& scene, Entity selected) {
        UI::Context& ui = engine.GetUi();
        auto* model = scene.TryGet<ModelComponent>(selected);
        if (!model || model->model.empty()) {
            return;
        }
        const std::vector<std::string> names = engine.GetMorphNames(selected);
        if (names.empty() || !ui.CollapsingHeader("Formes###formes", !model->morphs.empty(), UI::Icon::Slider)) {
            return;
        }
        ui.TextDisabled(model->followParent ? "Morph targets du modèle. Ceux du parent (mêmes noms) s'appliquent d'abord : "
                                              "un vêtement suit le corps sans réglage."
                                            : "Morph targets du modèle (shape keys de Blender) : 0 sans effet, 1 la forme "
                                              "entière.");
        MorphWeights weights = ParseMorphWeights(model->morphs);
        bool changed = false;
        ui.BeginDisabled(m_readOnly);
        for (const std::string& name : names) {
            ui.PushId(name);
            const auto entry = std::ranges::find(weights, name, &std::pair<std::string, float>::first);
            float weight = entry != weights.end() ? entry->second : 0.0f;
            if (ui.DragFloat(name, weight, 0.005f, -1.0, 2.0, 2)) {
                if (entry != weights.end()) {
                    entry->second = weight;
                } else {
                    weights.emplace_back(name, weight);
                }
                changed = true;
            }
            ui.PopId();
        }
        if (ui.Button("Tout remettre à zéro") && !model->morphs.empty()) {
            weights.clear();
            changed = true;
        }
        ui.EndDisabled();
        if (changed) {
            model->morphs = SerializeMorphWeights(weights);
            m_modified = true;
        }
    }

    void SceneEditor::ApplyAction(Engine& engine, Scene& scene, Entity selected, UndoHistory& history) {
        const Action action = std::exchange(m_pendingAction, Action::None);
        if (action == Action::None || m_readOnly
            || (action != Action::Move && selected == NullEntity)) {
            m_pendingComponent.clear();
            return;
        }
        history.Commit(engine); // un geste en cours (champ encore tenu) est un pas à part, avant celui-ci
        switch (action) {
            case Action::None:
                break;
            case Action::Delete: {
                if (RefuseMemberChange(engine, scene, selected, "supprimer")) {
                    break;
                }
                // Avec ses descendants, et sa place parmi ses frères : annuler la remet exactement où elle était.
                const Uuid id = scene.GetId(selected);
                std::string before = UndoHistory::Capture(engine, id, true);
                scene.DestroyEntity(selected);
                m_selection = {};
                history.Push("Supprimer", id, std::move(before), {});
                break;
            }
            case Action::Move: {
                const Entity entity = scene.FindById(m_pendingMove.entity);
                const Entity target = scene.FindById(m_pendingMove.target);
                const bool toRoot = m_pendingMove.zone == DropZone::Root;
                if (entity == NullEntity || target == NullEntity || (entity == target && !toRoot)
                    || RefuseMemberChange(engine, scene, entity, "déplacer dans la hiérarchie")) {
                    break;
                }
                Entity parent = scene.GetParent(target);
                Entity before = target;
                if (toRoot) {
                    parent = NullEntity;
                    before = NullEntity; // dernière racine : dessinée par-dessus les autres
                } else if (m_pendingMove.zone == DropZone::Inside) {
                    parent = target;
                    before = NullEntity; // dernier enfant : dessiné par-dessus ses frères
                    m_reveal.insert(m_pendingMove.target);
                } else if (m_pendingMove.zone == DropZone::After) {
                    before = scene.GetNextSibling(target);
                    if (before == entity) {
                        before = scene.GetNextSibling(entity); // déjà juste derrière : reste en place
                    }
                }
                // Une pièce lâchée sur un support s'y fixe (aimant, règle du jeu : une arme sur un emport), s'il
                // l'accepte.
                const MountRule* rule = parent != NullEntity ? engine.GetEditorExtensions().FindMountRule(scene, entity) : nullptr;
                const bool mounting = rule && rule->isMount(scene, parent);
                if (mounting) {
                    if (const std::string refusal = rule->refusal(scene, entity, parent); !refusal.empty()) {
                        Platform::ShowError(engine.GetWindow(), rule->title,
                                            "« " + DisplayName(scene, entity) + " » ne se fixe pas sur « "
                                                + DisplayName(scene, parent) + " » : " + refusal + ".");
                        break;
                    }
                }
                const Uuid id = m_pendingMove.entity;
                std::string previous = UndoHistory::Capture(engine, id);
                // À la même place dans le monde : un vaisseau lâché sur la station reste où il est, au lieu de
                // prendre sa position de racine comme position dans le repère de la station.
                if (scene.SetParentKeepingWorld(entity, parent, before)) {
                    if (mounting) {
                        Mounts::Mount(scene, entity, parent);
                    }
                    Orbits::Reparented(scene, entity); // une planète lâchée sur une planète devient sa lune
                    history.Push(mounting ? "Fixer (" + rule->title + ")" : std::string("Déplacer dans la hiérarchie"), id, std::move(previous),
                                 UndoHistory::Capture(engine, id));
                }
                break;
            }
            case Action::ClaimPlayer: {
                // La case cochée est déjà un pas (Commit ci-dessus) ; chaque personnage décoché en est un de plus.
                std::vector<Entity> others;
                for (const auto [entity, character] : scene.GetRegistry().view<const CharacterComponent>().each()) {
                    if (character.player && entity != selected) {
                        others.push_back(entity);
                    }
                }
                for (const Entity entity : others) {
                    const Uuid id = scene.GetId(entity);
                    std::string before = UndoHistory::Capture(engine, id);
                    scene.Get<CharacterComponent>(entity).player = false;
                    history.Push("Un seul joueur", id, std::move(before), UndoHistory::Capture(engine, id));
                }
                break;
            }
            case Action::CreatePrefab: {
                // Fichier choisi dans les assets (Prefabs/ par défaut), puis l'entité en devient le premier exemplaire.
                const Project* project = engine.GetProject();
                if (!project) {
                    break;
                }
                const std::filesystem::path directory = project->assetsDirectory / "Prefabs";
                std::error_code error;
                std::filesystem::create_directories(directory, error);
                const auto path = Platform::ShowSaveFileDialog(engine.GetWindow(), "Créer un prefab",
                                                               {"Prefabs Flux", ".prefab.json"}, directory,
                                                               DisplayName(scene, selected) + ".prefab.json");
                if (!path) {
                    break;
                }
                const std::filesystem::path relative = path->lexically_normal().lexically_relative(project->assetsDirectory);
                if (relative.empty() || *relative.begin() == "..") {
                    Platform::ShowError(engine.GetWindow(), "Créer un prefab", "Le prefab doit être dans le dossier des assets.");
                    break;
                }
                const auto text = SceneSerializer::SavePrefab(scene, engine.GetComponents(), selected,
                                                              SceneSerializer::PrefabIds::ForInstance);
                if (!text) {
                    Platform::ShowError(engine.GetWindow(), "Créer un prefab", text.error());
                    break;
                }
                if (auto written = SceneSerializer::WriteFile(*path, *text); !written) {
                    Platform::ShowError(engine.GetWindow(), "Créer un prefab", written.error());
                    break;
                }
                // Annuler délie l'entité ; le fichier reste (à supprimer dans Contenu s'il ne sert plus).
                const Uuid id = scene.GetId(selected);
                std::string before = UndoHistory::Capture(engine, id, true);
                SceneSerializer::LinkPrefab(scene, selected, Platform::ToGenericUtf8(relative));
                history.Push("Créer un prefab", id, std::move(before), UndoHistory::Capture(engine, id, true));
                Log::Info("prefab créé : {}", Platform::ToGenericUtf8(relative));
                break;
            }
            case Action::UnlinkPrefab: {
                const Uuid id = scene.GetId(selected);
                std::string before = UndoHistory::Capture(engine, id, true);
                SceneSerializer::UnlinkPrefab(scene, selected);
                history.Push("Délier du prefab", id, std::move(before), UndoHistory::Capture(engine, id, true));
                break;
            }
            case Action::RevertComponent: {
                const Uuid id = scene.GetId(selected);
                std::string before = UndoHistory::Capture(engine, id);
                // La racine d'un exemplaire garde sa place : seules sa rotation et son échelle reviennent au prefab.
                const auto* transform = scene.TryGet<TransformComponent>(selected);
                const std::optional<Math::Vector3d> place = transform && scene.TryGet<PrefabInstanceComponent>(selected)
                                                                ? std::optional(transform->position)
                                                                : std::nullopt;
                if (SceneSerializer::RevertToPrefab(scene, engine.GetComponents(), selected, m_pendingComponent,
                                                    engine.GetPrefabReader())) {
                    if (place) {
                        scene.Get<TransformComponent>(selected).position = *place;
                    }
                    history.Push("Revenir au prefab", id, std::move(before), UndoHistory::Capture(engine, id));
                }
                m_pendingComponent.clear();
                break;
            }
            case Action::AddComponent:
            case Action::RemoveComponent:
                // Le type a pu disparaître entre-temps (module de jeu rechargé) : on le recherche par sa clé.
                if (const ComponentInfo* info = engine.GetComponents().Find(m_pendingComponent)) {
                    const Uuid id = scene.GetId(selected);
                    std::string before = UndoHistory::Capture(engine, id);
                    if (action == Action::AddComponent) {
                        info->add(scene.GetRegistry(), selected);
                        if (IsPlayer(scene, selected)) {
                            m_pendingAction = Action::ClaimPlayer; // nouveau personnage : joueur par défaut
                        }
                    } else if (info->removable) {
                        info->remove(scene.GetRegistry(), selected);
                    }
                    history.Push(action == Action::AddComponent ? "Ajouter un composant" : "Retirer un composant", id,
                                 std::move(before), UndoHistory::Capture(engine, id));
                }
                m_pendingComponent.clear();
                break;
        }
    }
}
