// Lance les tests du moteur et du jeu ; code de sortie 0 si tout passe (lancer FluxTests ou ctest). Ceux de la
// simulation sont dans FluxSimTests (Tests/Sim).
#include "Check.hpp"

#include <chrono>

int main() {
    struct Group {
        const char* name;
        bool (*run)();
        // Long sur le GPU logiciel de la CI (plusieurs minutes) : sauté quand FLUX_TESTS_SKIP_HEAVY vaut 1. La CI Debug
        // le saute, la CI Release le lance : sur lavapipe, le résultat ne dépend pas du type de build.
        bool heavy = false;
    };
    constexpr Group groups[] = {
        {"interface (FluxUI) et rotations", RunUiTests},
        {"réglages du jeu", RunGameSettingsTests},
        {"emplacements de sauvegarde", RunGameSavesTests},
        {"traits de débogage", RunDebugDrawTests},
        {"sélection dans la vue 3D", RunPickingTests},
        {"images et textures", RunImageTests},
        {"textures compressées (BC7)", RunTextureCompressionTests},
        {"textes et images à l'écran", RunScreenUiTests},
        {"écrans dans la scène", RunWorldScreenTests},
        {"interfaces (.fluxui)", RunInterfaceTests},
        {"cascades d'ombres", RunShadowTests},
        {"graphe de rendu", RunRenderGraphTests},
        {"ciel", RunSkyTests},
        {"reflets et lumière du ciel sur le GPU", RunEnvironmentGpuTests},
        {"graphiques du panneau Moteur", RunEngineChartsTests},
        {"à-coups écrits dans le journal", RunHitchLogTests},
        {"arrêts du GPU et leurs causes", RunGpuIdleTests},
        {"exposition automatique et courbe de tons", RunExposureTests},
        {"mesure de la lumière sur le GPU", RunExposureGpuTests},
        {"images de l'interface sur le GPU", RunOverlayGpuTests},
        {"ombres de l'interface sur le GPU", RunOverlayShadowTests},
        {"lecture d'une texture par le CPU", RunTextureReadTests},
        {"son", RunAudioTests},
        {"actions d'entrée", RunInputTests},
        {"pas de simulation et touches retenues", RunSimulationClockTests},
        {"serveur HTTP local (outils MCP)", RunLocalHttpServerTests},
        {"planètes (cube-sphère)", RunPlanetTests},
        {"calculs sur le GPU (compute)", RunComputeTests},
        {"file de calcul (calculs pendant le dessin)", RunAsyncComputeTests},
        {"ressources poussées (push descriptors et repli)", RunPushedResourcesTests},
        {"structures du ray tracing", RunRayTracingTests},
        {"envois vers le GPU (file de transfert)", RunTransferTests},
        {"tuiles de planète sur le GPU", RunPlanetGpuTests, true},
        {"bruit 3D des nuages sur le GPU", RunCloudNoiseTests},
        {"cartes météo des nuages sur le GPU", RunWeatherMapTests},
        {"vagues de l'océan sur le GPU (FFT)", RunOceanWavesGpuTests},
        {"arbres des planètes sur le GPU", RunVegetationGpuTests, true},
        {"armes des vaisseaux", RunWeaponsTests},
        {"collisions des vaisseaux et amarrage", RunDockingAutopilotTests},
        {"missions", RunMissionTests},
        {"carte hologramme des missions", RunMissionMapTests},
        {"éditeur de graphes (missions)", RunGraphCanvasTests},
        {"warp", RunWarpTests},
        {"commandes du joueur", RunPlayerCommandTests},
        {"menu du jeu", RunMenuBarTests},
        {"IA de combat", RunCombatAITests},
        {"objets du jeu à placer (éditeur)", RunPlaceItemsTests},
        {"menu principal", RunMainMenuTests},
        {"géométrie partagée des modèles", RunGeometryTests},
    };

    const std::optional<std::string> skipHeavy = Flux::Platform::ReadEnvironment("FLUX_TESTS_SKIP_HEAVY");
    const bool skipHeavyGroups = skipHeavy && skipHeavy->starts_with('1');

    int failures = 0;
    for (const Group& group : groups) {
        if (group.heavy && skipHeavyGroups) {
            std::printf("       %s ignoré (FLUX_TESTS_SKIP_HEAVY : lancé par la CI Release)\n", group.name);
            continue;
        }
        // Durée de chaque groupe : la CI les affiche (ctest -V), pour voir lesquels la ralentissent.
        const auto start = std::chrono::steady_clock::now();
        const bool passed = group.run();
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::printf("%s %s (%.1f s)\n", passed ? "OK    " : "ÉCHEC ", group.name, seconds);
        failures += passed ? 0 : 1;
    }
    std::printf(failures == 0 ? "tous les tests passent\n" : "%d groupe(s) en échec\n", failures);
    return failures == 0 ? 0 : 1;
}
