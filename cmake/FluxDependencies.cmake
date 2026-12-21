# Dépendances tierces, figées sur des versions précises et compilées depuis les sources
# (les binaires précompilés du SDK Vulkan visent MSVC).
# Les préréglages (CMakePresets.json) les rangent dans out/deps/<préréglage>, hors du dossier de compilation :
# « Supprimer le cache et reconfigurer » ne les fait pas retélécharger. Un dossier par préréglage : Debug et Release
# ne peuvent pas partager les dossiers de compilation des dépendances que FetchContent y met aussi.
include(FetchContent)

# Headers Vulkan figés : la compilation ne dépend pas du SDK installé.
# Le SDK reste utile à l'exécution pour les couches de validation.
FetchContent_Declare(VulkanHeaders
        GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
        GIT_TAG v1.4.363
        GIT_SHALLOW TRUE
        SYSTEM)

# Chargeur de fonctions Vulkan : pas de lien avec vulkan-1.lib.
set(VOLK_PULL_IN_VULKAN OFF CACHE BOOL "" FORCE)
set(VOLK_STATIC_DEFINES "VK_USE_PLATFORM_WIN32_KHR" CACHE STRING "" FORCE)
FetchContent_Declare(volk
        GIT_REPOSITORY https://github.com/zeux/volk.git
        GIT_TAG vulkan-sdk-1.4.357.0
        GIT_SHALLOW TRUE
        SYSTEM)

# Création d'instance, device et swapchain.
set(VK_BOOTSTRAP_TEST OFF CACHE BOOL "" FORCE)
set(VK_BOOTSTRAP_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(vk_bootstrap
        GIT_REPOSITORY https://github.com/charles-lunarg/vk-bootstrap.git
        GIT_TAG v1.4.363
        GIT_SHALLOW TRUE
        SYSTEM)

# Allocation mémoire GPU.
set(VMA_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(VulkanMemoryAllocator
        GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git
        GIT_TAG v3.3.0
        GIT_SHALLOW TRUE
        SYSTEM)

# Lecture des polices (contours des glyphes). Aucune dépendance optionnelle.
set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
FetchContent_Declare(freetype
        GIT_REPOSITORY https://github.com/freetype/freetype.git
        GIT_TAG VER-2-14-3
        GIT_SHALLOW TRUE
        SYSTEM)

# Génération des champs de distance multicanaux (MSDF) : seulement le cœur, sans dépendance.
set(MSDFGEN_CORE_ONLY ON CACHE BOOL "" FORCE)
set(MSDFGEN_BUILD_STANDALONE OFF CACHE BOOL "" FORCE)
set(MSDFGEN_USE_VCPKG OFF CACHE BOOL "" FORCE)
set(MSDFGEN_USE_SKIA OFF CACHE BOOL "" FORCE)
# Runtime C++ en DLL (/MD), comme le reste du projet : sinon MSVC refuse de lier (discordance RuntimeLibrary).
set(MSDFGEN_DYNAMIC_RUNTIME ON CACHE BOOL "" FORCE)
FetchContent_Declare(msdfgen
        GIT_REPOSITORY https://github.com/Chlumsky/msdfgen.git
        GIT_TAG v1.13
        GIT_SHALLOW TRUE
        SYSTEM)

# ECS (entités et composants) de la scène, en headers seulement. Exposé aux modules de jeu.
FetchContent_Declare(EnTT
        GIT_REPOSITORY https://github.com/skypjack/entt.git
        GIT_TAG v3.16.0
        GIT_SHALLOW TRUE
        SYSTEM)

# Lecture et écriture JSON (fichiers de scène). Archive officielle : bien plus légère que le dépôt complet.
FetchContent_Declare(nlohmann_json
        URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
        URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SYSTEM)

# Lecture des images (PNG, JPEG...) : stb_image, un seul header. Pas de version publiée : commit figé.
# Seulement téléchargé (FetchContent_Populate implicite) : stb n'a pas de CMakeLists.
FetchContent_Declare(stb
        GIT_REPOSITORY https://github.com/nothings/stb.git
        GIT_TAG 2c980bb59875b0d32144a71867fbdebb2f77cd20
        SYSTEM)

# Lecture des modèles glTF 2.0 (.gltf, .glb) : cgltf, un seul header C, sans dépendance.
FetchContent_Declare(cgltf
        GIT_REPOSITORY https://github.com/jkuhlmann/cgltf.git
        GIT_TAG v1.15
        GIT_SHALLOW TRUE
        SYSTEM)

# Physique : Jolt Physics (licence MIT). Le CMakeLists est dans Build/. Bibliothèque statique, privée à FluxSim.
FetchContent_Declare(JoltPhysics
        GIT_REPOSITORY https://github.com/jrouwe/JoltPhysics.git
        GIT_TAG v5.6.0
        GIT_SHALLOW TRUE
        SOURCE_SUBDIR Build
        SYSTEM)
# Seulement la physique : ni rendu de debug, ni profileur, ni calcul GPU (Vulkan/DX12 à lui), ni installation.
set(DEBUG_RENDERER_IN_DEBUG_AND_RELEASE OFF CACHE BOOL "" FORCE)
set(PROFILER_IN_DEBUG_AND_RELEASE OFF CACHE BOOL "" FORCE)
set(ENABLE_OBJECT_STREAM OFF CACHE BOOL "" FORCE)
set(ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(JPH_USE_DX12 OFF CACHE BOOL "" FORCE)
set(JPH_USE_VK OFF CACHE BOOL "" FORCE)
set(JPH_USE_MTL OFF CACHE BOOL "" FORCE)
set(JPH_USE_CPU_COMPUTE OFF CACHE BOOL "" FORCE)
# Nos options de compilation (et le runtime DLL /MD de MSVC, comme msdfgen), pas les siennes ; ses avertissements ne
# sont pas des erreurs chez nous. LTO seulement dans le build monolithique (avec le reste du programme) : en DLL, mélangé
# à MinGW, il était source d'ennuis. Jolt remet sinon à OFF le CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE du projet.
set(OVERRIDE_CXX_FLAGS OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF CACHE BOOL "" FORCE)
set(INTERPROCEDURAL_OPTIMIZATION ${FLUX_MONOLITHIC} CACHE BOOL "" FORCE)
set(ENABLE_ALL_WARNINGS OFF CACHE BOOL "" FORCE)
set(FLOATING_POINT_EXCEPTIONS_ENABLED OFF CACHE BOOL "" FORCE)
# Ses symboles de debug en Release gonfleraient FluxSim.dll pour rien.
set(GENERATE_DEBUG_SYMBOLS OFF CACHE BOOL "" FORCE)

# Son : miniaudio (domaine public ou MIT-0), un seul fichier C. Son CMakeLists (exemples, décodeurs Opus/Vorbis
# externes) est ignoré : SOURCE_SUBDIR désigne un dossier qui n'existe pas, le dépôt est seulement téléchargé.
FetchContent_Declare(miniaudio
        GIT_REPOSITORY https://github.com/mackron/miniaudio.git
        GIT_TAG 0.11.25
        GIT_SHALLOW TRUE
        SOURCE_SUBDIR flux-telechargement-seul
        SYSTEM)

# Compression des textures en BC7 (sol des planètes) : bc7enc de Rich Geldreich (MIT ou domaine public), un fichier.
# Pas de version publiée : commit figé. Son CMakeLists (programme d'essai) est ignoré, comme celui de miniaudio.
FetchContent_Declare(bc7enc
        GIT_REPOSITORY https://github.com/richgel999/bc7enc.git
        GIT_TAG f66c2e489b07138f2673a2fb3d27c1aa1d565c48
        SOURCE_SUBDIR flux-telechargement-seul
        SYSTEM)

# Découpe des modèles en paquets de triangles (meshlets) pour le rendu piloté par le GPU, puis simplification :
# meshoptimizer d'Arseny Kapoulkine (MIT). Seulement la bibliothèque, ni démo ni gltfpack.
set(MESHOPT_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(meshoptimizer
        GIT_REPOSITORY https://github.com/zeux/meshoptimizer.git
        GIT_TAG v1.3
        GIT_SHALLOW TRUE
        SYSTEM)

# Réseau (FluxNet) : GameNetworkingSockets de Valve (BSD-3), transport UDP fiable ou non, chiffré, en messages.
# Lié en statique dans FluxNet, privé : ses types n'apparaissent dans aucun en-tête public. Il a besoin de protobuf
# (ses messages internes ; ceux du jeu n'en utilisent pas), qui a besoin d'abseil : versions figées, celle d'abseil
# étant celle que demande protobuf (cmake/dependencies.cmake de protobuf). Compilés une fois, gardés dans out/deps.
FetchContent_Declare(absl
        GIT_REPOSITORY https://github.com/abseil/abseil-cpp.git
        GIT_TAG 20250512.1
        GIT_SHALLOW TRUE
        EXCLUDE_FROM_ALL # seulement ce dont FluxNet a besoin (ni générateurs upb ni outils)
        SYSTEM)
# OVERRIDE_FIND_PACKAGE : le find_package(Protobuf) de GameNetworkingSockets trouve ce protobuf-ci, pas celui du
# système (protobuf_generate_cpp, qu'il attend aussi, est défini plus bas).
FetchContent_Declare(protobuf
        GIT_REPOSITORY https://github.com/protocolbuffers/protobuf.git
        GIT_TAG v34.1
        GIT_SHALLOW TRUE
        EXCLUDE_FROM_ALL
        SYSTEM
        OVERRIDE_FIND_PACKAGE)
FetchContent_Declare(GameNetworkingSockets
        GIT_REPOSITORY https://github.com/ValveSoftware/GameNetworkingSockets.git
        GIT_TAG v1.6.1
        GIT_SHALLOW TRUE
        EXCLUDE_FROM_ALL
        GIT_SUBMODULES "" # WebRTC, abseil et vjson : seulement pour le pair à pair (ICE), coupé plus bas
        SYSTEM)

# Débruiteur des reflets en rayons : NRD de NVIDIA (4.18.1, sans étiquette de version : commit figé), et ses deux
# dépendances (MIT) : ses mathématiques, et l'outil de shaders dont un seul en-tête sert. Seulement téléchargés :
# compilés par cmake/nrd, jamais par leurs CMakeLists. Licence NVIDIA RTX SDKs : jamais copié dans le dépôt.
FetchContent_Declare(nrd
        GIT_REPOSITORY https://github.com/NVIDIA-RTX/NRD.git
        GIT_TAG d0b3e29737456c3d3713a54ed10508bad29c1c0a
        SOURCE_SUBDIR flux-telechargement-seul
        SYSTEM)
FetchContent_Declare(nrd_mathlib
        GIT_REPOSITORY https://github.com/NVIDIA-RTX/MathLib.git
        GIT_TAG f8a21ea27028f34864f725f65b260a9384d75acb
        SOURCE_SUBDIR flux-telechargement-seul
        SYSTEM)
FetchContent_Declare(nrd_shadermake
        GIT_REPOSITORY https://github.com/NVIDIA-RTX/ShaderMake.git
        GIT_TAG d7550f0fc69e724461eafbb0462467f2bec1b708
        GIT_SUBMODULES ""
        SOURCE_SUBDIR flux-telechargement-seul
        SYSTEM)

# Simulation (FluxSim) : partout. Rendu, son et interface (FluxEngine) : seulement quand on le compile (Windows).
FetchContent_MakeAvailable(EnTT nlohmann_json stb cgltf)
if(FLUX_BUILD_ENGINE)
    # Vulkan-Headers d'abord : vk-bootstrap réutilise sa cible Vulkan::Headers au lieu de chercher le SDK.
    FetchContent_MakeAvailable(VulkanHeaders)
    FetchContent_MakeAvailable(volk vk_bootstrap VulkanMemoryAllocator miniaudio bc7enc nrd nrd_mathlib nrd_shadermake)
endif()

# Jolt optimisé même en Debug : sans optimisation, la physique (coque du vaisseau contre le sol, personnages) prend
# plusieurs fois le temps d'une image et le Debug devient inutilisable. On ne débogue jamais l'intérieur de Jolt.
# Le runtime reste celui du Debug (/MDd, _DEBUG) : mêmes conteneurs de la bibliothèque standard que notre code.
# add_subdirectory copie les variables au moment de l'appel : les options ne valent que pour Jolt.
set(FLUX_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
if (MSVC)
    set(CMAKE_CXX_FLAGS_DEBUG "/O2 /Ob2")
else()
    set(CMAKE_CXX_FLAGS_DEBUG "-O2")
endif()
FetchContent_MakeAvailable(JoltPhysics)
set(CMAKE_CXX_FLAGS_DEBUG "${FLUX_CXX_FLAGS_DEBUG}")
# Jolt s'ajoute /fp:fast sous MSVC. Avec MSVC 19.52 (Visual Studio 2026), /fp:fast et /O2 donnent une physique fausse
# en Debug : caisse qui ne se pose pas (PhysicsTests), JPH_ASSERT(IsNormalized()) dans MoveKinematic à chaque image.
# /fp:precise (celui de notre code) en Debug et en Release : même calcul partout, rien de réordonné en silence.
if (MSVC)
    target_compile_options(Jolt PRIVATE /fp:precise)
endif()

add_library(stb_image INTERFACE)
target_include_directories(stb_image SYSTEM INTERFACE ${stb_SOURCE_DIR})

# Ce qui tourne au démarrage (atlas de la police : FreeType et msdfgen ; décodage des images : stb_image ; compression
# des textures du sol : bc7enc ; paquets de triangles des modèles : meshoptimizer) est compilé
# optimisé même en Debug : sinon une vingtaine de secondes de plus à chaque lancement. On ne les suit pas pas à pas.
# Les options d'un dossier valent pour ses cibles : changées le temps d'ajouter ces dossiers, puis remises.
set(FLUX_SAVED_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
set(FLUX_SAVED_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
if(MSVC)
    set(CMAKE_C_FLAGS_DEBUG "/O2 /Ob2")
    set(CMAKE_CXX_FLAGS_DEBUG "/O2 /Ob2")
else()
    set(CMAKE_C_FLAGS_DEBUG "-O2")
    set(CMAKE_CXX_FLAGS_DEBUG "-O2")
endif()
FetchContent_MakeAvailable(meshoptimizer)
add_subdirectory(${CMAKE_SOURCE_DIR}/cmake/stb ${CMAKE_BINARY_DIR}/stb_image_impl)
if(FLUX_BUILD_ENGINE)
    FetchContent_MakeAvailable(freetype msdfgen)
    add_subdirectory(${CMAKE_SOURCE_DIR}/cmake/bc7enc ${CMAKE_BINARY_DIR}/bc7enc_impl)
endif()
set(CMAKE_C_FLAGS_DEBUG "${FLUX_SAVED_C_FLAGS_DEBUG}")
set(CMAKE_CXX_FLAGS_DEBUG "${FLUX_SAVED_CXX_FLAGS_DEBUG}")

# Le header seul : l'implémentation (CGLTF_IMPLEMENTATION) est compilée dans Model.cpp.
add_library(cgltf_header INTERFACE)
target_include_directories(cgltf_header SYSTEM INTERFACE ${cgltf_SOURCE_DIR})

# Jolt en « unity build » : ses ~150 .cpp regroupés par paquets de 16 en une dizaine de gros fichiers ; les en-têtes
# communs ne sont lus qu'une fois par paquet. Il n'est recompilé que si le dossier de compilation est vidé.
# Indépendant de la position : lié dans FluxSim, bibliothèque partagée (.so) sous Linux.
set_target_properties(Jolt PROPERTIES UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE 16 POSITION_INDEPENDENT_CODE ON)
set_target_properties(meshoptimizer PROPERTIES POSITION_INDEPENDENT_CODE ON)

# Réseau. Tout en statique, indépendant de la position (lié dans libFluxNet.so sous Linux), sans tests, exemples
# ni installation. Leurs options, en cache comme ailleurs dans ce fichier ; les variables CMAKE_* ne valent que dans
# ce bloc.
block()
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_TESTING OFF)
    # Pas de règles d'installation : celles de GameNetworkingSockets exportent ses cibles, qui dépendent de protobuf
    # non installé, et CMake refuserait de générer le projet. Flux n'installe rien.
    set(CMAKE_SKIP_INSTALL_RULES ON)

    set(ABSL_PROPAGATE_CXX_STD ON CACHE BOOL "" FORCE)
    set(ABSL_BUILD_TESTING OFF CACHE BOOL "" FORCE)
    set(ABSL_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)

    set(protobuf_INSTALL OFF CACHE BOOL "" FORCE)
    set(protobuf_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(protobuf_BUILD_CONFORMANCE OFF CACHE BOOL "" FORCE)
    set(protobuf_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(protobuf_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    set(protobuf_MSVC_STATIC_RUNTIME OFF CACHE BOOL "" FORCE) # runtime C++ en DLL (/MD), comme le reste du projet
    set(protobuf_WITH_ZLIB OFF CACHE BOOL "" FORCE)
    set(protobuf_LOCAL_DEPENDENCIES_ONLY ON CACHE BOOL "" FORCE) # abseil vient d'ici, jamais d'un second téléchargement

    # Chiffrement : BCrypt de Windows, OpenSSL du système sous Linux (paquet libssl-dev) ; rien à compiler.
    # Courbes 25519 (échange de clés à la connexion seulement) : implémentation de référence, partout.
    if(WIN32)
        set(USE_CRYPTO BCrypt CACHE STRING "" FORCE)
    else()
        set(USE_CRYPTO OpenSSL CACHE STRING "" FORCE)
    endif()
    set(USE_CRYPTO25519 Reference CACHE STRING "" FORCE)
    set(BUILD_STATIC_LIB ON CACHE BOOL "" FORCE)
    set(BUILD_SHARED_LIB OFF CACHE BOOL "" FORCE)
    set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(BUILD_TOOLS OFF CACHE BOOL "" FORCE)
    set(ENABLE_ICE OFF CACHE BOOL "" FORCE) # connexions pair à pair à travers les NAT : nos serveurs sont dédiés
    set(Protobuf_USE_STATIC_LIBS ON CACHE BOOL "" FORCE)

    FetchContent_MakeAvailable(absl protobuf)
    # protoc ne sert qu'à la compilation : pas à côté du jeu.
    set_target_properties(protoc PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tools)
    include(${protobuf_SOURCE_DIR}/cmake/protobuf-generate.cmake)
    # Ce que FindProtobuf de CMake et le protobuf installé fournissent, et que notre protobuf compilé ici n'a pas.
    function(protobuf_generate_cpp sources headers)
        protobuf_generate(LANGUAGE cpp APPEND_PATH OUT_VAR files PROTOS ${ARGN})
        list(FILTER files INCLUDE REGEX "\\.cc$")
        set(${sources} ${files} PARENT_SCOPE)
        list(TRANSFORM files REPLACE "\\.cc$" ".h")
        set(${headers} ${files} PARENT_SCOPE)
    endfunction()
    FetchContent_MakeAvailable(GameNetworkingSockets)
endblock()

if(NOT FLUX_BUILD_ENGINE)
    return()
endif()

# miniaudio compilé en C dans sa propre bibliothèque (Engine/src/Audio/Miniaudio.c : implémentation, plus
# stb_vorbis pour les .ogg), liée dans FluxEngine.dll. Les mêmes options pour l'implémentation et pour AudioSystem.cpp :
# elles changent la taille de certaines structures. Sorties Windows seulement (WASAPI, DirectSound en secours), plus
# la sortie « nulle » quand aucune carte son n'est là (machine de CI, Wine) : le jeu tourne quand même, muet.
add_library(miniaudio STATIC ${CMAKE_SOURCE_DIR}/Engine/src/Audio/Miniaudio.c)
target_include_directories(miniaudio SYSTEM PUBLIC ${miniaudio_SOURCE_DIR})
target_compile_definitions(miniaudio PUBLIC
        MA_ENABLE_ONLY_SPECIFIC_BACKENDS MA_ENABLE_WASAPI MA_ENABLE_DSOUND MA_ENABLE_NULL MA_NO_ENCODING)
set_target_properties(miniaudio PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(miniaudio PRIVATE /W0)
else()
    target_compile_options(miniaudio PRIVATE -w)
endif()

target_link_libraries(volk PUBLIC Vulkan::Headers)
# Bibliothèques statiques liées dans FluxEngine.dll.
set_target_properties(volk vk-bootstrap PROPERTIES POSITION_INDEPENDENT_CODE ON)

# Mise à l'échelle FSR d'AMD (FSR SDK 2.4.0 : FSR 4.1 et son repli FSR 3.1) : les DLL Vulkan signées qu'AMD publie
# déjà compilées, et les en-têtes C de son API (MIT ; les DLL sous la licence binaire d'AMD, redistribution permise avec
# sa notice, docs/license.md). Compiler le SDK nous-mêmes demanderait son compilateur de shaders, des Go de sources et
# un long temps de compilation, pour les mêmes DLL. Deux DLL depuis le SDK 2.0 : la petite chargeuse (l'API ffx, que
# l'on charge) et celle des agrandisseurs (FSR 4, 3.1, 2), qu'elle cherche à côté d'elle. Téléchargées une fois dans le
# dossier des dépendances (empreintes vérifiées : un fichier déjà là et intact n'est pas retéléchargé), copiées à côté
# des exe et chargées au démarrage (Renderer/RHI/Vulkan/VulkanUpscaler.cpp). Sans elles, le jeu tourne en Natif.
set(FLUX_FIDELITYFX_DIR ${FETCHCONTENT_BASE_DIR}/fidelityfx-2.4.0)
set(FLUX_FIDELITYFX_URL https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/v2.4.0/Kits/FidelityFX)
set(FLUX_FIDELITYFX_FILES
        "signedbin/amd_fidelityfx_loader_vk.dll|amd_fidelityfx_loader_vk.dll|38a56a01fb3565c0757d9f5c1e4e69de4b65e5f2e5769b323b200dc1f142bab9"
        "signedbin/amd_fidelityfx_upscaler_vk.dll|amd_fidelityfx_upscaler_vk.dll|4a7e895af6e0b615d40a84d59eb8c2b1054ad91cdd0c739567940270d51bdab7"
        "docs/license.md|license.md|32357259b965d6a8001e9e508ba60eda6034027c5923a7d226ffbaff813c2bfb"
        # Chemins du SDK gardés : ffx_upscale.h inclut ../../api/include/ffx_api.h.
        "api/include/ffx_api.h|api/include/ffx_api.h|4d9dcf243ef5efbf03340a02f16b51a22053243a22e8a9a0b3ce91c26982b4bf"
        "api/include/ffx_api_types.h|api/include/ffx_api_types.h|53f07c113a9ba493f297656e4481b6539aed0afc9f3cc8da682aa477d270c46c"
        "api/include/vk/ffx_api_vk.h|api/include/vk/ffx_api_vk.h|09ac1855bc4c2f711243d6982909385072ca3f8d30db44d1a82ee5bd637832ad"
        "upscalers/include/ffx_upscale.h|upscalers/include/ffx_upscale.h|13091e7fe5fd9c82b1fb7c044b9f08f664d9653f599d2ea500738709236fca4d")
foreach(entry IN LISTS FLUX_FIDELITYFX_FILES)
    string(REPLACE "|" ";" entry "${entry}")
    list(GET entry 0 source)
    list(GET entry 1 destination)
    list(GET entry 2 hash)
    file(DOWNLOAD ${FLUX_FIDELITYFX_URL}/${source} ${FLUX_FIDELITYFX_DIR}/${destination}
            EXPECTED_HASH SHA256=${hash}
            TLS_VERIFY ON)
endforeach()
file(COPY ${FLUX_FIDELITYFX_DIR}/amd_fidelityfx_loader_vk.dll ${FLUX_FIDELITYFX_DIR}/amd_fidelityfx_upscaler_vk.dll
        DESTINATION ${FLUX_OUTPUT_DIRECTORY})
add_library(fidelityfx_api INTERFACE)
target_include_directories(fidelityfx_api SYSTEM INTERFACE ${FLUX_FIDELITYFX_DIR}/api/include
        ${FLUX_FIDELITYFX_DIR}/upscalers/include)
