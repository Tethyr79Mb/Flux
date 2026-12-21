# NRD de NVIDIA (débruiteur des rayons), compilé sans son CMakeLists, qui demande CMake 3.30, DXC et deux outils de plus :
# sa bibliothèque ici, ses shaders avec notre slangc. Elle donne seulement la liste des calculs à lancer et leurs
# constantes ; ReflectionDenoiser (Engine/src/Renderer) les lance avec le RHI. Pas de shaders dans la bibliothèque
# (NRD_EMBEDS_*=0) : ils sont à côté des exe, dans shaders/nrd/.
# Licence NVIDIA RTX SDKs : NRD est téléchargé, jamais copié dans le dépôt ; livré compilé dans le jeu seulement.
add_library(nrd STATIC
        ${nrd_SOURCE_DIR}/Source/InstanceImpl.cpp
        ${nrd_SOURCE_DIR}/Source/Reblur.cpp
        ${nrd_SOURCE_DIR}/Source/Reference.cpp
        ${nrd_SOURCE_DIR}/Source/Relax.cpp
        ${nrd_SOURCE_DIR}/Source/Sigma.cpp
        ${nrd_SOURCE_DIR}/Source/Timer.cpp
        ${nrd_SOURCE_DIR}/Source/Wrapper.cpp)
target_include_directories(nrd SYSTEM PUBLIC ${nrd_SOURCE_DIR}/Include)
target_include_directories(nrd SYSTEM PRIVATE ${CMAKE_CURRENT_LIST_DIR}/Shaders ${nrd_mathlib_SOURCE_DIR}
        ${nrd_shadermake_SOURCE_DIR})
# Premières liaisons de chaque sorte de ressource dans ses shaders (option -fvk-*-shift de slangc, plus bas).
set(samplerShift 0)
set(constantShift 2)
set(storageShift 3)
set(textureShift 20)
target_compile_definitions(nrd PRIVATE
        WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS
        NRD_EMBEDS_SPIRV_SHADERS=0 NRD_EMBEDS_DXIL_SHADERS=0 NRD_EMBEDS_DXBC_SHADERS=0
        SPIRV_SREG_OFFSET=${samplerShift} SPIRV_BREG_OFFSET=${constantShift}
        SPIRV_UREG_OFFSET=${storageShift} SPIRV_TREG_OFFSET=${textureShift})
set_target_properties(nrd PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(nrd PRIVATE /W0)
else()
    target_compile_options(nrd PRIVATE -w -mssse3)
endif()

# Shaders de ReBLUR, reflets seuls : un fichier par variante, nommé d'après l'identifiant que NRD lui donne
# (PipelineDesc::shaderIdentifier : fichier|MACRO=valeur|…), « | » et « = » remplacés par « _ »
# (ReflectionDenoiser.cpp fait de même). Les étapes que le moteur ne lance jamais n'y sont pas.
set(signal "NRD_SIGNAL=NRD_SIGNAL_SPEC|NRD_MODE=NRD_MODE_RADIANCE")
set(shaders
        "REBLUR_ClassifyTiles"
        "REBLUR_PrePass|${signal}"
        "REBLUR_TemporalAccumulation|${signal}"
        "REBLUR_HistoryFix|${signal}"
        "REBLUR_Blur|${signal}"
        "REBLUR_PostBlur|${signal}|TEMPORAL_STABILIZATION=0"
        "REBLUR_PostBlur|${signal}|TEMPORAL_STABILIZATION=1"
        "REBLUR_TemporalStabilization|${signal}"
        "Clear|FLOAT=1"
        "Clear|FLOAT=0")
set(outputDirectory ${FLUX_OUTPUT_DIRECTORY}/shaders/nrd)
file(GLOB includes ${nrd_SOURCE_DIR}/Shaders/*.hlsli ${nrd_mathlib_SOURCE_DIR}/*.hlsli ${CMAKE_CURRENT_LIST_DIR}/Shaders/*.hlsli)
# Images sans format déclaré (-default-image-format-unknown) : slangc le devinerait d'après le type (R32ui pour une
# texture R16_UINT), et une écriture dans un autre format que celui de l'image est indéfinie.
set(commonFlags -target spirv -fvk-use-entrypoint-name -default-image-format-unknown -matrix-layout-column-major
        -I ${CMAKE_CURRENT_LIST_DIR}/Shaders -I ${nrd_SOURCE_DIR}/Shaders -I ${nrd_mathlib_SOURCE_DIR})
set(outputs)
foreach(shader IN LISTS shaders)
    string(REGEX REPLACE "[|=]" "_" name "${shader}")
    string(REPLACE "|" ";" parts "${shader}")
    list(POP_FRONT parts file)
    list(TRANSFORM parts PREPEND "-D")
    set(source ${nrd_SOURCE_DIR}/Shaders/${file}.cs.hlsl)
    set(output ${outputDirectory}/${name}.spv)
    add_custom_command(
            OUTPUT ${output}
            COMMAND ${CMAKE_COMMAND} -E make_directory ${outputDirectory}
            COMMAND ${FLUX_SLANGC} ${source} -lang hlsl -entry main -stage compute ${commonFlags}
                    -DNRD_INTERNAL ${parts}
                    -fvk-s-shift ${samplerShift} 1 -fvk-b-shift ${constantShift} 1
                    -fvk-u-shift ${storageShift} 0 -fvk-t-shift ${textureShift} 0
                    -o ${output}
            DEPENDS ${source} ${includes}
            COMMENT "Slang (NRD) : ${name}"
            VERBATIM)
    list(APPEND outputs ${output})
endforeach()

# Notre part : ce que l'éclairage a écrit rangé comme NRD le demande (avec ses fonctions), et son résultat ajouté à l'image.
set(source ${CMAKE_SOURCE_DIR}/Engine/shaders/ReflectionDenoise.slang)
set(output ${FLUX_OUTPUT_DIRECTORY}/shaders/ReflectionDenoise.spv)
add_custom_command(
        OUTPUT ${output}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${outputDirectory}
        COMMAND ${FLUX_SLANGC} ${source} ${commonFlags} -o ${output}
        DEPENDS ${source} ${CMAKE_SOURCE_DIR}/Engine/shaders/Octahedron.slang ${includes}
        COMMENT "Slang : ReflectionDenoise.slang"
        VERBATIM)
list(APPEND outputs ${output})
add_custom_target(FluxNrdShaders DEPENDS ${outputs} SOURCES ${source})
add_dependencies(nrd FluxNrdShaders)
