// Outil de Claude pour le visualiseur de modèles : ouvrir un modèle, régler l'éclairage et la caméra de l'aperçu, lire
// ce que montre le panneau « Modèle ». La capture se fait ensuite avec screenshot, comme pour la scène.
#include "Mcp/EditorTools.hpp"

#include "Mcp/McpServer.hpp"
#include "Panels/ModelViewer.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Core/Project.hpp>
#include <Flux/Platform/Filesystem.hpp>

#include <format>
#include <numbers>
#include <optional>
#include <string>

namespace FluxEditor {
    using namespace Flux;
    using Json = nlohmann::json;

    namespace {
        template <typename T>
        std::optional<T> Optional(const Json& arguments, const char* key) {
            if (const auto found = arguments.find(key); found != arguments.end() && !found->is_null()) {
                return found->get<T>();
            }
            return std::nullopt;
        }

        Json Number(const char* description) {
            return {{"type", "number"}, {"description", description}};
        }
    }

    void RegisterModelTools(McpServer& server, EditorToolContext& context, ModelViewer& viewer) {
        Engine& engine = context.engine;
        server.AddTool({
            .name = "model_viewer",
            .description = "Visualiseur de modèles (onglet au-dessus de la vue, sa propre scène : sol, ciel de studio, "
                           "soleil). file : ouvre ce .glb/.gltf et l'affiche ; show_scene : revient à la scène. Les autres "
                           "champs, facultatifs, règlent l'aperçu affiché (éclairage commun à tous les modèles ouverts ; "
                           "caméra en orbite, angles en degrés). Rend ce que montre le panneau Modèle. Puis screenshot.",
            .inputSchema = {{"type", "object"},
                            {"properties",
                             {{"file", {{"type", "string"}, {"description", "chemin relatif aux assets"}}},
                              {"show_scene", {{"type", "boolean"}}},
                              {"studio", {{"type", "boolean"}, {"description", "false : ciel de la scène ouverte"}}},
                              {"luminance", Number("cd/m² du blanc du studio")},
                              {"ambient", Number("lumière et reflets du studio, 1 : comme en vrai")},
                              {"sun_elevation", Number("degrés")},
                              {"sun_azimuth", Number("degrés")},
                              {"sun_illuminance", Number("lux")},
                              {"exposure", Number("stops sur l'exposition automatique")},
                              {"ground", {{"type", "boolean"}}},
                              {"frame", {{"type", "boolean"}, {"description", "recadre tout le modèle d'abord"}}},
                              {"yaw", Number("degrés, 0 regarde vers -z")},
                              {"pitch", Number("degrés, négatif : vu d'au-dessus")},
                              {"distance", Number("mètres du centre visé")}}}},
            .run = [&engine, &viewer](const Json& arguments) -> McpOutcome {
                if (const std::optional<std::string> file = Optional<std::string>(arguments, "file")) {
                    const Project* project = engine.GetProject();
                    if (!project) {
                        return McpToolResult::Error("aucun projet ouvert");
                    }
                    const std::filesystem::path relative = Platform::PathFromUtf8(*file).lexically_normal();
                    if (relative.empty() || relative.has_root_path() || *relative.begin() == ".."
                        || !ModelViewer::IsModel(relative)) {
                        return McpToolResult::Error(std::format("« {} » : .glb ou .gltf relatif aux assets attendu", *file));
                    }
                    const std::filesystem::path path = project->assetsDirectory / relative;
                    std::error_code error;
                    if (!std::filesystem::is_regular_file(path, error)) {
                        return McpToolResult::Error(std::format("« {} » introuvable", *file));
                    }
                    viewer.Open(engine, path);
                }
                if (Optional<bool>(arguments, "show_scene").value_or(false)) {
                    viewer.ShowScene();
                    return McpToolResult::Text(viewer.Describe());
                }
                ModelViewer::Lighting lighting = viewer.GetLighting();
                lighting.studio = Optional<bool>(arguments, "studio").value_or(lighting.studio);
                lighting.luminance = Optional<float>(arguments, "luminance").value_or(lighting.luminance);
                lighting.ambient = Optional<float>(arguments, "ambient").value_or(lighting.ambient);
                lighting.sunElevation = Optional<float>(arguments, "sun_elevation").value_or(lighting.sunElevation);
                lighting.sunAzimuth = Optional<float>(arguments, "sun_azimuth").value_or(lighting.sunAzimuth);
                lighting.sunIlluminance = Optional<float>(arguments, "sun_illuminance").value_or(lighting.sunIlluminance);
                lighting.exposure = Optional<float>(arguments, "exposure").value_or(lighting.exposure);
                lighting.ground = Optional<bool>(arguments, "ground").value_or(lighting.ground);
                viewer.SetLighting(lighting);
                constexpr float Radians = std::numbers::pi_v<float> / 180.0f;
                const std::optional<float> yaw = Optional<float>(arguments, "yaw");
                const std::optional<float> pitch = Optional<float>(arguments, "pitch");
                viewer.SetOrbit(Optional<bool>(arguments, "frame").value_or(false),
                                yaw ? std::optional<float>(*yaw * Radians) : std::nullopt,
                                pitch ? std::optional<float>(*pitch * Radians) : std::nullopt,
                                Optional<double>(arguments, "distance"));
                return McpToolResult::Text(viewer.Describe());
            },
        });
    }
}
