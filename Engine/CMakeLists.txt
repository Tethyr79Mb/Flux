add_library(FluxEngine ${FLUX_LIBRARY_TYPE}) # STATIC dans le build monolithique (FLUX_MONOLITHIC)
# Tous les fichiers de src/ (et les en-têtes publics, pour les voir dans l'IDE) : voir cmake/FluxSources.cmake.
flux_add_sources(FluxEngine src include)
add_library(Flux::Engine ALIAS FluxEngine)

# FluxEngine.dll plutôt que libFluxEngine.dll avec MinGW.
set_target_properties(FluxEngine PROPERTIES PREFIX "")

include(GenerateExportHeader)
generate_export_header(FluxEngine
        BASE_NAME FLUX
        EXPORT_MACRO_NAME FLUX_API
        EXPORT_FILE_NAME ${CMAKE_CURRENT_BINARY_DIR}/include/Flux/Export.hpp)
if(FLUX_MONOLITHIC)
    target_compile_definitions(FluxEngine PUBLIC FLUX_STATIC_DEFINE) # FLUX_API vide : rien à exporter
endif()

target_include_directories(FluxEngine
        PUBLIC
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_BINARY_DIR}/include
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
            # En-têtes internes de FluxSim que le rendu partage (semis des arbres, photométrie, Win32Utf).
            ${PROJECT_SOURCE_DIR}/Sim/src)

# windows.h reste confiné aux .cpp de Platform/Win32 et Renderer/RHI/Vulkan.
target_compile_definitions(FluxEngine PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)

# La simulation (scène, physique, planètes côté CPU) : publique, le jeu et l'éditeur s'en servent directement.
target_link_libraries(FluxEngine PUBLIC Flux::Sim)

# Vulkan est privé au moteur : aucun header public ne l'expose.
target_link_libraries(FluxEngine PRIVATE volk::volk vk-bootstrap::vk-bootstrap GPUOpen::VulkanMemoryAllocator)
# En-têtes de l'API FidelityFX (FSR) : la DLL est chargée à l'exécution, rien à lier.
target_link_libraries(FluxEngine PRIVATE fidelityfx_api)
# FreeType et msdfgen servent à générer l'atlas de police ; eux aussi restent privés.
target_link_libraries(FluxEngine PRIVATE freetype msdfgen::msdfgen-core nlohmann_json::nlohmann_json)
# Compression BC7 des textures du sol.
target_link_libraries(FluxEngine PRIVATE bc7enc)
# Son.
target_link_libraries(FluxEngine PRIVATE miniaudio)
# Boîtes de dialogue d'ouverture et d'enregistrement (GetOpenFileNameW).
target_link_libraries(FluxEngine PRIVATE comdlg32)
# Corbeille, explorateur et icônes des fichiers (SHFileOperationW, ShellExecuteW, SHGetImageList).
target_link_libraries(FluxEngine PRIVATE shell32 ole32)
# Barre de titre sombre (DwmSetWindowAttribute).
target_link_libraries(FluxEngine PRIVATE dwmapi)
# Manette Xbox (XInput 1.4, livré avec Windows 8 et suivants).
target_link_libraries(FluxEngine PRIVATE xinput)
# Serveur HTTP local des outils de développement (LocalHttpServer : serveur MCP de l'éditeur).
target_link_libraries(FluxEngine PRIVATE ws2_32)

target_compile_definitions(FluxEngine PRIVATE
        VK_NO_PROTOTYPES
        VK_USE_PLATFORM_WIN32_KHR
        VMA_STATIC_VULKAN_FUNCTIONS=0
        VMA_DYNAMIC_VULKAN_FUNCTIONS=1)

flux_set_warnings(FluxEngine)
flux_precompile_headers(FluxEngine)
flux_add_version(FluxEngine)
flux_use_interface_id(FluxEngine) # GameModule::Load : refuse une DLL du jeu compilée contre d'autres en-têtes

flux_add_shaders(FluxShaders
        shaders/AmbientOcclusion.slang
        shaders/ContactShadows.slang
        shaders/CloudNoise.slang
        shaders/Clouds.slang
        shaders/Culling.slang
        shaders/Decal.slang
        shaders/DecalCopy.slang
        shaders/DecalRays.slang
        shaders/Environment.slang
        shaders/Exposure.slang
        shaders/Flame.slang
        shaders/Grass.slang
        shaders/GrassMesh.slang
        shaders/GrassMeshRays.slang
        shaders/GrassRays.slang
        shaders/Grid.slang
        shaders/LawnPlanet.slang
        shaders/LawnTest.slang
        shaders/Lighting.slang
        shaders/LightingRays.slang
        shaders/Litter.slang
        shaders/LitterRays.slang
        shaders/Mesh.slang
        shaders/MeshRays.slang
        shaders/ModelMesh.slang
        shaders/ModelMeshRays.slang
        shaders/Morph.slang
        shaders/OceanWaves.slang
        shaders/Overlay.slang
        shaders/PlanetMesh.slang
        shaders/PlanetMeshRays.slang
        shaders/PlanetMeshSmall.slang
        shaders/PlanetMeshSmallRays.slang
        shaders/PlanetTile.slang
        shaders/RayGround.slang
        shaders/RayShadows.slang
        shaders/Post.slang
        shaders/Sky.slang
        shaders/Sun.slang
        shaders/Temporal.slang
        shaders/Tracer.slang
        shaders/Vegetation.slang
        shaders/WeatherMap.slang
)
add_dependencies(FluxEngine FluxShaders)

flux_add_assets(FluxAssets assets)
add_dependencies(FluxEngine FluxAssets)
