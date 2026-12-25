# Version affichée (Flux/Core/Version.hpp) : le numéro de project() dans CMakeLists.txt, plus le commit Git compilé.
set(FLUX_VERSION_SCRIPT ${CMAKE_CURRENT_LIST_DIR}/WriteVersion.cmake)

# flux_add_version(<cible>) : ajoute à la cible un Version.cpp réécrit à chaque compilation, seulement s'il change
# (nouveau commit, fichiers modifiés) : le reste ne se recompile pas.
function(flux_add_version target)
    set(output ${CMAKE_CURRENT_BINARY_DIR}/generated/Version.cpp)
    add_custom_target(${target}Version
            COMMAND ${CMAKE_COMMAND} -DFLUX_VERSION=${PROJECT_VERSION} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT=${output}
                    -P ${FLUX_VERSION_SCRIPT}
            BYPRODUCTS ${output}
            COMMENT "Version : commit Git"
            VERBATIM)
    target_sources(${target} PRIVATE ${output})
    add_dependencies(${target} ${target}Version)
endfunction()

# Empreinte des en-têtes publics du moteur (Flux/Core/EngineInterfaceId.hpp), recalculée à chaque compilation et
# réécrite seulement si un en-tête public change. Elle remplace l'ancien numéro d'API tenu à la main : le moteur
# refuse une GameModule.dll compilée contre d'autres en-têtes (voir GameModule::Load).
set(FLUX_INTERFACE_ID_SCRIPT ${CMAKE_CURRENT_LIST_DIR}/WriteInterfaceId.cmake)
set(FLUX_INTERFACE_ID_DIR ${CMAKE_BINARY_DIR}/generated/interface)

# flux_use_interface_id(<cible>) : la cible peut inclure Flux/Core/EngineInterfaceId.hpp.
function(flux_use_interface_id target)
    if(NOT TARGET FluxInterfaceId)
        set(output ${FLUX_INTERFACE_ID_DIR}/Flux/Core/EngineInterfaceId.hpp)
        add_custom_target(FluxInterfaceId
                COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT=${output} -P ${FLUX_INTERFACE_ID_SCRIPT}
                BYPRODUCTS ${output}
                COMMENT "Empreinte des en-têtes publics du moteur"
                VERBATIM)
    endif()
    target_include_directories(${target} PRIVATE ${FLUX_INTERFACE_ID_DIR})
    add_dependencies(${target} FluxInterfaceId)
endfunction()
