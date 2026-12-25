#include "Panels/MaterialLibrary.hpp"
#include "Panels/ThumbnailAtlas.hpp"

#include "Panels/MaterialPanel.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Core/Log.hpp>
#include <Flux/Core/Project.hpp>
#include <Flux/Platform/Filesystem.hpp>
#include <Flux/Platform/Window.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/UI/Context.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <format>
#include <fstream>
#include <optional>
#include <tuple>
#include <map>
#include <system_error>

namespace FluxEditor {
    using namespace Flux;
    namespace fs = std::filesystem;

    namespace {
        constexpr std::string_view PanelTitle = "Bibliothèque de matériaux";
        constexpr std::string_view LibraryFolder = "Materiaux";
        constexpr auto ScanInterval = std::chrono::seconds(2);
        constexpr std::array<std::string_view, static_cast<std::size_t>(SurfaceKind::Count)> SurfaceLabels{
            "Non précisée", "Métal", "Roche", "Terre", "Sable", "Glace", "Verre", "Béton", "Bois", "Plastique",
            "Caoutchouc", "Herbe", "Tissu"};

        fs::file_time_type WriteTime(const fs::path& path) {
            std::error_code error;
            const fs::file_time_type time = fs::last_write_time(path, error);
            return error ? fs::file_time_type{} : time;
        }

        bool Contains(std::string_view text, std::string_view search) {
            const auto lower = [](unsigned char c) { return std::tolower(c); };
            return std::ranges::search(text, search, {}, lower, lower).begin() != text.end();
        }
    }

    std::span<const std::string_view> MaterialLibrary::GetSurfaceLabels() {
        return SurfaceLabels;
    }

    void MaterialLibrary::SetTarget(std::string id, std::string label, AssignFunction assign) {
        m_targetId = std::move(id);
        m_targetLabel = std::move(label);
        m_assign = std::move(assign);
        Show();
    }

    bool MaterialLibrary::IsTarget(std::string_view id) const {
        return m_visible && !m_targetId.empty() && m_targetId == id;
    }

    void MaterialLibrary::Show() {
        m_visible = true;
        m_focus = true;
    }

    // Les .fluxmat de Materiaux/, relus seulement s'ils ont changé.
    void MaterialLibrary::Scan(Engine& engine) {
        const Project* project = engine.GetProject();
        if (!project) {
            m_entries.clear();
            return;
        }
        const fs::path root = project->assetsDirectory / LibraryFolder;
        std::vector<Entry> found;
        std::error_code error;
        for (auto it = fs::recursive_directory_iterator(root, error); !error && it != fs::recursive_directory_iterator();
             it.increment(error)) {
            if (!it->is_regular_file(error) || !MaterialPanel::IsMaterial(it->path())) {
                continue;
            }
            Entry entry;
            entry.path = it->path();
            entry.time = WriteTime(entry.path);
            const auto known = std::ranges::find(m_entries, entry.path, &Entry::path);
            if (known != m_entries.end() && known->time == entry.time) {
                found.push_back(std::move(*known));
                continue;
            }
            entry.relative = Platform::ToGenericUtf8(entry.path.lexically_relative(project->assetsDirectory));
            entry.name = Platform::ToUtf8(entry.path.stem());
            const fs::path folder = entry.path.parent_path().lexically_relative(root);
            entry.category = folder == "." ? std::string() : Platform::ToGenericUtf8(folder);
            std::vector<std::uint8_t> bytes;
            if (Platform::ReadFileBytes(entry.path, bytes)) {
                if (const auto material = ParseLayeredMaterial(std::string(bytes.begin(), bytes.end()))) {
                    entry.surface = material->surface;
                }
            }
            found.push_back(std::move(entry));
        }
        std::ranges::sort(found, [](const Entry& a, const Entry& b) {
            return std::tie(a.category, a.name) < std::tie(b.category, b.name);
        });
        m_entries = std::move(found);
    }

    void MaterialLibrary::Update(Engine& engine) {
        if (!m_visible) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now - m_scanned >= ScanInterval) {
            m_scanned = now;
            Scan(engine);
        }

        UI::Context& ui = engine.GetUi();
        if (!m_placed) {
            ui.DockPanelNextTo(PanelTitle, "Contenu");
            m_placed = true;
        }
        if (std::exchange(m_focus, false)) {
            ui.FocusPanel(PanelTitle);
        }
        bool open = true;
        const float screenWidth = static_cast<float>(engine.GetWindow().GetSize().x);
        ui.SetNextPanelIcon(UI::Icon::Image);
        if (ui.BeginPanel(PanelTitle, {std::max(316.0f, screenWidth - 752.0f), 300.0f}, 420.0f, 0.0f, &open)) {
            if (m_targetId.empty()) {
                ui.TextDisabled("Pour poser un matériau : « Bibliothèque » à côté d'une partie, dans « Matériaux du "
                                "modèle » ou « Matériaux de l'objet » (inspecteur, visualiseur). Double-clic : ouvrir dans "
                                "le panneau Matériau.");
            } else {
                ui.Text("Pose sur " + m_targetLabel);
                ui.SameLine();
                if (ui.Button("Terminer")) {
                    m_targetId.clear();
                    m_assign = {};
                }
                ui.SetItemTooltip("Un clic sur une vignette ne pose plus rien");
            }
            ui.SearchField("recherche", m_search, "Rechercher un matériau...");
            std::vector<std::string_view> filters{"Toutes les surfaces"};
            filters.insert(filters.end(), SurfaceLabels.begin(), SurfaceLabels.end());
            int filter = m_surfaceFilter + 1;
            if (ui.Choice("Surface", filter, filters)) {
                m_surfaceFilter = filter - 1;
            }
            if (m_entries.empty()) {
                ui.TextDisabled("Aucun matériau dans Materiaux/. Contenu > clic droit > « Nouveau matériau ».");
            }
            const Project* project = engine.GetProject();
            constexpr float TileWidth = 84.0f;
            const float spacing = ui.GetStyle().itemSpacing;
            std::string_view category = "\x01"; // aucune encore
            int column = 0;
            int columns = 1;
            for (const Entry& entry : m_entries) {
                if (m_surfaceFilter >= 0 && entry.surface != static_cast<SurfaceKind>(m_surfaceFilter)) {
                    continue;
                }
                if (!m_search.empty() && !Contains(entry.name, m_search) && !Contains(entry.category, m_search)) {
                    continue;
                }
                if (entry.category != category) {
                    category = entry.category;
                    ui.Separator();
                    ui.TextDisabled(category.empty() ? std::string("Général") : std::string(category));
                    columns = std::max(1, static_cast<int>((ui.GetAvailableWidth() + spacing) / (TileWidth + spacing)));
                    column = 0;
                }
                if (column++ % columns != 0) {
                    ui.SameLine();
                }
                // Sphère qui porte le matériau, dessinée hors écran (ModelThumbnails) puis gardée sur le disque.
                const UI::TextureInfo* image = project && m_thumbnails ? m_thumbnails->GetMaterial(entry.path) : nullptr;
                const bool specified = entry.surface != SurfaceKind::Unspecified;
                ui.PushId(entry.relative);
                const UI::Context::TileResult tile =
                    ui.Tile(entry.name, UI::Icon::Image, specified ? SurfaceLabels[static_cast<std::size_t>(entry.surface)] : std::string_view{},
                            Math::LinearColor::FromSrgb8(70, 96, 140), entry.relative == m_selected, TileWidth, image);
                ui.SetItemTooltip(m_targetId.empty() ? entry.relative : entry.relative + "\nClic : poser sur " + m_targetLabel);
                if (tile.clicked) {
                    m_selected = entry.relative;
                    if (!m_targetId.empty() && m_assign) {
                        m_assign(engine, entry.relative);
                    }
                }
                if (tile.doubleClicked && m_materials) {
                    m_materials->Open(engine, entry.path);
                }
                ui.PopId();
            }
        }
        ui.EndPanel();
        if (!open) {
            m_visible = false;
        }
    }
}
