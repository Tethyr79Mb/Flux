#include "Panels/MaterialLibrary.hpp"

#include "Panels/MaterialPanel.hpp"
#include "Panels/ModelMaterials.hpp"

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
        constexpr int ThumbnailSize = 96;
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

    void MaterialLibrary::SetTarget(const fs::path& model, std::string part) {
        m_targetModel = model;
        m_targetPart = std::move(part);
        Show();
    }

    bool MaterialLibrary::IsTarget(const fs::path& model, std::string_view part) const {
        return m_visible && m_targetPart == part && m_targetModel == model;
    }

    void MaterialLibrary::Show() {
        m_visible = true;
        m_focus = true;
    }

    // Les .fluxmat de Materiaux/, relus seulement s'ils ont changé ; vignettes à refaire si le matériau ou son image
    // est plus récent que la leur.
    void MaterialLibrary::Scan(Engine& engine) {
        const Project* project = engine.GetProject();
        if (!project) {
            m_entries.clear();
            return;
        }
        const fs::path root = project->assetsDirectory / LibraryFolder;
        const fs::path cache = project->file.parent_path() / "Cache" / "Vignettes";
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
                // Image retouchée sans que le matériau change : vignette refaite aussi.
                if (known->thumbnailReady && !known->colorImage.empty() && WriteTime(known->colorImage) > WriteTime(known->thumbnail)) {
                    known->thumbnailReady = false;
                }
                found.push_back(std::move(*known));
                continue;
            }
            entry.relative = Platform::ToGenericUtf8(entry.path.lexically_relative(project->assetsDirectory));
            entry.name = Platform::ToUtf8(entry.path.stem());
            const fs::path folder = entry.path.parent_path().lexically_relative(root);
            entry.category = folder == "." ? std::string() : Platform::ToGenericUtf8(folder);
            entry.thumbnail = cache / Platform::PathFromUtf8(entry.relative).replace_extension(".png");
            std::vector<std::uint8_t> bytes;
            if (Platform::ReadFileBytes(entry.path, bytes)) {
                if (const auto material = ParseLayeredMaterial(std::string(bytes.begin(), bytes.end()))) {
                    entry.surface = material->surface;
                    const auto colored = std::ranges::find_if(material->layers, [](const LayeredMaterialLayer& l) { return !l.colorImage.empty(); });
                    const LayeredMaterialLayer* layer = colored != material->layers.end() ? &*colored
                                                      : material->layers.empty()       ? nullptr
                                                                                        : &material->layers.front();
                    if (layer) {
                        entry.tint = layer->settings.tint;
                        if (!layer->colorImage.empty()) {
                            entry.colorImage = project->assetsDirectory / Platform::PathFromUtf8(layer->colorImage);
                        }
                    }
                }
            }
            const fs::file_time_type thumbnailTime = WriteTime(entry.thumbnail);
            entry.thumbnailReady = thumbnailTime != fs::file_time_type{} && thumbnailTime >= entry.time
                                && (entry.colorImage.empty() || thumbnailTime >= WriteTime(entry.colorImage));
            found.push_back(std::move(entry));
        }
        std::ranges::sort(found, [](const Entry& a, const Entry& b) {
            return std::tie(a.category, a.name) < std::tie(b.category, b.name);
        });
        m_entries = std::move(found);
    }

    MaterialLibrary::Thumbnail MaterialLibrary::MakeThumbnail(fs::path colorImage, Math::LinearColor tint, fs::path target) {
        ImageData thumbnail;
        thumbnail.size = {ThumbnailSize, ThumbnailSize};
        thumbnail.rgba.resize(static_cast<std::size_t>(ThumbnailSize * ThumbnailSize) * 4);
        std::optional<ImageData> source;
        if (!colorImage.empty()) {
            if (auto image = LoadImageFile(colorImage); image && image->size.x > 0 && image->size.y > 0) {
                source = std::move(*image);
            }
        }
        // Moyenne de chaque bloc de l'image (pas un pixel sur n : le grain d'une matière scintillerait), teinte appliquée
        // en linéaire comme au rendu.
        for (int y = 0; y < ThumbnailSize; ++y) {
            for (int x = 0; x < ThumbnailSize; ++x) {
                float color[3] = {1.0f, 1.0f, 1.0f};
                if (source) {
                    const int x0 = x * source->size.x / ThumbnailSize;
                    const int x1 = std::max(x0 + 1, (x + 1) * source->size.x / ThumbnailSize);
                    const int y0 = y * source->size.y / ThumbnailSize;
                    const int y1 = std::max(y0 + 1, (y + 1) * source->size.y / ThumbnailSize);
                    float sum[3] = {};
                    for (int sy = y0; sy < y1; ++sy) {
                        for (int sx = x0; sx < x1; ++sx) {
                            const std::size_t i = (static_cast<std::size_t>(sy) * static_cast<std::size_t>(source->size.x) + static_cast<std::size_t>(sx)) * 4;
                            for (int c = 0; c < 3; ++c) {
                                sum[c] += Math::LinearColor::SrgbToLinear(source->rgba[i + static_cast<std::size_t>(c)] / 255.0f);
                            }
                        }
                    }
                    const auto count = static_cast<float>((x1 - x0) * (y1 - y0));
                    for (int c = 0; c < 3; ++c) {
                        color[c] = sum[c] / count;
                    }
                }
                const float tinted[3] = {color[0] * tint.r, color[1] * tint.g, color[2] * tint.b};
                const std::size_t o = (static_cast<std::size_t>(y) * ThumbnailSize + static_cast<std::size_t>(x)) * 4;
                for (int c = 0; c < 3; ++c) {
                    const float srgb = Math::LinearColor::LinearToSrgb(std::clamp(tinted[c], 0.0f, 1.0f));
                    thumbnail.rgba[o + static_cast<std::size_t>(c)] = static_cast<std::uint8_t>(std::lround(srgb * 255.0f));
                }
                thumbnail.rgba[o + 3] = 255;
            }
        }
        const std::vector<std::uint8_t> png = EncodePng(thumbnail);
        std::error_code error;
        fs::create_directories(target.parent_path(), error);
        std::ofstream file(target, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
        return {std::move(target), !png.empty() && static_cast<bool>(file)};
    }

    void MaterialLibrary::UpdateThumbnails() {
        if (m_job.valid()) {
            if (m_job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                return;
            }
            const Thumbnail done = m_job.get();
            if (const auto entry = std::ranges::find(m_entries, done.path, &Entry::thumbnail); entry != m_entries.end()) {
                entry->thumbnailReady = true; // même raté : pas de nouvel essai avant que le matériau change
            }
            if (!done.written) {
                Log::Warning("bibliothèque de matériaux : vignette {} non écrite", Platform::ToUtf8(done.path));
            }
        }
        const auto next = std::ranges::find(m_entries, false, &Entry::thumbnailReady);
        if (next != m_entries.end()) {
            m_job = std::async(std::launch::async, &MaterialLibrary::MakeThumbnail, next->colorImage, next->tint, next->thumbnail);
        }
    }

    void MaterialLibrary::Assign(Engine& engine, const Entry& entry) {
        if (m_targetPart.empty()) {
            return;
        }
        ModelMaterials::Assign(engine, m_targetModel, m_targetPart, entry.relative);
        Log::Info("{} : « {} » -> {}", Platform::ToUtf8(m_targetModel.filename()), m_targetPart, entry.relative);
    }

    void MaterialLibrary::Update(Engine& engine) {
        if (!m_visible) {
            if (m_job.valid()) {
                UpdateThumbnails(); // laisse finir la vignette en cours
            }
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now - m_scanned >= ScanInterval) {
            m_scanned = now;
            Scan(engine);
        }
        UpdateThumbnails();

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
            if (m_targetPart.empty()) {
                ui.TextDisabled("Pour poser un matériau : « Bibliothèque » à côté d'une partie, dans « Matériaux du "
                                "modèle » (inspecteur ou visualiseur). Double-clic : ouvrir dans le panneau Matériau.");
            } else {
                ui.Text(std::format("Pose sur « {} » de {}", m_targetPart, Platform::ToUtf8(m_targetModel.filename())));
                ui.SameLine();
                if (ui.Button("Terminer")) {
                    m_targetPart.clear();
                    m_targetModel.clear();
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
                std::optional<UI::TextureInfo> image;
                if (entry.thumbnailReady && project) {
                    image = engine.GetRenderer().LoadTexture(entry.thumbnail);
                }
                const bool specified = entry.surface != SurfaceKind::Unspecified;
                ui.PushId(entry.relative);
                const UI::Context::TileResult tile =
                    ui.Tile(entry.name, UI::Icon::Image, specified ? SurfaceLabels[static_cast<std::size_t>(entry.surface)] : std::string_view{},
                            Math::LinearColor::FromSrgb8(70, 96, 140), entry.relative == m_selected, TileWidth, image ? &*image : nullptr);
                ui.SetItemTooltip(m_targetPart.empty() ? entry.relative : entry.relative + "\nClic : poser sur « " + m_targetPart + " »");
                if (tile.clicked) {
                    m_selected = entry.relative;
                    Assign(engine, entry);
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
