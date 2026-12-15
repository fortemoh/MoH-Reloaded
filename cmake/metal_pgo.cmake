# Profile only the two modules that run the client frame loop. A server
# and the shared game library have different workloads.
if(NOT APPLE OR NOT BUILD_CLIENT OR NOT CMAKE_C_COMPILER_ID STREQUAL "AppleClang")
    return()
endif()

set(METAL_PGO "USE" CACHE STRING "Apple Silicon Release profiles (USE, GENERATE or OFF)")
set_property(CACHE METAL_PGO PROPERTY STRINGS USE GENERATE OFF)

function(metal_profile target name)
    if(METAL_PGO STREQUAL "GENERATE")
        set(flag -fprofile-instr-generate)
    elseif(METAL_PGO STREQUAL "USE")
        set(profile "${CMAKE_SOURCE_DIR}/port/profiles/${name}.profdata")
        # A changed profile has to recompile the whole target, even with Ninja.
        file(SHA256 "${profile}" digest)
        set(input "${CMAKE_BINARY_DIR}/profiles/${name}-${digest}.profdata")
        configure_file("${profile}" "${input}" COPYONLY)
        set(flag "-fprofile-instr-use=${input}")
    elseif(METAL_PGO STREQUAL "OFF")
        return()
    else()
        message(FATAL_ERROR "METAL_PGO must be USE, GENERATE or OFF")
    endif()
    target_compile_options(${target} PRIVATE "$<$<CONFIG:Release>:${flag}>")
    target_link_options(${target} PRIVATE "$<$<CONFIG:Release>:${flag}>")
endfunction()

metal_profile(${CLIENT_BINARY} client)
if(BUILD_GAME_LIBRARIES)
    metal_profile(${CGAME_MODULE_BINARY_BASEGAME} cgame)
endif()
