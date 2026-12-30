#include "Document/GameBuild.hpp"

#include "Document/SourceFinder.hpp"
#include "Graph/GraphEditor.hpp"
#include "Panels/SceneEditor.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Core/Log.hpp>
#include <Flux/Platform/Filesystem.hpp>
#include <Flux/Scene/SceneSerializer.hpp>
#include <Flux/UI/Context.hpp>

#include <chrono>
#include <string_view>
#include <vector>

namespace FluxEditor {
    using namespace Flux;

    namespace {
        // Ce qui compte dans la sortie de la compilation : les lignes d'erreur (MSVC, Ninja), à défaut la fin.
        void LogBuildOutput(std::string_view output) {
            std::vector<std::string_view> lines;
            std::vector<std::string_view> errors;
            for (std::size_t start = 0; start < output.size();) {
                std::size_t end = output.find('\n', start);
                end = end == std::string_view::npos ? output.size() : end;
                std::string_view line = output.substr(start, end - start);
                if (!line.empty() && line.back() == '\r') {
                    line.remove_suffix(1);
                }
                if (!line.empty()) {
                    lines.push_back(line);
                    if (line.contains(": error") || line.contains(": erreur") || line.contains("fatal error")
                        || line.contains("erreur irrécupérable") || line.starts_with("FAILED")) {
                        errors.push_back(line);
                    }
                }
                start = end + 1;
            }
            const std::vector<std::string_view>& shown = errors.empty() ? lines : errors;
            constexpr std::size_t MaxLines = 20;
            const std::size_t first = errors.empty() && shown.size() > MaxLines ? shown.size() - MaxLines : 0;
            for (std::size_t i = first; i < shown.size() && i < first + MaxLines; ++i) {
                Log::Error("{}", shown[i]);
            }
            if (!errors.empty() && errors.size() > MaxLines) {
                Log::Error("... et {} autres erreurs", errors.size() - MaxLines);
            }
        }
    }

    GameBuild::~GameBuild() {
        m_graphs.ReleaseGame();
    }

    std::expected<void, std::string> GameBuild::Load(Engine& engine, const std::filesystem::path& path) {
        // Copie fantôme : la DLL d'origine reste libre pour être recompilée pendant que l'éditeur tourne.
        auto module = GameModule::Load(path, GameModule::LoadMode::ShadowCopy);
        if (!module) {
            return std::unexpected(module.error());
        }
        m_path = path;
        m_module = std::move(*module);
        m_module.Register(engine);
        return {};
    }

    void GameBuild::Rebuild() {
        if (m_build.valid()) {
            return;
        }
        Log::Info("recompilation du jeu...");
        m_build = std::async(std::launch::async, [] { return BuildTools::BuildTarget("GameModule"); });
    }

    void GameBuild::Update(Engine& engine, bool playing) {
        if (m_build.valid() && m_build.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            const BuildTools::BuildResult result = m_build.get();
            if (!result.ok) {
                Log::Error("recompilation du jeu échouée :");
                LogBuildOutput(result.output);
                return;
            }
            m_reloadPending = true;
        }
        // Pas pendant le jeu : la scène jouée n'est qu'une copie, et ses systèmes tournent.
        if (m_reloadPending && !playing) {
            m_reloadPending = false;
            Reload(engine);
        }
    }

    void GameBuild::Reload(Engine& engine) {
        // Nouvelle DLL chargée d'abord : refusée (en-têtes du moteur changés), l'ancienne reste en place.
        auto module = GameModule::Load(m_path, GameModule::LoadMode::ShadowCopy);
        if (!module) {
            Log::Error("module du jeu recompilé non chargé : {}", module.error());
            return;
        }
        // La scène passe par le texte : l'ancien module la vide en partant (le code de ses composants part avec lui).
        // Identifiants gardés : la sélection et l'historique d'annulation restent valables.
        const std::string scene = SceneSerializer::SaveToString(engine.GetScene(), engine.GetComponents(),
                                                                engine.GetPrefabReader());
        m_graphs.ReleaseGame();
        m_module = std::move(*module);
        m_module.Register(engine);
        m_graphs.RestoreGame(engine);
        if (auto loaded = SceneSerializer::LoadFromString(engine.GetScene(), engine.GetComponents(), scene,
                                                          engine.GetPrefabReader());
            !loaded) {
            Log::Error("scène non relue après le rechargement du jeu : {}", loaded.error());
            return;
        }
        Log::Info("jeu recompilé et rechargé");
    }

    void GameBuild::DrawToolBarItems(Engine& engine, const SceneEditor& sceneEditor, bool playing) {
        UI::Context& ui = engine.GetUi();
        ui.BeginDisabled(m_build.valid() || playing);
        if (ui.MenuBarButton("##recompiler", m_build.valid(), UI::Icon::Build)) {
            Rebuild();
        }
        ui.SetItemTooltip(m_build.valid() ? "Recompilation du jeu en cours..."
                          : playing       ? "Recompiler le jeu : arrêter le jeu d'abord"
                                          : "Recompiler le jeu et le recharger sans quitter l'éditeur");
        ui.EndDisabled();

        const std::string& component = sceneEditor.GetInspectedComponent();
        ui.BeginDisabled(component.empty());
        if (ui.MenuBarButton("##code", false, UI::Icon::Code)) {
            if (const auto source = FindComponentSource(BuildTools::GetSourceDirectory(), component)) {
                if (!BuildTools::OpenInVisualStudio(source->file, source->line)) {
                    Log::Error("Visual Studio non lancé pour {}", Platform::ToUtf8(source->file));
                }
            } else {
                Log::Warning("code du composant « {} » introuvable dans les sources", component);
            }
        }
        ui.SetItemTooltip(component.empty() ? "Ouvrir le code d'un composant : sélectionner un objet"
                                            : "Ouvrir le code du composant « " + component + " » dans Visual Studio");
        ui.EndDisabled();
    }
}
