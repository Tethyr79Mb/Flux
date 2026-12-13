// Tests du fichier de projet : chemins relatifs résolus, fichiers invalides refusés.
#include "Check.hpp"

#include "Flux/Core/Project.hpp"

using namespace Flux;

bool RunProjectTests() {
    const std::filesystem::path file = std::filesystem::path("jeu") / "Game.fluxproject";
    const auto project = ProjectFile::Parse(R"({"format": "flux.project", "version": 1, "name": "Démo",
        "assets": "assets", "startupScene": "scenes/Démarrage.scene.json"})", file);
    CHECK(project.has_value());
    CHECK(project->name == "Démo");
    CHECK(project->file.is_absolute());
    CHECK(project->assetsDirectory == (project->file.parent_path() / "assets").lexically_normal());
    CHECK(project->GetStartupScenePath().filename().u8string() == u8"Démarrage.scene.json");

    // Aller-retour par ToString : mêmes chemins, écrits avec des « / ».
    Project changed = *project;
    changed.startupScene = std::filesystem::path("scenes") / "Titre.scene.json";
    const std::string saved = ProjectFile::ToString(changed);
    CHECK(saved.find("\"scenes/Titre.scene.json\"") != std::string::npos);
    const auto reread = ProjectFile::Parse(saved, file);
    CHECK(reread && reread->name == "Démo" && reread->assetsDirectory == project->assetsDirectory
          && reread->startupScene == changed.startupScene);
    // Écran de chargement : facultatif, gardé à l'aller-retour.
    CHECK(project->loadingInterface.empty() && saved.find("loadingInterface") == std::string::npos);
    const auto loading = ProjectFile::Parse(R"({"format": "flux.project", "version": 1, "assets": "a",
        "startupScene": "b.scene.json", "loadingInterface": "Interfaces/Chargement.fluxui"})", file);
    CHECK(loading && loading->loadingInterface == std::filesystem::path("Interfaces") / "Chargement.fluxui");
    const auto loadingAgain = ProjectFile::Parse(ProjectFile::ToString(*loading), file);
    CHECK(loadingAgain && loadingAgain->loadingInterface == loading->loadingInterface);

    // Ancienne clé « menu » : le projet reste lu, et elle n'est plus réécrite.
    const auto oldMenu = ProjectFile::Parse(R"({"format": "flux.project", "version": 1,
        "assets": ".", "startupScene": "a.scene.json", "menu": "Interfaces/Options.fluxui"})", file);
    CHECK(oldMenu && ProjectFile::ToString(*oldMenu).find("\"menu\"") == std::string::npos);

    // Sans nom : celui du fichier.
    const auto unnamed = ProjectFile::Parse(R"({"format": "flux.project", "version": 1,
        "assets": ".", "startupScene": "a.scene.json"})", file);
    CHECK(unnamed.has_value() && unnamed->name == "Game");

    const char* invalid[] = {
        "pas du json",
        R"({"format": "flux.scene", "version": 1, "assets": "a", "startupScene": "b"})",
        R"({"format": "flux.project", "version": 2, "assets": "a", "startupScene": "b"})",
        R"({"format": "flux.project", "version": 1, "startupScene": "b"})",
        R"({"format": "flux.project", "version": 1, "assets": "a", "startupScene": 3})",
        R"({"format": "flux.project", "version": 1, "assets": "../ailleurs", "startupScene": "b"})",
        R"({"format": "flux.project", "version": 1, "assets": "a", "startupScene": "/b.scene.json"})",
        R"({"format": "flux.project", "version": 1, "assets": "a", "startupScene": "b", "loadingInterface": "../c.fluxui"})",
    };
    for (const char* text : invalid) {
        const auto result = ProjectFile::Parse(text, file);
        CHECK(!result.has_value() && !result.error().empty());
    }
    return true;
}
