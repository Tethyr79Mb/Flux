add_executable(FluxEditor)
flux_add_sources(FluxEditor src)
# Les fichiers de l'éditeur s'incluent depuis src/ : "Panels/SceneEditor.hpp", "Document/UndoHistory.hpp".
target_include_directories(FluxEditor PRIVATE src)
# Icône du programme (logo FluxEngine) : ressource Windows compilée par rc.exe (windres avec MinGW).
if(WIN32)
    enable_language(RC)
    target_sources(FluxEditor PRIVATE resources/FluxEditor.rc)
endif()
target_link_libraries(FluxEditor PRIVATE Flux::Engine nlohmann_json::nlohmann_json) # JSON : réglages de l'éditeur

# L'éditeur ne lie pas le jeu : il charge sa DLL à l'exécution pour pouvoir la recharger.
target_compile_definitions(FluxEditor PRIVATE FLUX_GAME_MODULE_FILE="$<TARGET_FILE_NAME:GameModule>")
add_dependencies(FluxEditor GameModule)
# Projet ouvert par défaut (sans argument) : celui du dépôt, pour enregistrer les scènes dans les sources
# et non dans leur copie de bin/, écrasée par le build.
target_compile_definitions(FluxEditor PRIVATE FLUX_DEFAULT_PROJECT="${PROJECT_SOURCE_DIR}/Game/Module/Game.fluxproject")
# Boutons « Recompiler le jeu » et « Code » (Platform/BuildTools) : le build, CMake et les sources de cette compilation.
target_compile_definitions(FluxEditor PRIVATE FLUX_CMAKE_COMMAND="${CMAKE_COMMAND}" FLUX_BUILD_DIRECTORY="${CMAKE_BINARY_DIR}"
                                              FLUX_SOURCE_DIRECTORY="${PROJECT_SOURCE_DIR}")

flux_set_warnings(FluxEditor)
flux_precompile_headers(FluxEditor)
