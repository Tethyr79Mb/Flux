#include "Panels/ModelMaterials.hpp"

#include "Panels/AssetPicker.hpp"
#include "Panels/MaterialLibrary.hpp"
#include "Panels/MaterialPanel.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Core/Log.hpp>
#include <Flux/Core/Project.hpp>
#include <Flux/Platform/Dialogs.hpp>
#include <Flux/Platform/Filesystem.hpp>
#include <Flux/Scene/SceneSerializer.hpp>
#include <Flux/UI/Context.hpp>

#include <algorithm>
#include <format>
#include <cstdint>
#include <optional>
#include <system_error>
#include <utility>
#include <vector>

namespace FluxEditor {
    using namespace Flux;

    void ModelMaterials::Reload(const std::filesystem::path& listPath) {
        const auto now = std::chrono::steady_clock::now();
        if (m_path == listPath && now - m_checked < std::chrono::seconds(1)) {
            return;
        }
        m_checked = now;
        std::error_code error;
        const std::filesystem::file_time_type time = std::filesystem::last_write_time(listPath, error);
        if (m_path == listPath && time == m_time) {
            return;
        }
        m_path = listPath;
        m_time = time;
        m_list.clear();
        std::vector<std::uint8_t> bytes;
        if (!error && Platform::ReadFileBytes(listPath, bytes)) {
            if (auto list = ParseMaterialList(std::string(bytes.begin(), bytes.end()))) {
                m_list = std::move(*list);
            } else {
                Log::Warning("{} : {}", Platform::ToUtf8(listPath.filename()), list.error());
            }
        }
    }

    void ModelMaterials::Draw(Engine& engine, const std::filesystem::path& model, std::span<const std::string> names,
                              bool readOnly, MaterialPanel* materials) {
        UI::Context& ui = engine.GetUi();
        const Project* project = engine.GetProject();
        if (!project) {
            return;
        }
        const std::filesystem::path listPath = GetMaterialListPath(model);
        Reload(listPath);
        ui.TextDisabled("Un matériau multicouche (.fluxmat) par matériau du modèle. Réglage du fichier du modèle : "
                        "tous les objets qui le montrent suivent, dans toutes les scènes (pas d'annulation par Ctrl+Z).");
        bool changed = false;
        std::optional<std::string> opened;
        ui.BeginDisabled(readOnly);
        for (const std::string& name : names) {
            ui.PushId(name);
            const auto entry = std::ranges::find(m_list, name, &std::pair<std::string, std::string>::first);
            std::string text = entry != m_list.end() ? entry->second : std::string();
            bool browse = false;
            bool edited = ui.InputTextBrowse(name, text, browse);
            if (browse) {
                if (std::optional<std::string> chosen = ChooseAsset(engine, AssetType::Material, text)) {
                    text = std::move(*chosen);
                    edited = true;
                }
            }
            ui.SetItemTooltip("Vide : le matériau du modèle tel qu'exporté de Blender");
            if (m_library) {
                ui.SameLine();
                const std::string id = "modèle:" + Platform::ToGenericUtf8(model) + "#" + name;
                const bool target = m_library->IsTarget(id);
                if (ui.Button(target ? "Bibliothèque *" : "Bibliothèque")) {
                    m_library->SetTarget(id, std::format("« {} » du modèle {} (tous ses objets)", name, Platform::ToUtf8(model.filename())),
                                         [model, name](Engine& e, const std::string& file) { Assign(e, model, name, file); });
                }
                ui.SetItemTooltip(target ? "Le prochain matériau cliqué dans la bibliothèque va sur cette partie"
                                         : "Choisir le matériau de cette partie dans la bibliothèque");
                if (target) {
                    m_checked = {}; // la bibliothèque peut réécrire la liste : relue à la prochaine image
                }
            }
            if (edited && text != (entry != m_list.end() ? entry->second : std::string())) {
                if (text.empty()) {
                    m_list.erase(entry);
                } else if (entry != m_list.end()) {
                    entry->second = text;
                } else {
                    m_list.emplace_back(name, text);
                }
                changed = true;
            } else if (!text.empty() && materials && ui.Button("Modifier")) {
                opened = text;
            }
            ui.PopId();
        }
        ui.EndDisabled();
        if (changed) {
            // Liste vide : le fichier disparaît, le modèle redevient celui de Blender.
            std::error_code error;
            if (m_list.empty()) {
                std::filesystem::remove(listPath, error);
            } else if (auto written = SceneSerializer::WriteFile(listPath, SerializeMaterialList(m_list)); !written) {
                Platform::ShowError(engine.GetWindow(), "Matériaux du modèle", written.error());
            }
            m_time = std::filesystem::last_write_time(listPath, error);
        }
        if (opened && materials) {
            materials->Open(engine, project->assetsDirectory / Platform::PathFromUtf8(*opened));
        }
    }

    void ModelMaterials::Assign(Engine& engine, const std::filesystem::path& model, const std::string& part, const std::string& file) {
        const std::filesystem::path listPath = GetMaterialListPath(model);
        MaterialList list;
        std::vector<std::uint8_t> bytes;
        if (Platform::ReadFileBytes(listPath, bytes)) {
            auto read = ParseMaterialList(std::string(bytes.begin(), bytes.end()));
            if (!read) {
                // Ne pas écraser une liste écrite à la main qui ne se lit plus.
                Platform::ShowError(engine.GetWindow(), "Matériaux du modèle", Platform::ToUtf8(listPath.filename()) + " : " + read.error());
                return;
            }
            list = std::move(*read);
        }
        const auto entry = std::ranges::find(list, part, &std::pair<std::string, std::string>::first);
        if (entry != list.end()) {
            entry->second = file;
        } else {
            list.emplace_back(part, file);
        }
        if (auto written = SceneSerializer::WriteFile(listPath, SerializeMaterialList(list)); !written) {
            Platform::ShowError(engine.GetWindow(), "Matériaux du modèle", written.error());
        }
    }
}
