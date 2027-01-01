#include "Core/EnginePanel.hpp"

#include "Flux/Graphics/Camera.hpp"
#include "Flux/Graphics/FlyCameraController.hpp"
#include "Flux/Platform/Memory.hpp"
#include "Flux/UI/Context.hpp"
#include "Core/Measurements.hpp"
#include "Scene/Photometry.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <string>
#include <utility>

namespace Flux {
    namespace {
        std::string FormatCost(double milliseconds) {
            return milliseconds < 0.0 ? std::string("?") : std::format("{:.2f} ms", milliseconds);
        }

        std::string FormatMegabytes(std::uint64_t bytes) {
            return std::format("{:.0f} Mo", static_cast<double>(bytes) / (1024.0 * 1024.0));
        }

        // Durée d'un relevé lancé depuis le panneau Moteur.
        constexpr double MeasureSeconds = 10.0;

        // En EV100, comme les bornes du Ciel (Photometry::ExposureFromEv100 à l'envers).
        float ExposureToEv100(float exposure) {
            return std::log2(Photometry::NitsPerUnit / (1.2f * std::max(exposure, 1.0e-12f)));
        }
    }

    void DrawEnginePanel(UI::Context& ui, Renderer& renderer, const FrameStats& stats, MeasureRecorder& measures,
                         Camera& camera, FlyCameraController* controller) {
        if (ui.BeginPanel("Moteur", {8.0f, 8.0f}, 360.0f)) {
            renderer.RequestDetailedTimings();
            // Le relevé écrit toutes ces mesures dans un fichier (Mesures/ à côté de l'exécutable).
            if (measures.IsRecording()) {
                ui.LabelText("Enregistrement", std::format("encore {:.0f} s", std::ceil(measures.GetRemainingSeconds())));
            } else if (ui.Button("Enregistrer les mesures (10 s)")) {
                measures.Start(MeasureSeconds);
            }
            // Toujours visible : la cadence et qui la mène. Lecture : si « Attente écran » domine alors que le GPU
            // travaille peu, la cadence vient de l'extérieur (V-Sync, pilote) ; si le GPU est long, c'est le
            // dessin ; sinon, le CPU. Le détail est replié en sections, pour tenir dans l'écran.
            DrawFrameChart(ui, stats.GetHistory(), {.total = stats.GetFrameMilliseconds(),
                                                    .cpu = stats.Get(UpdateCost) + stats.Get(PrepareCost) + stats.Get(RecordCost),
                                                    .gpu = stats.Get(GpuCost)});
            ui.LabelText("Images/s", std::format("{:.0f} ({:.2f} ms)", stats.GetFps(), stats.GetFrameMilliseconds()));
            // Moins de 60 : la machine ne suit plus, le jeu ralentit (au plus 4 pas par image).
            ui.LabelText("Pas de simulation/s", std::format("{:.0f}", stats.GetStepsPerSecond()));
            ui.LabelText("Pire image (10 s)", std::format("{:.1f} ms", stats.GetWorstMilliseconds()));
            ui.LabelText("CPU màj + rendu", std::format("{:.2f} + {:.2f} ms (jeu {:.2f})", stats.Get(UpdateCost),
                                                        stats.Get(PrepareCost) + stats.Get(RecordCost), stats.Get(GameCost)));
            ui.LabelText("Attente", std::format("GPU {:.2f}, écran {:.2f} ms", stats.Get(WaitGpuCost), stats.Get(WaitImageCost)));
            // Images obtenues du pilote : avec la V-Sync, chacune au-delà de 2 ajoute une période d'écran de retard.
            ui.LabelText("Présentation", std::format("{}, {} images", renderer.GetPresentModeName(), renderer.GetSwapchainImageCount()));
            // Ce qui tourne vraiment : FSR 4.1 ou son repli 3.1 (choix de la DLL selon le GPU), ou Natif.
            const std::string_view upscaler = renderer.GetActiveUpscaler();
            ui.LabelText("Mise à l'échelle", upscaler.empty() ? std::string_view("Natif") : upscaler);

            // Une ligne par passe du graphe de rendu ; ses étapes à part, repliées (une vingtaine de lignes).
            ui.LabelText("GPU", FormatCost(stats.Get(GpuCost)));
            double longestPass = 0.0;
            for (const FrameStats::Row& row : stats.GetGpu()) {
                longestPass = std::max(longestPass, row.average);
            }
            if (ui.CollapsingHeader("Temps du GPU")) {
                for (const FrameStats::Row& row : stats.GetGpu()) {
                    if (!row.step) {
                        DrawCostBar(ui, row.name, row.average, longestPass, CostKind::Gpu);
                    }
                }
            }
            if (ui.CollapsingHeader("Étapes du GPU", false)) {
                // Les passes d'une seule étape n'ont rien à détailler.
                const auto rows = stats.GetGpu();
                for (std::size_t i = 0; i < rows.size(); ++i) {
                    const bool hasSteps = i + 1 < rows.size() && rows[i + 1].step;
                    if (rows[i].step || hasSteps) {
                        DrawCostBar(ui, rows[i].step ? std::format("  {}", rows[i].name) : std::string(rows[i].name),
                                    rows[i].average, longestPass, CostKind::Gpu);
                    }
                }
            }

            // Pourquoi le GPU s'arrête : il travaille tout le temps quand c'est lui qui limite la cadence.
            if (ui.CollapsingHeader("Arrêts du GPU")) {
                const double idle = stats.Get(IdleCost);
                const double period = stats.Get(IdlePeriodCost);
                if (idle < 0.0) {
                    ui.LabelText("À l'arrêt", "? (horloges non reliées)");
                } else {
                    ui.LabelText("À l'arrêt", std::format("{:.2f} ms ({:.0f} %)", idle, period > 0.0 ? 100.0 * idle / period : 0.0));
                    for (std::size_t i = 0; i < GpuIdleCauseCount; ++i) {
                        DrawCostBar(ui, GpuIdleCauseLabels[i], stats.GetIdle(i), idle, CostKind::Gpu);
                    }
                    ui.LabelText("Dessin attend les calculs", FormatCost(stats.Get(GraphicsWaitCost)));
                }
            }

            // Préparation du rendu, par partie : où partent les millisecondes avant l'enregistrement.
            if (ui.CollapsingHeader("Préparation (CPU)", false)) {
                ui.LabelText("Total", std::format("{:.3f} ms", stats.Get(PrepareCost)));
                constexpr std::array<std::pair<const char*, Cost>, 5> Parts{{{"Ciel et exposition", PrepareSkyCost},
                                                                             {"Entités", PrepareEntitiesCost},
                                                                             {"Sol des planètes", PrepareGroundCost},
                                                                             {"Arbres", PrepareTreesCost},
                                                                             {"Envois et lots", PrepareUploadsCost}}};
                double longest = 0.0;
                for (const auto& [name, cost] : Parts) {
                    longest = std::max(longest, stats.Get(cost));
                }
                for (const auto& [name, cost] : Parts) {
                    DrawCostBar(ui, name, stats.Get(cost), longest, CostKind::Cpu, 3);
                }
            }

            // Temps CPU d'enregistrement de chaque passe (moyenne glissante), sur le fil qui l'a faite : la somme dépasse
            // « rendu » quand plusieurs fils enregistrent en même temps.
            if (ui.CollapsingHeader("Enregistrement (CPU)", false)) {
                bool parallel = renderer.IsParallelRecording();
                if (ui.Checkbox("Rendu sur plusieurs fils", parallel)) {
                    renderer.SetParallelRecording(parallel);
                }
                if (parallel) {
                    ui.LabelText("Fils", renderer.IsUsingWorkers() ? "pris (le CPU limite l'image)"
                                                                  : "laissés (le CPU attend le GPU)");
                }
                const RenderTimings& render = renderer.GetTimings();
                ui.LabelText("Listes de commandes", std::format("{}", render.recordLists));
                double longest = 0.0;
                for (const RenderPassTiming& pass : render.gpu) {
                    longest = pass.step ? longest : std::max(longest, pass.cpuMilliseconds);
                }
                for (const RenderPassTiming& pass : render.gpu) {
                    if (!pass.step && pass.cpuMilliseconds >= 0.0) {
                        DrawCostBar(ui, pass.name, pass.cpuMilliseconds, longest, CostKind::Cpu, 3);
                    }
                }
            }

            if (ui.CollapsingHeader("Scène", false)) {
                if (renderer.HasAsyncCompute()) {
                    bool async = renderer.IsAsyncCompute();
                    if (ui.Checkbox("Calculs pendant le dessin (file de calcul)", async)) {
                        renderer.SetAsyncCompute(async);
                    }
                }
                // V-Sync et anticrénelage : dans Fichier > Paramètres (le panneau garde la mesure).
                bool occlusion = renderer.IsOcclusionCullingEnabled();
                if (ui.Checkbox("Objets cachés écartés", occlusion)) {
                    renderer.SetOcclusionCulling(occlusion);
                }
                bool geometryOnly = renderer.IsGroundGeometryOnly();
                if (ui.Checkbox("Sol et herbe sans pixels (mesure)", geometryOnly)) {
                    renderer.SetGroundGeometryOnly(geometryOnly);
                }
                bool lightShadowGround = renderer.IsLightShadowGround();
                if (ui.Checkbox("Sol allégé dans les ombres", lightShadowGround)) {
                    renderer.SetLightShadowGround(lightShadowGround);
                }
                bool cascades = renderer.IsShowingShadowCascades();
                if (ui.Checkbox("Cartes d'ombre en couleur", cascades)) {
                    renderer.SetShowShadowCascades(cascades);
                }
                if (!renderer.GetActiveUpscaler().empty()) {
                    // 0 : comme sans FSR ; 1 : tout le biais conseillé par AMD.
                    TextureDetail detail = renderer.GetTextureDetail();
                    bool changed = ui.DragFloat("Finesse des couleurs (FSR)", detail.color, 0.01f, 0.0, 1.0);
                    changed |= ui.DragFloat("Finesse des reliefs (FSR)", detail.relief, 0.01f, 0.0, 1.0);
                    if (changed) {
                        renderer.SetTextureDetail(detail);
                    }
                }
                int gbufferView = static_cast<int>(renderer.GetGBufferView());
                if (ui.Choice("G-buffer des objets", gbufferView, GBufferViewLabels)) {
                    renderer.SetGBufferView(static_cast<GBufferView>(gbufferView));
                }
                const RenderTimings& render = renderer.GetTimings();
                if (render.rayTracing) {
                    bool rays = renderer.IsRayTracingShadows();
                    if (ui.Checkbox("Ombres des objets en rayons", rays)) {
                        renderer.SetRayTracedShadows(rays);
                    }
                    bool reflections = renderer.IsRayTracingReflections();
                    if (ui.Checkbox("Reflets en rayons", reflections)) {
                        renderer.SetRayTracedReflections(reflections);
                    }
                }
                const float ev100 = ExposureToEv100(render.exposure);
                ui.LabelText("Exposition", render.sceneLuminance > 0.0f
                                               ? std::format("EV100 {:.1f} (luminance mesurée {:.3g} cd/m²)", ev100,
                                                             render.sceneLuminance * Photometry::NitsPerUnit)
                                               : std::format("EV100 {:.1f} (rien de mesurable)", ev100));
                ui.LabelText("Objets testés", std::format("{} dont {} cachés", render.occlusionTested, render.occlusionHidden));
                ui.LabelText("Paquets des modèles", render.modelMeshShaders
                                                        ? std::format("{} dont {} dessinés", render.modelMeshlets,
                                                                      render.modelMeshletsDrawn)
                                                        : std::string("par les sommets"));
                // Étape 1 du ray tracing : les structures seules (rien à l'écran), leur coût GPU dans « ray tracing ».
                ui.LabelText("Ray tracing", render.rayTracing
                                                ? std::format("{} instances, {} modèles (+{} construits, {} en attente)",
                                                              render.rayInstances, render.rayModels, render.rayModelsBuilt,
                                                              render.rayModelsWaiting)
                                                : std::string("non (GPU sans ray tracing)"));
                if (render.rayTracing) {
                    ui.LabelText("  mémoire", std::format("{} modèles, {} scène", FormatMegabytes(render.rayModelBytes),
                                                          FormatMegabytes(render.raySceneBytes)));
                }
                if (render.modelsLoading > 0) {
                    ui.LabelText("Modèles en chargement", std::format("{}", render.modelsLoading));
                }
                ui.LabelText("Tuiles de planète", std::format("{} ({} eau), {}/{} gardées", render.planetTiles,
                                                              render.planetOceanTiles, render.planetStoredTiles,
                                                              render.planetTileCapacity));
                ui.LabelText("Sol dessiné par", render.groundMeshThreads > 0
                                                     ? std::format("mesh shaders ({} threads)", render.groundMeshThreads)
                                                     : std::string("sommets"));
                // Par cascade proche (6, 20, 60, 200 m) ; 0 : cascade gardée à cette image.
                ui.LabelText("Sol des ombres : tuiles", std::format("{}, {}, {}, {}", render.shadowTiles[0], render.shadowTiles[1],
                                                                    render.shadowTiles[2], render.shadowTiles[3]));
                ui.LabelText("  triangles", std::format("{}, {}, {}, {}", render.shadowTriangles[0], render.shadowTriangles[1],
                                                        render.shadowTriangles[2], render.shadowTriangles[3]));
                ui.LabelText("Herbe", std::format("{} tuiles, par {}", render.grassTiles,
                                                  render.grassMeshShaders ? "mesh shaders" : "les sommets"));
                if (render.lawnPatches > 0) {
                    ui.LabelText("Pelouse (essai)", std::format("{} carrés, {:.2f} M de triangles", render.lawnPatches,
                                                                 static_cast<double>(render.lawnTriangles) * 1.0e-6));
                }
                ui.LabelText("Arbres", std::format("{} près, {} simplifiés, {} loin", render.trees[0], render.trees[1], render.trees[2]));
                ui.LabelText("  cachés", std::format("{}", render.hiddenTrees));
                ui.LabelText("  ombres, plaines", std::format("{}, {} (+{} à semer, {} d'avance)", render.shadowTrees,
                                                             render.treePlains, render.pendingTreePlains, render.aheadTreePlains));
            }

            // RAM utilisée : présente en RAM en ce moment, bibliothèques partagées comprises (le Gestionnaire des
            // tâches montre la part privée, plus petite) ; réservée : promise au processus, même pas encore
            // touchée (pilote compris). GPU : ce que le rendu a demandé au pilote, en mémoire vidéo et en RAM.
            if (ui.CollapsingHeader("Mémoire", false)) {
                const Platform::ProcessMemory memory = Platform::GetProcessMemory();
                const auto [gpuDevice, gpuHost] = renderer.GetGpuMemory();
                ui.LabelText("RAM", std::format("{} (réservée {})", FormatMegabytes(memory.workingSet),
                                                FormatMegabytes(memory.privateBytes)));
                ui.LabelText("Mémoire vidéo", std::format("{} (+ {} en RAM)", FormatMegabytes(gpuDevice), FormatMegabytes(gpuHost)));
            }

            if (controller && ui.CollapsingHeader("Caméra", false)) {
                controller->DrawFields(ui, camera);
            }
        }
        ui.EndPanel();
    }

    std::string DescribeEngineStats(const Renderer& renderer, const FrameStats& stats) {
        using Json = nlohmann::ordered_json;
        const RenderTimings& render = renderer.GetTimings();
        Json json;
        json["fps"] = stats.GetFps();
        json["stepsPerSecond"] = stats.GetStepsPerSecond();
        json["frameMs"] = stats.GetFrameMilliseconds();
        json["worstFrameMs"] = stats.GetWorstMilliseconds();
        json["cpu"] = {{"updateMs", stats.Get(UpdateCost)},
                       {"gameMs", stats.Get(GameCost)},
                       {"prepareMs", stats.Get(PrepareCost)},
                       {"prepareParts", {{"skyMs", stats.Get(PrepareSkyCost)},
                                         {"entitiesMs", stats.Get(PrepareEntitiesCost)},
                                         {"groundMs", stats.Get(PrepareGroundCost)},
                                         {"treesMs", stats.Get(PrepareTreesCost)},
                                         {"uploadsMs", stats.Get(PrepareUploadsCost)}}},
                       {"recordMs", stats.Get(RecordCost)},
                       {"waitGpuMs", stats.Get(WaitGpuCost)},
                       {"waitScreenMs", stats.Get(WaitImageCost)}};
        Json passes = Json::array();
        for (const FrameStats::Row& row : stats.GetGpu()) {
            passes.push_back({{"name", row.name}, {"step", row.step}, {"ms", row.average}});
        }
        Json recording = Json::array();
        for (const RenderPassTiming& pass : render.gpu) {
            if (!pass.step) {
                recording.push_back({{"name", pass.name}, {"cpuMs", pass.cpuMilliseconds}});
            }
        }
        json["gpu"] = {{"totalMs", stats.Get(GpuCost)}, {"passes", std::move(passes)}};
        Json idleCauses;
        for (std::size_t i = 0; i < GpuIdleCauseCount; ++i) {
            constexpr std::array<const char*, GpuIdleCauseCount> Keys{"cpuUpdateMs", "cpuPrepareMs", "cpuRecordMs", "screenMs",
                                                                      "copiesMs", "queuesMs", "unknownMs"};
            idleCauses[Keys[i]] = stats.GetIdle(i);
        }
        json["gpuIdle"] = {{"totalMs", stats.Get(IdleCost)}, {"periodMs", stats.Get(IdlePeriodCost)},
                           {"causes", std::move(idleCauses)}, {"graphicsWaitsComputeMs", stats.Get(GraphicsWaitCost)},
                           {"clockErrorMs", render.gpuIdle.clockError}};
        json["recording"] = {{"parallel", renderer.IsParallelRecording()}, {"workers", renderer.IsUsingWorkers()},
                             {"lists", render.recordLists},
                             {"passes", std::move(recording)}};
        json["asyncCompute"] = {{"available", renderer.HasAsyncCompute()}, {"enabled", renderer.IsAsyncCompute()},
                                {"passes", render.asyncPasses}};
        Json exposure = {{"ev100", ExposureToEv100(render.exposure)}, {"exposure", render.exposure}};
        // 0 : exposition fixe, ou rien de mesurable (image noire).
        exposure["measuredLuminanceNits"] = render.sceneLuminance * Photometry::NitsPerUnit;
        json["exposure"] = std::move(exposure);
        json["scene"] = {{"objectsTested", render.occlusionTested},
                         {"objectsHidden", render.occlusionHidden},
                         {"modelMeshShaders", render.modelMeshShaders},
                         {"modelMeshlets", render.modelMeshlets},
                         {"modelMeshletsDrawn", render.modelMeshletsDrawn},
                         {"modelsLoading", render.modelsLoading},
                         {"planetTiles", render.planetTiles},
                         {"planetOceanTiles", render.planetOceanTiles},
                         {"planetStoredTiles", render.planetStoredTiles},
                         {"planetTileCapacity", render.planetTileCapacity},
                         {"planetPendingTiles", render.planetPendingTiles},
                         {"groundMeshThreads", render.groundMeshThreads},
                         {"grassTiles", render.grassTiles},
                         {"lawnPatches", render.lawnPatches},
                         {"lawnTriangles", render.lawnTriangles},
                         {"shadowTiles", render.shadowTiles},
                         {"shadowTriangles", render.shadowTriangles},
                         {"lightShadowGround", renderer.IsLightShadowGround()},
                         {"trees", {{"near", render.trees[0]}, {"simplified", render.trees[1]}, {"far", render.trees[2]}}},
                         {"shadowTrees", render.shadowTrees},
                         {"hiddenTrees", render.hiddenTrees},
                         {"treePlains", render.treePlains},
                         {"pendingTreePlains", render.pendingTreePlains},
                         {"aheadTreePlains", render.aheadTreePlains},
                         {"rayTracing", {{"enabled", render.rayTracing},
                                         {"instances", render.rayInstances},
                                         {"models", render.rayModels},
                                         {"modelsBuilt", render.rayModelsBuilt},
                                         {"modelsWaiting", render.rayModelsWaiting},
                                         {"modelMb", static_cast<double>(render.rayModelBytes) / (1024.0 * 1024.0)},
                                         {"sceneMb", static_cast<double>(render.raySceneBytes) / (1024.0 * 1024.0)}}}};
        const Platform::ProcessMemory memory = Platform::GetProcessMemory();
        const auto [gpuDevice, gpuHost] = renderer.GetGpuMemory();
        constexpr double Megabyte = 1024.0 * 1024.0;
        json["memoryMb"] = {{"ram", static_cast<double>(memory.workingSet) / Megabyte},
                            {"ramReserved", static_cast<double>(memory.privateBytes) / Megabyte},
                            {"video", static_cast<double>(gpuDevice) / Megabyte},
                            {"videoInRam", static_cast<double>(gpuHost) / Megabyte}};
        const Math::Vector2i renderSize = renderer.GetRenderSize();
        json["renderer"] = {{"gpu", renderer.GetDeviceName()},
                            {"vulkan", renderer.GetApiVersion()},
                            {"presentMode", renderer.GetPresentModeName()},
                            {"vsync", renderer.IsVSyncEnabled()},
                            {"swapchainImages", renderer.GetSwapchainImageCount()},
                            {"renderSize", {renderSize.x, renderSize.y}},
                            // Mode demandé ; un mode FSR sans FSR disponible tourne en Natif.
                            {"upscaling", UpscalingKeys[static_cast<std::size_t>(renderer.GetUpscaling())]},
                            {"fsrAvailable", renderer.IsUpscalingAvailable()},
                            {"fsrActive", renderer.GetActiveUpscaler()},
                            {"temporalAA", renderer.IsTemporalAAEnabled()},
                            {"occlusionCulling", renderer.IsOcclusionCullingEnabled()},
                            {"bloom", renderer.GetBloom()}};
        return json.dump(1);
    }
}
