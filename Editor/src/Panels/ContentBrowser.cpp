#include "Panels/ContentBrowser.hpp"

#include "Document/SceneDocument.hpp"
#include "Graph/GraphEditor.hpp"
#include "Interface/InterfaceEditor.hpp"
#include "Panels/MaterialPanel.hpp"
#include "Panels/ModelViewer.hpp"
#include "Panels/ThumbnailAtlas.hpp"
#include "Panels/VegetationPanel.hpp"
#include "Search.hpp"

#include <Flux/Audio/AudioSystem.hpp>
#include <Flux/Core/EditorExtensions.hpp>
#include <Flux/Core/Engine.hpp>
#include <Flux/Interface/Interface.hpp>
#include <Flux/Platform/Dialogs.hpp>
#include <Flux/Platform/Filesystem.hpp>
#include <Flux/Platform/Icons.hpp>
#include <Flux/Platform/Window.hpp>
#include <Flux/Planetology/Vegetation.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/UI/Context.hpp>

#include <Flux/Scene/ComponentRegistry.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/Scene/SceneSerializer.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <format>
#include <cmath>
#include <memory>
#include <optional>
#include <system_error>
#include <string>
#include <utility>
#include <vector>

namespace FluxEditor {
    using namespace Flux;

    namespace {
        // Bouton « dossier parent » et chemin cliquable du dossier affiché (dans root) ; true si folder a changé.
        bool DrawFolderPath(UI::Context& ui, const std::filesystem::path& root, std::filesystem::path& folder) {
            const std::filesystem::path before = folder;
            ui.BeginDisabled(folder == root);
            if (ui.Button("##remonter", UI::Icon::Up)) {
                folder = folder.parent_path();
            }
            ui.SetItemTooltip("Dossier parent");
            ui.EndDisabled();
            ui.SameLine();
            std::vector<std::string> segments{"assets"};
            const std::filesystem::path relative = folder.lexically_relative(root);
            if (!relative.empty() && relative != ".") {
                for (const std::filesystem::path& part : relative) {
                    segments.push_back(Platform::ToUtf8(part));
                }
            }
            if (const int clicked = ui.Breadcrumb("chemin", segments); clicked >= 0) {
                std::filesystem::path target = root;
                for (int i = 1; i <= clicked; ++i) {
                    target /= Platform::PathFromUtf8(segments[static_cast<std::size_t>(i)]);
                }
                folder = target;
            }
            return folder != before;
        }

        constexpr float MinTileWidth = 56.0f; // vignettes : de la plus petite (pictogramme de 32) à la plus grande
        constexpr float MaxTileWidth = 160.0f;

        constexpr double ScanInterval = 2.0; // secondes : quelques dizaines de fichiers, lecture négligeable

        constexpr std::string_view SceneExtension = ".scene.json";

        bool IsScene(const std::filesystem::path& path) {
            return Platform::ToUtf8(path.filename()).ends_with(SceneExtension);
        }

        // Nom affiché d'une scène : son fichier sans « .scene.json ».
        std::string SceneName(const std::filesystem::path& path) {
            std::string name = Platform::ToUtf8(path.filename());
            if (name.ends_with(SceneExtension)) {
                name.resize(name.size() - SceneExtension.size());
            }
            return name;
        }

        constexpr std::string_view PrefabExtension = ".prefab.json";

        bool IsPrefab(const std::filesystem::path& path) {
            return Platform::ToUtf8(path.filename()).ends_with(PrefabExtension);
        }

        constexpr std::string_view InterfaceExtension = ".fluxui";

        bool IsInterface(const std::filesystem::path& path) {
            return Platform::ToUtf8(path.filename()).ends_with(InterfaceExtension);
        }

        // Images désignées par les éléments d'une interface : réécrites comme ReplaceReferences pour les scènes.
        bool ReplaceImageReferences(std::vector<Interface::Element>& elements, const std::string& from, const std::string& to) {
            bool changed = false;
            for (Interface::Element& element : elements) {
                if (element.image == from) {
                    element.image = to;
                    changed = true;
                } else if (element.image.starts_with(from + "/")) {
                    element.image = to + element.image.substr(from.size());
                    changed = true;
                }
                changed |= ReplaceImageReferences(element.children, from, to);
            }
            return changed;
        }

        bool IsSound(const std::filesystem::path& path) {
            std::string extension = Platform::ToUtf8(path.extension());
            std::ranges::transform(extension, extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return extension == ".wav" || extension == ".ogg" || extension == ".mp3" || extension == ".flac";
        }

        constexpr float DragThreshold = 4.0f; // pixels avant qu'une vignette tenue devienne un glisser-déposer

        // Caractères refusés par Windows dans un nom de fichier.
        bool IsValidName(std::string_view name) {
            return !name.empty() && name.find_first_of("\\/:*?\"<>|") == std::string_view::npos && name.back() != '.'
                && name.back() != ' ';
        }

        // Badge et couleur d'une vignette, d'après le type du fichier.
        std::pair<std::string, Math::LinearColor> Badge(const auto& entry) {
            if (entry.directory) {
                return {"Dossier", Math::LinearColor::FromSrgb8(150, 118, 52)};
            }
            std::string extension = Platform::ToUtf8(entry.path.extension());
            std::ranges::transform(extension, extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (extension == ".glb" || extension == ".gltf") {
                return {"3D", Math::LinearColor::FromSrgb8(52, 92, 150)};
            }
            if (extension == ".png" || extension == ".jpg" || extension == ".jpeg" || extension == ".tga" || extension == ".bmp") {
                return {"Image", Math::LinearColor::FromSrgb8(52, 128, 80)};
            }
            if (IsPrefab(entry.path)) {
                return {"Prefab", Math::LinearColor::FromSrgb8(40, 96, 190)};
            }
            if (extension == InterfaceExtension) {
                return {"Interface", Math::LinearColor::FromSrgb8(40, 140, 160)};
            }
            if (extension == ".ttf" || extension == ".otf") {
                return {"Police", Math::LinearColor::FromSrgb8(120, 72, 140)};
            }
            if (extension == ".wav" || extension == ".ogg" || extension == ".mp3") {
                return {"Son", Math::LinearColor::FromSrgb8(150, 80, 60)};
            }
            std::string upper = extension.empty() ? std::string("?") : extension.substr(1);
            std::ranges::transform(upper, upper.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
            return {upper, Math::LinearColor::FromSrgb8(84, 84, 92)};
        }

        // Taille d'un fichier, comme l'explorateur de Windows : « 12 Ko », « 3,4 Mo ».
        std::string SizeText(std::uintmax_t bytes) {
            if (bytes < 1024) {
                return std::format("{} o", bytes);
            }
            const char* const units[] = {"Ko", "Mo", "Go"};
            double value = static_cast<double>(bytes) / 1024.0;
            std::size_t unit = 0;
            while (value >= 1024.0 && unit + 1 < std::size(units)) {
                value /= 1024.0;
                ++unit;
            }
            std::string text = value < 10.0 ? std::format("{:.1f} {}", value, units[unit])
                                             : std::format("{:.0f} {}", value, units[unit]);
            std::ranges::replace(text, '.', ','); // virgule décimale française
            return text;
        }

        // Date de dernière modification en heure locale : « 2026-12-21 08:30 ».
        std::string DateText(std::filesystem::file_time_type time) {
            try {
                const auto system = std::chrono::floor<std::chrono::minutes>(std::chrono::clock_cast<std::chrono::system_clock>(time));
                return std::format("{:%Y-%m-%d %H:%M}", std::chrono::zoned_time(std::chrono::current_zone(), system));
            } catch (const std::exception&) {
                return {}; // base des fuseaux horaires illisible : pas de date plutôt qu'une fausse
            }
        }

        // `value` désigne `from` ou un fichier sous lui (dossier déplacé) : réécrit vers `to`.
        bool ReplacePath(std::string& value, const std::string& from, const std::string& to) {
            if (value == from) {
                value = to;
                return true;
            }
            if (value.starts_with(from + "/")) {
                value = to + value.substr(from.size());
                return true;
            }
            return false;
        }

        // Champs de fichiers (modèle, image, scène) et prefabs des exemplaires qui désignent `from` ou un fichier sous
        // lui : réécrits vers `to`. true si quelque chose a changé.
        bool ReplaceReferences(Scene& scene, const ComponentRegistry& components, const std::string& from, const std::string& to) {
            bool changed = false;
            entt::registry& registry = scene.GetRegistry();
            for (auto [entity, instance] : registry.view<PrefabInstanceComponent>().each()) {
                changed |= ReplacePath(instance.prefab, from, to);
            }
            for (std::size_t c = 0; c < components.GetCount(); ++c) {
                const ComponentInfo& info = components.Get(c);
                for (const FieldInfo& field : info.fields) {
                    if (field.type != FieldType::String || field.asset == AssetType::None || field.asset == AssetType::Animation) {
                        continue;
                    }
                    for (const entt::entity entity : registry.view<IdComponent>()) {
                        void* component = info.get(registry, entity);
                        if (!component) {
                            continue;
                        }
                        changed |= ReplacePath(*static_cast<std::string*>(field.access(component)), from, to);
                    }
                }
            }
            return changed;
        }
    }

    ContentBrowser::ViewState ContentBrowser::GetViewState() const {
        return {.folder = m_folder == m_root ? std::filesystem::path{} : m_folder, .list = m_list, .tileWidth = m_tileWidth};
    }

    void ContentBrowser::SetViewState(const ViewState& state) {
        m_restoreFolder = state.folder;
        m_list = state.list;
        m_tileWidth = std::clamp(state.tileWidth, MinTileWidth, MaxTileWidth);
    }

    void ContentBrowser::Update(Engine& engine, SceneDocument& document, double deltaSeconds) {
        const Project* project = engine.GetProject();
        const std::filesystem::path root = project ? project->assetsDirectory : std::filesystem::path{};
        m_sinceScan += deltaSeconds;
        if (root != m_root || m_sinceScan >= ScanInterval) {
            if (root != m_root) {
                m_folder = root;
                // Dossier de la session précédente, s'il est dans ces assets (sinon : un autre projet).
                const std::filesystem::path restore = std::exchange(m_restoreFolder, {}).lexically_normal();
                const std::filesystem::path relative = restore.lexically_relative(root.lexically_normal());
                if (!restore.empty() && !relative.empty() && *relative.begin() != "..") {
                    m_folder = restore;
                }
                m_selected.clear();
                if (m_thumbnails && project) {
                    // Aperçus des images et des modèles gardés à côté du projet, hors des assets (dossier ignoré par Git).
                    m_thumbnails->SetCacheDirectory(project->file.parent_path() / "Cache" / "Vignettes" / "Contenu", root);
                }
            }
            m_root = root;
            m_sinceScan = 0.0;
            Scan(engine, root);
        }
        // Dossier affiché supprimé ou renommé hors de l'éditeur : retour à la racine.
        const Entry* folder = FindFolder(m_tree, m_folder);
        if (!folder) {
            m_folder = m_root;
            folder = &m_tree;
        }

        UI::Context& ui = engine.GetUi();
        const Input& input = engine.GetWindow().GetInput();
        const Math::Vector2i screen = engine.GetWindow().GetSize();
        // Position sans ancrage (l'éditeur l'ancre en bas) : à droite.
        const float top = 150.0f + ui.GetMenuBarHeight();
        ui.SetNextPanelIcon(UI::Icon::Content);
        if (ui.BeginPanel("Contenu", {std::max(316.0f, static_cast<float>(screen.x) - 368.0f), top}, 360.0f,
                          std::max(160.0f, static_cast<float>(screen.y) - top - 8.0f))) {
            if (!project) {
                ui.TextDisabled("Aucun projet ouvert.");
            } else if (root.empty() || !std::filesystem::is_directory(root)) {
                ui.TextDisabled("Dossier des assets introuvable :\n" + Platform::ToUtf8(root));
            } else {
                // Chemin du dossier affiché, cliquable, et de quoi remonter d'un cran.
                if (DrawFolderPath(ui, m_root, m_folder)) {
                    m_selected.clear();
                }
                ui.SameLine();
                ui.SearchField("recherche", m_search, "Rechercher dans les assets...");
                ui.SetItemTooltip("Cherche dans tous les dossiers, sans tenir compte des majuscules ni des accents");
                ui.SameLine();
                bool tiles = !m_list;
                if (ui.ToggleButton("##vignettes", UI::Icon::Grid, tiles)) {
                    m_list = false;
                }
                ui.SetItemTooltip("Vignettes (Ctrl + molette : leur taille)");
                ui.SameLine();
                bool list = m_list;
                if (ui.ToggleButton("##liste", UI::Icon::List, list)) {
                    m_list = true;
                }
                ui.SetItemTooltip("Liste : type, taille, date de modification");
                // Ctrl + molette n'importe où sur le panneau : taille des vignettes, comme dans l'explorateur de Windows.
                // Pris avant les zones qui défilent, qui le prendraient sinon.
                if (!m_list && input.IsControlDown() && ui.IsPanelHovered()) {
                    if (const float wheel = ui.TakeWheel(); wheel != 0.0f) {
                        m_tileWidth = std::clamp(m_tileWidth + wheel * 8.0f, MinTileWidth, MaxTileWidth);
                    }
                }

                const float treeWidth = std::clamp(ui.GetAvailableWidth() * 0.3f, 120.0f, 260.0f);
                ui.BeginChild("dossiers", treeWidth, 0.0f);
                DrawFolder(ui, m_tree);
                ui.EndChild();
                ui.SameLine();
                ui.BeginChild("fichiers", 0.0f, 0.0f);
                if (m_search.empty()) {
                    DrawTiles(ui, engine, document, *folder, m_folder);
                } else {
                    // Résultats de tous les dossiers ; ouvrir un dossier trouvé y mène et efface la recherche.
                    const std::filesystem::path shown = m_folder;
                    const Entry& results = SearchResults();
                    if (results.children.empty()) {
                        ui.TextDisabled("Aucun fichier ni dossier ne s'appelle ainsi.");
                    } else {
                        DrawTiles(ui, engine, document, results, m_folder);
                    }
                    if (m_folder != shown) {
                        m_search.clear();
                    }
                }
                ui.EndChild();
                // Clic droit dans le fond (hors vignette) : actions sur le dossier affiché.
                if (ui.BeginContextMenu("fond")) {
                    if (ui.MenuItem("Nouveau dossier...", {}, !document.IsLocked())) {
                        m_request = NameRequest::NewFolder;
                        m_requestPath = m_folder;
                        m_requestName = "Nouveau dossier";
                    }
                    if (m_interfaces && ui.MenuItem("Nouvelle interface...", {}, !document.IsLocked())) {
                        m_request = NameRequest::NewInterface;
                        m_requestPath = m_folder;
                        m_requestName = "Nouvelle interface";
                    }
                    if (m_vegetation && ui.MenuItem("Nouveau biome...", {}, !document.IsLocked())) {
                        m_request = NameRequest::NewBiome;
                        m_requestPath = m_folder;
                        m_requestName = "Nouveau biome";
                    }
                    if (m_vegetation && ui.MenuItem("Nouvelle espèce...", {}, !document.IsLocked())) {
                        m_request = NameRequest::NewSpecies;
                        m_requestPath = m_folder;
                        m_requestName = "Nouvelle espèce";
                    }
                    if (m_materials && ui.MenuItem("Nouveau matériau...", {}, !document.IsLocked())) {
                        m_request = NameRequest::NewMaterial;
                        m_requestPath = m_folder;
                        m_requestName = "Nouveau matériau";
                    }
                    for (const GraphKind& kind : engine.GetEditorExtensions().GetGraphKinds()) {
                        if (m_graphs && ui.MenuItem(kind.newLabel + "...", {}, !document.IsLocked())) {
                            m_request = NameRequest::NewGraph;
                            m_requestPath = m_folder;
                            m_requestName = kind.newLabel;
                            m_requestExtension = kind.extension;
                        }
                    }
                    if (ui.MenuItem("Afficher dans l'explorateur")) {
                        Platform::ShowInExplorer(m_folder);
                    }
                    ui.EndMenu();
                }
            }
        }
        ui.EndPanel();

        // Glisser-déposer : commencé en tenant une vignette, posé en relâchant sur un dossier. La cible est effacée
        // après : chaque frame la recalcule.
        if (!m_drag.path.empty()) {
            const Math::Vector2f moved = input.GetMousePosition() - m_drag.pressMouse;
            m_drag.dragging |= std::sqrt(moved.x * moved.x + moved.y * moved.y) > DragThreshold;
            if (!input.IsMouseButtonDown(MouseButton::Left)) {
                if (m_drag.dragging && !m_drag.target.empty()) {
                    const std::filesystem::path from = m_drag.path;
                    Move(engine, document, from, m_drag.target / from.filename());
                }
                m_drag = {};
            }
        }
        m_drag.target.clear();
        DrawNameWindow(engine, document);
        DrawRenameWindow(engine, document);
    }

    const ContentBrowser::Entry& ContentBrowser::SearchResults() {
        if (m_resultsFor == m_search && m_resultsScan == m_scanCount) {
            return m_results; // même recherche sur les mêmes fichiers : rien à refaire
        }
        m_resultsFor = m_search;
        m_resultsScan = m_scanCount;
        m_results = {m_root, "résultats", true, {}};
        const SearchQuery query(m_search);
        const auto collect = [&](const auto& self, const Entry& folder) -> void {
            for (const Entry& entry : folder.children) {
                if (query.Matches(entry.name)) {
                    m_results.children.push_back({entry.path, entry.name, entry.directory, {}});
                }
                if (entry.directory) {
                    self(self, entry);
                }
            }
        };
        collect(collect, m_tree);
        return m_results;
    }

    void ContentBrowser::Scan(Engine& engine, const std::filesystem::path& root) {
        ++m_scanCount;
        const EditorExtensions& extensions = engine.GetEditorExtensions();
        // Récursif ; erreurs ignorées (fichier supprimé pendant la lecture, droits) : l'entrée manque, c'est tout.
        m_scenes.clear();
        m_prefabs.clear();
        m_interfaceFiles.clear();
        m_graphFiles.clear();
        m_biomeFiles.clear();
        m_speciesFiles.clear();
        const auto read = [&](const auto& self, const std::filesystem::path& directory) -> std::vector<Entry> {
            std::vector<Entry> entries;
            std::error_code error;
            for (auto it = std::filesystem::directory_iterator(directory, error);
                 !error && it != std::filesystem::directory_iterator(); it.increment(error)) {
                Entry entry;
                entry.path = it->path();
                entry.name = Platform::ToUtf8(entry.path.filename());
                entry.directory = it->is_directory(error);
                const GraphKind* graph = entry.directory ? nullptr : extensions.FindGraphKind(entry.name);
                entry.type = entry.directory                       ? std::string("Dossier")
                           : IsScene(entry.path)                   ? std::string("Scène")
                           : VegetationPanel::IsBiome(entry.path)   ? std::string("Biome")
                           : VegetationPanel::IsSpecies(entry.path) ? std::string("Espèce")
                           : MaterialPanel::IsMaterial(entry.path)  ? std::string("Matériau")
                           : graph                                  ? graph->name
                                                                    : Badge(entry).first;
                if (!entry.directory) {
                    entry.size = SizeText(it->file_size(error));
                }
                entry.date = DateText(it->last_write_time(error));
                error.clear(); // taille ou date illisibles : colonne vide, l'entrée reste
                if (entry.directory) {
                    entry.children = self(self, entry.path);
                } else if (IsScene(entry.path)) {
                    m_scenes.push_back(entry.path);
                } else if (IsInterface(entry.path)) {
                    m_interfaceFiles.push_back(entry.path);
                } else if (graph) {
                    m_graphFiles.push_back(entry.path);
                } else if (VegetationPanel::IsBiome(entry.path)) {
                    m_biomeFiles.push_back(entry.path);
                } else if (VegetationPanel::IsSpecies(entry.path)) {
                    m_speciesFiles.push_back(entry.path);
                } else if (IsPrefab(entry.path)) {
                    m_prefabs.push_back(entry.path);
                }
                entries.push_back(std::move(entry));
            }
            // Dossiers d'abord, puis ordre alphabétique : le même d'une lecture à l'autre.
            std::ranges::sort(entries, [](const Entry& a, const Entry& b) {
                return a.directory != b.directory ? a.directory : a.name < b.name;
            });
            return entries;
        };
        m_tree = {root, "assets", true, root.empty() ? std::vector<Entry>{} : read(read, root)};
        const auto byFolder = [](const std::filesystem::path& a, const std::filesystem::path& b) {
            return a.parent_path() != b.parent_path() ? a.parent_path() < b.parent_path() : a.filename() < b.filename();
        };
        std::ranges::sort(m_scenes, byFolder);
        std::ranges::sort(m_prefabs, byFolder);
    }

    const ContentBrowser::Entry* ContentBrowser::FindFolder(const Entry& tree, const std::filesystem::path& path) const {
        const auto find = [&](const auto& self, const Entry& entry) -> const Entry* {
            if (entry.path == path) {
                return &entry;
            }
            for (const Entry& child : entry.children) {
                if (child.directory) {
                    if (const Entry* found = self(self, child)) {
                        return found;
                    }
                }
            }
            return nullptr;
        };
        return m_root.empty() ? nullptr : find(find, tree);
    }

    void ContentBrowser::DropTarget(UI::Context& ui, const std::filesystem::path& folder) {
        if (!m_drag.dragging || !ui.IsMouseOverItem() || folder == m_drag.path.parent_path()) {
            return;
        }
        // Pas dans lui-même ni dans un de ses sous-dossiers.
        const std::filesystem::path relative = folder.lexically_relative(m_drag.path);
        if (!relative.empty() && *relative.begin() != "..") {
            return;
        }
        m_drag.target = folder;
        if (UI::DrawList* list = ui.GetPanelDrawList()) {
            const UI::Rect rect = ui.GetItemRect();
            list->AddRectOutline(rect.min, rect.max, ui.GetStyle().checkMark, 2.0f);
        }
    }

    // Arbre des dossiers seulement (les fichiers sont à droite). Clic : affiche le dossier.
    void ContentBrowser::DrawFolder(UI::Context& ui, const Entry& folder) {
        const bool hasFolders = std::ranges::any_of(folder.children, &Entry::directory);
        ui.PushId(folder.name);
        // Le dossier affiché et ses parents se déplient d'eux-mêmes (après un double-clic à droite).
        const std::filesystem::path relative = m_folder.lexically_relative(folder.path);
        if (hasFolders && folder.path != m_folder && !relative.empty() && *relative.begin() != "..") {
            ui.SetNextTreeNodeOpen(true);
        }
        const UI::Context::TreeNodeResult node = ui.TreeNode(folder.name, folder.path == m_folder, !hasFolders,
                                                            folder.path == m_root);
        if (node.clicked) {
            m_folder = folder.path;
            m_selected.clear();
        }
        DropTarget(ui, folder.path);
        if (node.open) {
            for (const Entry& child : folder.children) {
                if (child.directory) {
                    DrawFolder(ui, child);
                }
            }
            ui.TreePop();
        }
        ui.PopId();
    }

    // Contenu d'un dossier en vignettes : ses dossiers puis ses fichiers, en grille (une scène : double-clic pour
    // l'ouvrir, la scène ouverte en surbrillance) ; folder : le dossier affiché du panneau, changé par un double-clic
    // sur un dossier.
    void ContentBrowser::DrawTiles(UI::Context& ui, Engine& engine, SceneDocument& document, const Entry& shown,
                                   std::filesystem::path& folder) {
        if (shown.children.empty()) {
            ui.TextDisabled("Dossier vide. Clic droit : nouveau dossier.\nGlisser une vignette sur un dossier pour l'y ranger.");
            return;
        }
        const float tileWidth = m_tileWidth;
        const float spacing = ui.GetStyle().itemSpacing;
        const int columns = std::max(1, static_cast<int>((ui.GetAvailableWidth() + spacing) / (tileWidth + spacing)));
        const float em = ui.GetStyle().fontSize;
        if (m_list) {
            const UI::Context::ListColumn titles[] = {{"Type", 7.0f * em}, {"Taille", 5.5f * em}, {"Modifié", 9.0f * em}};
            ui.ListHeader("Nom", titles);
        }
        const std::filesystem::path openScene = document.GetPath().lexically_normal();
        int column = 0;
        for (const Entry& entry : shown.children) {
            if (!m_list && column++ % columns != 0) {
                ui.SameLine();
            }
            const bool scene = !entry.directory && IsScene(entry.path);
            const bool startup = scene && IsStartupScene(engine, entry.path);
            const auto [badge, color] = scene     ? std::pair<std::string, Math::LinearColor>{startup ? "Démarrage" : "",
                                                                                            Math::LinearColor::FromSrgb8(52, 128, 80)}
                                        : entry.directory ? std::pair<std::string, Math::LinearColor>{}
                                                          : Badge(entry);
            const bool interfaceFile = !entry.directory && IsInterface(entry.path);
            const bool prefab = !entry.directory && IsPrefab(entry.path);
            const bool biome = !entry.directory && VegetationPanel::IsBiome(entry.path);
            const bool species = !entry.directory && VegetationPanel::IsSpecies(entry.path);
            const bool material = !entry.directory && MaterialPanel::IsMaterial(entry.path);
            const GraphKind* graph = entry.directory ? nullptr : engine.GetEditorExtensions().FindGraphKind(entry.name);
            const UI::Icon icon = entry.directory ? UI::Icon::Folder
                                : scene           ? UI::Icon::Scene
                                : interfaceFile   ? UI::Icon::Window
                                : prefab          ? UI::Icon::Prefab
                                : biome           ? UI::Icon::Biome
                                : species         ? UI::Icon::Tree
                                : material        ? UI::Icon::Image
                                : graph           ? graph->icon
                                                  : UI::Icon::File;
            const bool ownIcon = scene || interfaceFile || prefab || biome || species || material || graph;
            const bool selected = scene ? entry.path.lexically_normal() == openScene : entry.path == m_selected;
            ui.PushId(entry.name);
            const UI::Context::ListColumn cells[] = {{entry.type, 7.0f * em}, {entry.size, 5.5f * em}, {entry.date, 9.0f * em}};
            const std::string label = scene ? SceneName(entry.path) : entry.name;
            // Une image, un modèle ou un matériau se montre lui-même dès que sa vignette est prête ; avant, et pour
            // le reste, l'icône du système.
            const UI::TextureInfo* thumbnail = nullptr;
            if (m_thumbnails && !entry.directory) {
                if (ThumbnailAtlas::IsImage(entry.path)) {
                    thumbnail = m_thumbnails->GetImage(entry.path);
                } else if (ModelViewer::IsModel(entry.path)) {
                    thumbnail = m_thumbnails->GetModel(entry.path);
                } else if (material) {
                    thumbnail = m_thumbnails->GetMaterial(entry.path); // une sphère qui le porte
                }
            }
            const UI::TextureInfo* image = thumbnail ? thumbnail : ownIcon ? nullptr : GetIcon(engine, entry);
            const UI::Context::TileResult tile = m_list ? ui.ListRow(label, icon, cells, selected, image)
                                                        : ui.Tile(label, icon, badge, color, selected, tileWidth, image);
            // Nom complet du fichier, extension comprise : le nom d'une vignette est coupé, et plusieurs fichiers
            // commençant de même s'y confondent.
            ui.SetItemTooltip(entry.name);
            if (tile.clicked && !scene) {
                m_selected = entry.path;
            }
            if (tile.doubleClicked && scene && !selected && !document.IsLocked()) {
                document.OpenFile(engine, entry.path); // propose d'enregistrer la scène en cours d'abord
            }
            if (tile.doubleClicked && entry.directory) {
                folder = entry.path;
                m_selected.clear();
            }
            // Un prefab s'ouvre comme une scène : on le modifie, on l'enregistre, les scènes qui l'utilisent suivent.
            if (tile.doubleClicked && prefab && !document.IsLocked()
                && entry.path.lexically_normal() != document.GetPath().lexically_normal()) {
                document.OpenFile(engine, entry.path);
            }
            if (tile.doubleClicked && interfaceFile && m_interfaces) {
                m_interfaces->Open(engine, entry.path);
            }
            if (tile.doubleClicked && (biome || species) && m_vegetation) {
                m_vegetation->Open(engine, entry.path);
            }
            if (tile.doubleClicked && graph && m_graphs) {
                m_graphs->Open(engine, entry.path);
            }
            if (tile.doubleClicked && material && m_materials) {
                m_materials->Open(engine, entry.path);
            }
            if (tile.doubleClicked && !entry.directory && m_models && ModelViewer::IsModel(entry.path)) {
                m_models->Open(engine, entry.path);
            }
            if (tile.doubleClicked && !entry.directory && IsSound(entry.path) && engine.GetProject()) {
                // Écouter le son, une fois.
                engine.GetAudio().PlayOnce(Platform::ToGenericUtf8(entry.path.lexically_relative(engine.GetProject()->assetsDirectory)));
            }
            if (ui.IsItemActive() && m_drag.path.empty() && !document.IsLocked()) {
                m_drag = {};
                m_drag.path = entry.path;
                m_drag.pressMouse = engine.GetWindow().GetInput().GetMousePosition();
            }
            if (entry.directory) {
                DropTarget(ui, entry.path);
            }
            if (scene) {
                if (!document.IsLocked()) {
                    ShowSceneMenu(ui, engine, document, entry.path);
                }
            } else {
                ShowContextMenu(ui, engine, document, entry, folder);
            }
            ui.PopId();
            if (tile.doubleClicked && entry.directory) {
                break; // le contenu affiché change : la suite de la liste n'est plus la bonne
            }
        }
    }

    const UI::TextureInfo* ContentBrowser::GetIcon(Engine& engine, const Entry& entry) {
        std::string key = "/";
        if (!entry.directory) {
            key = Platform::ToUtf8(entry.path.extension());
            std::ranges::transform(key, key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        }
        auto [found, created] = m_icons.try_emplace(key);
        if (created) {
            if (const std::optional<ImageData> icon = Platform::GetShellIcon(entry.directory ? std::string_view{} : key)) {
                found->second = engine.GetRenderer().CreateTexture(*icon);
            }
        }
        return found->second ? &*found->second : nullptr;
    }

    void ContentBrowser::ShowContextMenu(UI::Context& ui, Engine& engine, SceneDocument& document, const Entry& entry,
                                         std::filesystem::path& folder) {
        if (!ui.BeginContextMenu()) {
            return;
        }
        if (entry.directory && ui.MenuItem("Ouvrir")) {
            folder = entry.path;
            m_selected.clear();
        }
        if (!entry.directory && IsInterface(entry.path) && m_interfaces && ui.MenuItem("Ouvrir dans l'éditeur d'interface")) {
            m_interfaces->Open(engine, entry.path);
        }
        if (!entry.directory && (VegetationPanel::IsBiome(entry.path) || VegetationPanel::IsSpecies(entry.path)) && m_vegetation
            && ui.MenuItem("Régler dans le panneau Végétation")) {
            m_vegetation->Open(engine, entry.path);
        }
        if (!entry.directory && MaterialPanel::IsMaterial(entry.path) && m_materials && ui.MenuItem("Régler dans le panneau Matériau")) {
            m_materials->Open(engine, entry.path);
        }
        if (!entry.directory && m_graphs && engine.GetEditorExtensions().FindGraphKind(entry.name) && ui.MenuItem("Ouvrir le graphe")) {
            m_graphs->Open(engine, entry.path);
        }
        if (!entry.directory && ModelViewer::IsModel(entry.path) && m_models && ui.MenuItem("Ouvrir dans le visualiseur")) {
            m_models->Open(engine, entry.path);
        }
        if (!entry.directory && IsPrefab(entry.path)
            && ui.MenuItem("Ouvrir le prefab", {},
                           !document.IsLocked() && entry.path.lexically_normal() != document.GetPath().lexically_normal())) {
            document.OpenFile(engine, entry.path);
        }
        if (ui.MenuItem("Renommer...", {}, !document.IsLocked())) {
            m_request = NameRequest::Rename;
            m_requestPath = entry.path;
            m_requestName = entry.name;
        }
        if (ui.MenuItem("Afficher dans l'explorateur")) {
            Platform::ShowInExplorer(entry.path);
        }
        // Les dossiers se suppriment dans l'explorateur : trop facile de perdre beaucoup d'un coup ici.
        if (!entry.directory && ui.MenuItem("Supprimer")) {
            Delete(engine, document, entry.path);
        }
        ui.EndMenu();
    }

    void ContentBrowser::DrawNameWindow(Engine& engine, SceneDocument& document) {
        if (m_request == NameRequest::None) {
            return;
        }
        UI::Context& ui = engine.GetUi();
        const Math::Vector2i screen = engine.GetWindow().GetSize();
        const float width = 400.0f;
        const bool create = m_request != NameRequest::Rename;
        const GraphKind* graph = m_request == NameRequest::NewGraph ? engine.GetEditorExtensions().FindGraphKind(m_requestExtension) : nullptr;
        const std::string_view title = m_request == NameRequest::NewFolder      ? "Nouveau dossier"
                                       : m_request == NameRequest::NewInterface ? "Nouvelle interface"
                                       : m_request == NameRequest::NewBiome     ? "Nouveau biome"
                                       : m_request == NameRequest::NewSpecies   ? "Nouvelle espèce"
                                       : m_request == NameRequest::NewMaterial  ? "Nouveau matériau"
                                       : graph                                  ? std::string_view(graph->newLabel)
                                                                                : "Renommer";
        if (ui.BeginPanel(title, {(static_cast<float>(screen.x) - width) * 0.5f,
                                                                    static_cast<float>(screen.y) * 0.3f},
                          width)) {
            if (!create) {
                ui.TextDisabled(Platform::ToUtf8(m_requestPath.filename()));
            }
            const bool entered = ui.InputText("Nom", m_requestName);
            ui.Separator();
            if (ui.Button(create ? "Créer" : "Renommer") || entered) {
                const Window& window = engine.GetWindow();
                if (!IsValidName(m_requestName)) {
                    Platform::ShowError(window, "Nom", "Nom invalide : il ne doit pas être vide ni contenir \\ / : * ? \" < > |");
                } else if (m_request == NameRequest::NewBiome || m_request == NameRequest::NewSpecies) {
                    if (CreateVegetationFile(engine)) {
                        m_request = NameRequest::None;
                    }
                } else if (m_request == NameRequest::NewMaterial) {
                    if (CreateMaterialFile(engine)) {
                        m_request = NameRequest::None;
                    }
                } else if (m_request == NameRequest::NewGraph) {
                    if (CreateGraphFile(engine)) {
                        m_request = NameRequest::None;
                    }
                } else if (m_request == NameRequest::NewInterface) {
                    // Extension ajoutée d'office ; une interface vide, ouverte aussitôt dans l'éditeur.
                    std::string name = m_requestName;
                    if (!name.ends_with(InterfaceExtension)) {
                        name += InterfaceExtension;
                    }
                    const std::filesystem::path file = m_requestPath / Platform::PathFromUtf8(name);
                    std::error_code error;
                    if (std::filesystem::exists(file, error)) {
                        Platform::ShowError(window, "Nouvelle interface", "« " + name + " » existe déjà.");
                    } else if (auto saved = Interface::SaveFile({}, file); !saved) {
                        Platform::ShowError(window, "Nouvelle interface", saved.error());
                    } else {
                        m_request = NameRequest::None;
                        m_sinceScan = ScanInterval;
                        m_selected = file;
                        if (m_interfaces) {
                            m_interfaces->Open(engine, file);
                        }
                    }
                } else if (create) {
                    const std::filesystem::path folder = m_requestPath / Platform::PathFromUtf8(m_requestName);
                    std::error_code error;
                    if (std::filesystem::exists(folder, error)) {
                        Platform::ShowError(window, "Nouveau dossier", "« " + m_requestName + " » existe déjà.");
                    } else if (!std::filesystem::create_directory(folder, error)) {
                        Platform::ShowError(window, "Nouveau dossier", "Création impossible : " + error.message());
                    } else {
                        m_request = NameRequest::None;
                        m_sinceScan = ScanInterval; // relu à la prochaine frame
                    }
                } else if (Move(engine, document, m_requestPath, m_requestPath.parent_path() / Platform::PathFromUtf8(m_requestName))) {
                    m_request = NameRequest::None;
                }
            }
            ui.SameLine();
            if (ui.Button("Annuler")) {
                m_request = NameRequest::None;
            }
        }
        ui.EndPanel();
    }

    bool ContentBrowser::CreateMaterialFile(Engine& engine) {
        std::string name = m_requestName;
        if (!name.ends_with(".fluxmat")) {
            name += ".fluxmat";
        }
        const std::filesystem::path file = m_requestPath / Platform::PathFromUtf8(name);
        std::error_code error;
        if (std::filesystem::exists(file, error)) {
            Platform::ShowError(engine.GetWindow(), "Nouveau matériau", "« " + name + " » existe déjà.");
            return false;
        }
        if (auto written = SceneSerializer::WriteFile(file, MaterialPanel::NewMaterialText()); !written) {
            Platform::ShowError(engine.GetWindow(), "Nouveau matériau", written.error());
            return false;
        }
        m_sinceScan = ScanInterval;
        m_selected = file;
        m_materials->Open(engine, file);
        return true;
    }

    bool ContentBrowser::CreateGraphFile(Engine& engine) {
        const GraphKind* kind = engine.GetEditorExtensions().FindGraphKind(m_requestExtension);
        if (!kind) {
            return true; // jeu rechargé sans cette sorte : plus rien à créer
        }
        std::string name = m_requestName;
        if (!name.ends_with(kind->extension)) {
            name += kind->extension;
        }
        const std::filesystem::path file = m_requestPath / Platform::PathFromUtf8(name);
        std::error_code error;
        if (std::filesystem::exists(file, error)) {
            Platform::ShowError(engine.GetWindow(), kind->newLabel, "« " + name + " » existe déjà.");
            return false;
        }
        if (auto written = SceneSerializer::WriteFile(file, kind->create()->Write()); !written) {
            Platform::ShowError(engine.GetWindow(), kind->newLabel, written.error());
            return false;
        }
        m_sinceScan = ScanInterval;
        m_selected = file;
        m_graphs->Open(engine, file);
        return true;
    }

    bool ContentBrowser::CreateVegetationFile(Engine& engine) {
        const bool biome = m_request == NameRequest::NewBiome;
        const std::string_view title = biome ? "Nouveau biome" : "Nouvelle espèce";
        const std::string_view extension = biome ? ".biome.json" : ".espece.json";
        std::string name = m_requestName;
        if (!name.ends_with(extension)) {
            name += extension;
        }
        const std::filesystem::path file = m_requestPath / Platform::PathFromUtf8(name);
        std::error_code error;
        if (std::filesystem::exists(file, error)) {
            Platform::ShowError(engine.GetWindow(), title, "« " + name + " » existe déjà.");
            return false;
        }
        // Un biome commence sans arbres ; une espèce reprend la première du projet (une espèce sans modèle ne se
        // relirait pas), à changer ensuite dans le panneau.
        std::string text = Planetology::WriteVegetationBiome({});
        if (!biome) {
            Planetology::TreeSpecies species;
            for (const std::filesystem::path& path : m_speciesFiles) {
                std::vector<std::uint8_t> bytes;
                if (Platform::ReadFileBytes(path, bytes)) {
                    if (auto parsed = Planetology::ParseTreeSpecies(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()))) {
                        species = std::move(*parsed);
                        break;
                    }
                }
            }
            if (species.variants.empty()) {
                species.variants.push_back({}); // modèles à choisir : le panneau le dira
            }
            text = Planetology::WriteTreeSpecies(species);
        }
        if (auto written = SceneSerializer::WriteFile(file, text); !written) {
            Platform::ShowError(engine.GetWindow(), title, written.error());
            return false;
        }
        m_sinceScan = ScanInterval;
        m_selected = file;
        m_vegetation->Open(engine, file);
        return true;
    }

    bool ContentBrowser::Move(Engine& engine, SceneDocument& document, const std::filesystem::path& from,
                              const std::filesystem::path& to) {
        const Window& window = engine.GetWindow();
        const std::string name = Platform::ToUtf8(from.filename());
        if (to == from) {
            return true;
        }
        if (document.IsLocked()) {
            Platform::ShowError(window, "Déplacer", "Arrêter le mode Jouer avant de ranger les fichiers.");
            return false;
        }
        // Un .gltf désigne ses .bin et ses images à côté de lui : seul, il les perdrait.
        if (Platform::ToUtf8(from.extension()) == ".gltf") {
            Platform::ShowError(window, "Déplacer", "« " + name + " » utilise des fichiers à côté de lui (.bin, images) : "
                                                    "déplacer ou renommer plutôt le dossier qui les contient.");
            return false;
        }
        // Un dossier dans lui-même ou dans un de ses sous-dossiers.
        if (const std::filesystem::path inside = to.lexically_normal().lexically_relative(from.lexically_normal());
            !inside.empty() && *inside.begin() != "..") {
            Platform::ShowError(window, "Déplacer", "« " + name + " » ne peut pas aller dans lui-même.");
            return false;
        }
        std::error_code error;
        if (std::filesystem::exists(to, error)) {
            Platform::ShowError(window, "Déplacer", "« " + Platform::ToUtf8(to.filename()) + " » existe déjà à cet endroit.");
            return false;
        }
        std::filesystem::rename(from, to, error);
        if (error) {
            Platform::ShowError(window, "Déplacer", "Déplacement impossible : " + error.message());
            return false;
        }

        // Nouveau chemin de tout ce qui était sous `from` (lui compris) ; std::nullopt pour le reste.
        const auto moved = [&](const std::filesystem::path& path) -> std::optional<std::filesystem::path> {
            const std::filesystem::path relative = path.lexically_normal().lexically_relative(from.lexically_normal());
            if (relative.empty() || *relative.begin() == "..") {
                return std::nullopt;
            }
            return relative == "." ? to : to / relative;
        };
        const std::string oldReference = Platform::ToGenericUtf8(from.lexically_relative(m_root));
        const std::string newReference = Platform::ToGenericUtf8(to.lexically_relative(m_root));
        const ComponentRegistry& components = engine.GetComponents();

        // Les scènes désignent encore les prefabs à leur ancienne place : lus à la nouvelle pour les charger.
        const SceneSerializer::PrefabReader& prefabs = engine.GetPrefabReader();
        const SceneSerializer::PrefabReader oldPrefabs = [&](std::string_view path) {
            std::string current(path);
            ReplacePath(current, oldReference, newReference);
            return prefabs(current);
        };

        // Prefabs, puis scènes du projet (à leur nouvelle place s'ils ont bougé aussi), puis la scène ouverte, en
        // mémoire. Les prefabs d'abord : une scène enregistrée ensuite se compare à leurs nouveaux chemins.
        std::vector<std::string> failures;
        for (const std::filesystem::path& prefabPath : m_prefabs) {
            const std::filesystem::path path = moved(prefabPath).value_or(prefabPath);
            Scene prefab;
            if (!SceneSerializer::Load(prefab, components, path)) {
                failures.push_back(Platform::ToUtf8(path.filename()));
                continue;
            }
            if (ReplaceReferences(prefab, components, oldReference, newReference)) {
                Entity root = NullEntity;
                prefab.ForEachRoot([&](Entity entity) { root = entity; });
                const auto text = SceneSerializer::SavePrefab(prefab, components, root, SceneSerializer::PrefabIds::Keep);
                if (!text || !SceneSerializer::WriteFile(path, *text)) {
                    failures.push_back(Platform::ToUtf8(path.filename()));
                }
            }
        }
        for (const std::filesystem::path& scenePath : m_scenes) {
            const std::filesystem::path path = moved(scenePath).value_or(scenePath);
            Scene scene;
            if (!SceneSerializer::Load(scene, components, path, oldPrefabs)) {
                failures.push_back(Platform::ToUtf8(path.filename()));
                continue;
            }
            if (ReplaceReferences(scene, components, oldReference, newReference)
                && !SceneSerializer::Save(scene, components, path, prefabs)) {
                failures.push_back(Platform::ToUtf8(path.filename()));
            }
        }
        for (const std::filesystem::path& interfacePath : m_interfaceFiles) {
            const std::filesystem::path path = moved(interfacePath).value_or(interfacePath);
            auto loaded = Interface::LoadFile(path);
            if (!loaded) {
                failures.push_back(Platform::ToUtf8(path.filename()));
                continue;
            }
            if (ReplaceImageReferences(loaded->roots, oldReference, newReference) && !Interface::SaveFile(*loaded, path)) {
                failures.push_back(Platform::ToUtf8(path.filename()));
            }
        }
        if (m_interfaces) {
            m_interfaces->FileMoved(from, to, oldReference, newReference);
        }
        // Espèces désignées par les biomes (réécrits seulement s'ils en désignent une qui a bougé).
        for (const std::filesystem::path& biomePath : m_biomeFiles) {
            const std::filesystem::path path = moved(biomePath).value_or(biomePath);
            std::vector<std::uint8_t> bytes;
            auto biome = Platform::ReadFileBytes(path, bytes)
                             ? Planetology::ParseVegetationBiome(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()))
                             : std::unexpected(std::string());
            if (!biome) {
                failures.push_back(Platform::ToUtf8(path.filename()));
                continue;
            }
            bool changed = false;
            for (auto* shares : {&biome->species, &biome->understory}) {
                for (Planetology::VegetationBiome::Share& share : *shares) {
                    changed |= ReplacePath(share.species, oldReference, newReference);
                }
            }
            if (changed && !SceneSerializer::WriteFile(path, Planetology::WriteVegetationBiome(*biome))) {
                failures.push_back(Platform::ToUtf8(path.filename()));
            }
        }
        if (m_vegetation) {
            m_vegetation->FileMoved(from, to, oldReference, newReference);
        }
        // Prefabs désignés par les graphes du jeu (les ennemis d'une mission).
        for (const std::filesystem::path& graphPath : m_graphFiles) {
            const std::filesystem::path path = moved(graphPath).value_or(graphPath);
            const GraphKind* kind = engine.GetEditorExtensions().FindGraphKind(Platform::ToUtf8(path.filename()));
            if (!kind) {
                continue;
            }
            std::vector<std::uint8_t> bytes;
            const std::unique_ptr<GraphDocument> graph = kind->create();
            if (!Platform::ReadFileBytes(path, bytes)
                || !graph->Read(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()))) {
                failures.push_back(Platform::ToUtf8(path.filename()));
                continue;
            }
            if (GraphEditor::ReplaceReferences(*kind, *graph, oldReference, newReference)
                && !SceneSerializer::WriteFile(path, graph->Write())) {
                failures.push_back(Platform::ToUtf8(path.filename()));
            }
        }
        if (m_graphs) {
            m_graphs->FileMoved(from, to, oldReference, newReference);
        }
        if (m_materials) {
            m_materials->FileMoved(engine, from, to);
        }
        if (m_models) {
            m_models->FileMoved(engine, from, to);
        }
        ReplaceReferences(engine.GetScene(), components, oldReference, newReference);
        if (const std::optional<std::filesystem::path> openScene = moved(document.GetPath())) {
            document.FileRenamed(document.GetPath(), *openScene);
        }
        if (Project* project = engine.GetProject()) {
            if (const std::optional<std::filesystem::path> startup = moved(project->GetStartupScenePath())) {
                SetStartupScene(engine, *startup);
            }
        }
        if (m_selected == from) {
            m_selected = to;
        }
        if (const std::optional<std::filesystem::path> folder = moved(m_folder)) {
            m_folder = *folder;
        }
        m_sinceScan = ScanInterval; // relu à la prochaine frame
        if (!failures.empty()) {
            std::string list;
            for (const std::string& failure : failures) {
                list += "\n  " + failure;
            }
            Platform::ShowError(window, "Déplacer", "« " + name + " » a été déplacé, mais ces fichiers n'ont pas pu être "
                                                    "mises à jour (à corriger à la main) :" + list);
        }
        return true;
    }

    void ContentBrowser::ShowSceneMenu(UI::Context& ui, Engine& engine, SceneDocument& document,
                                       const std::filesystem::path& path) {
        if (!ui.BeginContextMenu()) {
            return;
        }
        if (ui.MenuItem("Ouvrir", {}, document.GetPath().lexically_normal() != path.lexically_normal())) {
            document.OpenFile(engine, path);
        }
        if (ui.MenuItem("Renommer...")) {
            const std::string name = Platform::ToUtf8(path.filename());
            m_renaming = path;
            m_newName = name.substr(0, name.size() - SceneExtension.size());
        }
        if (ui.MenuItem("Définir comme scène de démarrage", {}, !IsStartupScene(engine, path))) {
            SetStartupScene(engine, path);
        }
        if (ui.MenuItem("Afficher dans l'explorateur")) {
            Platform::ShowInExplorer(path);
        }
        if (ui.MenuItem("Supprimer")) {
            Delete(engine, document, path);
        }
        ui.EndMenu();
    }

    void ContentBrowser::Delete(Engine& engine, SceneDocument& document, const std::filesystem::path& path) {
        const Window& window = engine.GetWindow();
        const std::string name = Platform::ToUtf8(path.filename());
        if (IsStartupScene(engine, path)) {
            Platform::ShowError(window, "Supprimer", "« " + name + " » est la scène de démarrage du projet : "
                                                     "Ars Solaris.exe ne pourrait plus démarrer.");
            return;
        }
        // Un exemplaire se refait depuis son prefab : sans lui, les scènes qui en ont ne s'ouvrent plus (jusqu'à ce
        // qu'il revienne de la corbeille).
        const std::string warning = IsPrefab(path) ? "\n\nLes scènes qui ont des exemplaires de ce prefab ne pourront plus "
                                                     "s'ouvrir : les délier d'abord (inspecteur, « Délier »)."
                                                   : "";
        if (!Platform::AskYesNo(window, "Supprimer", "Envoyer « " + name + " » à la corbeille ?" + warning)) {
            return;
        }
        if (auto deleted = Platform::MoveToRecycleBin(path); !deleted) {
            Platform::ShowError(window, "Supprimer", deleted.error());
            return;
        }
        document.ForgetFile(path);
        if (m_interfaces) {
            m_interfaces->FileDeleted(path);
        }
        if (m_vegetation) {
            m_vegetation->FileDeleted(path);
        }
        if (m_materials) {
            m_materials->FileDeleted(engine, path);
        }
        if (m_graphs) {
            m_graphs->FileDeleted(path);
        }
        if (m_models) {
            m_models->FileDeleted(path);
        }
        m_sinceScan = ScanInterval; // relu à la prochaine frame
    }

    bool ContentBrowser::IsStartupScene(const Engine& engine, const std::filesystem::path& path) {
        const Project* project = engine.GetProject();
        return project && project->GetStartupScenePath().lexically_normal() == path.lexically_normal();
    }

    void ContentBrowser::SetStartupScene(Engine& engine, const std::filesystem::path& path) {
        Project* project = engine.GetProject();
        if (!project) {
            return;
        }
        // Chemin relatif au dossier des assets, comme dans le fichier : le projet sert aussi depuis bin/.
        const std::filesystem::path relative = path.lexically_normal().lexically_relative(project->assetsDirectory);
        if (relative.empty() || *relative.begin() == "..") {
            Platform::ShowError(engine.GetWindow(), "Scène de démarrage", "La scène doit être dans le dossier des assets.");
            return;
        }
        const std::filesystem::path previous = std::exchange(project->startupScene, relative);
        if (auto saved = ProjectFile::Save(*project); !saved) {
            project->startupScene = previous; // le fichier n'a pas changé : le projet en mémoire non plus
            Platform::ShowError(engine.GetWindow(), "Scène de démarrage", "Projet non enregistré : " + saved.error());
        }
    }

    void ContentBrowser::DrawRenameWindow(Engine& engine, SceneDocument& document) {
        if (m_renaming.empty()) {
            return;
        }
        UI::Context& ui = engine.GetUi();
        const Math::Vector2i screen = engine.GetWindow().GetSize();
        const float width = 400.0f;
        if (ui.BeginPanel("Renommer la scène", {(static_cast<float>(screen.x) - width) * 0.5f, static_cast<float>(screen.y) * 0.3f},
                          width)) {
            ui.TextDisabled(Platform::ToUtf8(m_renaming.filename()));
            // Entrée dans le champ valide aussi ; l'extension .scene.json est ajoutée d'office.
            const bool entered = ui.InputText("Nouveau nom", m_newName);
            ui.Separator();
            if ((ui.Button("Renommer") || entered) && Rename(engine, document, m_newName)) {
                m_renaming.clear();
            }
            ui.SameLine();
            if (ui.Button("Annuler")) {
                m_renaming.clear();
            }
        }
        ui.EndPanel();
    }

    bool ContentBrowser::Rename(Engine& engine, SceneDocument& document, const std::string& name) {
        const Window& window = engine.GetWindow();
        std::string fileName = name;
        if (fileName.ends_with(SceneExtension)) {
            fileName.resize(fileName.size() - SceneExtension.size());
        }
        // Caractères refusés par Windows dans un nom de fichier.
        if (!IsValidName(fileName)) {
            Platform::ShowError(window, "Renommer", "Nom invalide : il ne doit pas être vide ni contenir \\ / : * ? \" < > |");
            return false;
        }
        fileName += SceneExtension;
        const std::filesystem::path from = m_renaming;
        const std::filesystem::path to = from.parent_path() / Platform::PathFromUtf8(fileName);
        if (to.filename() == from.filename()) {
            return true; // rien à faire
        }
        std::error_code error;
        if (std::filesystem::exists(to, error)) {
            Platform::ShowError(window, "Renommer", "« " + fileName + " » existe déjà.");
            return false;
        }
        // Move met aussi à jour les changements de scène qui la désignent, la scène ouverte et celle de démarrage.
        return Move(engine, document, from, to);
    }
}
