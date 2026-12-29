if(NOT BUILD_GAME_LIBRARIES)
    return()
endif()

include(utils/set_output_dirs)
include(shared_script)

file(GLOB_RECURSE BG_SOURCES
    ${SOURCE_DIR}/fgame/bg_misc.cpp
    ${SOURCE_DIR}/fgame/bg_pmove.cpp
    ${SOURCE_DIR}/fgame/bg_slidemove.cpp
    ${SOURCE_DIR}/fgame/bg_voteoptions.cpp
)

file(GLOB_RECURSE CGAME_SOURCES
    ${SOURCE_DIR}/cgame/*.c ${SOURCE_DIR}/cgame/*.cpp
)

# Unit tests under cgame/tests must not ship in the cgame module.
list(FILTER CGAME_SOURCES EXCLUDE REGEX "/cgame/tests/")

set(CGAME_BINARY_SOURCES)

file(GLOB_RECURSE GAME_SOURCES
    ${SOURCE_DIR}/fgame/*.c ${SOURCE_DIR}/fgame/*.cpp
    ${SOURCE_DIR}/script/*.c ${SOURCE_DIR}/script/*.cpp
	${SOURCE_DIR}/parser/parsetree.cpp
)

# Unit tests under fgame/tests must not ship in the game module.
list(FILTER GAME_SOURCES EXCLUDE REGEX "/fgame/tests/")

# Compile lexer and grammar files

if (FLEX_FOUND)
	flex_target(fgame-lexer ${CMAKE_SOURCE_DIR}/code/parser/lex_source.txt ${CMAKE_SOURCE_DIR}/code/parser/generated/yyLexer.cpp DEFINES_FILE ${CMAKE_SOURCE_DIR}/code/parser/generated/yyLexer.h COMPILE_FLAGS "-Cem --nounistd")
endif()

if (BISON_FOUND)
	bison_target(fgame-parser ${CMAKE_SOURCE_DIR}/code/parser/bison_source.txt ${CMAKE_SOURCE_DIR}/code/parser/generated/yyParser.cpp)
endif()

file(MAKE_DIRECTORY "${CMAKE_SOURCE_DIR}/code/parser/generated")

list(APPEND GAME_SOURCES
    ${BISON_fgame-parser_OUTPUTS}
    ${FLEX_fgame-lexer_OUTPUTS}
)

set(GAME_BINARY_SOURCES)

set(UI_SOURCES)

set(UI_BINARY_SOURCES)

set(GAME_MODULE_SHARED_SOURCES
    ${SOURCE_DIR}/qcommon/q_math.c
    ${SOURCE_DIR}/qcommon/q_shared.c
    ${SCRIPT_SYSTEM_SOURCES}
)

set(CGAME_SOURCES_BASEGAME ${CGAME_SOURCES} ${GAME_MODULE_SHARED_SOURCES})
set(GAME_SOURCES_BASEGAME ${GAME_SOURCES} ${GAME_MODULE_SHARED_SOURCES})
set(UI_SOURCES_BASEGAME ${UI_SOURCES} ${GAME_MODULE_SHARED_SOURCES})

if(BUILD_GAME_LIBRARIES)
    # macOS: the game modules go inside the app (Contents/MacOS, where Sys_LoadDll looks first), sealed with it
    # (finish_macos_app); a dedicated server (BUILD_SERVER) gets its own game.v<API>.dylib beside it
    set(GAME_MODULES_INSTALL_DIR ${INSTALL_LIBDIR_FULL})
    if(APPLE AND BUILD_MACOS_APP AND BUILD_CLIENT)
        set(GAME_MODULES_INSTALL_DIR ${INSTALL_BINDIR_FULL}/${CLIENT_BINARY}.app/Contents/MacOS)
    endif()

    set(CGAME_MODULE_BINARY ${CGAME_MODULE})
    set(GAME_MODULE_BINARY ${GAME_MODULE})
    set(UI_MODULE_BINARY ${UI_MODULE})

    if (BASEGAME)
        set(CGAME_MODULE_BINARY_BASEGAME ${CGAME_MODULE_BINARY}_${BASEGAME})
        set(GAME_MODULE_BINARY_BASEGAME ${GAME_MODULE_BINARY}_${BASEGAME})
        set(UI_MODULE_BINARY_BASEGAME ${UI_MODULE_BINARY}_${BASEGAME})
    else()
        set(CGAME_MODULE_BINARY_BASEGAME ${CGAME_MODULE_BINARY})
        set(GAME_MODULE_BINARY_BASEGAME ${GAME_MODULE_BINARY})
        set(UI_MODULE_BINARY_BASEGAME ${UI_MODULE_BINARY})
    endif()

    # Keep both modules for a libraries-only build.
    if(BUILD_CLIENT OR NOT BUILD_SERVER)
        add_library(                ${CGAME_MODULE_BINARY_BASEGAME} SHARED ${CGAME_SOURCES_BASEGAME} ${BG_SOURCES} ${CGAME_BINARY_SOURCES})
        target_compile_definitions( ${CGAME_MODULE_BINARY_BASEGAME} PRIVATE CGAME_DLL)
        target_link_libraries(      ${CGAME_MODULE_BINARY_BASEGAME} PRIVATE ${COMMON_LIBRARIES})
        set_target_properties(      ${CGAME_MODULE_BINARY_BASEGAME} PROPERTIES
                                    OUTPUT_NAME ${CGAME_MODULE_BINARY}
                                    C_VISIBILITY_PRESET hidden
                                    CXX_VISIBILITY_PRESET hidden
                                    VISIBILITY_INLINES_HIDDEN ON)
        set_output_dirs(            ${CGAME_MODULE_BINARY_BASEGAME} SUBDIRECTORY ${BASEGAME})

        INSTALL(TARGETS ${CGAME_MODULE_BINARY_BASEGAME} DESTINATION ${GAME_MODULES_INSTALL_DIR})
    endif()

    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${SOURCE_DIR}/qcommon/module_api.h")
    file(STRINGS "${SOURCE_DIR}/qcommon/module_api.h" _game_api_lines REGEX "^#define[ \t]+GAME_API_VERSION[ \t]+[0-9]+[ \t]*$")
    list(LENGTH _game_api_lines _game_api_count)
    if(NOT _game_api_count EQUAL 1)
        message(FATAL_ERROR "Expected a single GAME_API_VERSION definition in ${SOURCE_DIR}/qcommon/module_api.h")
    endif()
    list(GET _game_api_lines 0 _game_api_line)
    string(REGEX REPLACE "^#define[ \t]+GAME_API_VERSION[ \t]+([0-9]+)[ \t]*$" "\\1" GAME_API_VERSION "${_game_api_line}")

    add_library(                ${GAME_MODULE_BINARY_BASEGAME} SHARED ${GAME_SOURCES_BASEGAME} ${BG_SOURCES} ${GAME_BINARY_SOURCES})
    target_compile_definitions( ${GAME_MODULE_BINARY_BASEGAME} PRIVATE GAME_DLL WITH_SCRIPT_ENGINE ARCHIVE_SUPPORTED)
    # Keep __FILE__ diagnostics useful without shipping the build machine's home directory.
    if(APPLE AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(${GAME_MODULE_BINARY_BASEGAME} PRIVATE "-fmacro-prefix-map=${CMAKE_SOURCE_DIR}/=")
    endif()
    target_link_libraries(      ${GAME_MODULE_BINARY_BASEGAME} PRIVATE RecastNavigation::Detour RecastNavigation::DetourCrowd RecastNavigation::Recast)
    target_link_libraries(      ${GAME_MODULE_BINARY_BASEGAME} PRIVATE ${COMMON_LIBRARIES})
    set_target_properties(      ${GAME_MODULE_BINARY_BASEGAME} PROPERTIES
                                OUTPUT_NAME ${GAME_MODULE_BINARY}.v${GAME_API_VERSION}
                                C_VISIBILITY_PRESET hidden
                                CXX_VISIBILITY_PRESET hidden
                                VISIBILITY_INLINES_HIDDEN ON)
    set_output_dirs(            ${GAME_MODULE_BINARY_BASEGAME} SUBDIRECTORY ${BASEGAME})

    INSTALL(TARGETS ${GAME_MODULE_BINARY_BASEGAME} DESTINATION ${GAME_MODULES_INSTALL_DIR})
    if(BUILD_SERVER AND NOT GAME_MODULES_INSTALL_DIR STREQUAL INSTALL_LIBDIR_FULL)
        INSTALL(TARGETS ${GAME_MODULE_BINARY_BASEGAME} DESTINATION ${INSTALL_LIBDIR_FULL})
    endif()

    #add_library(                ${UI_MODULE_BINARY_BASEGAME} SHARED ${UI_SOURCES_BASEGAME} ${UI_BINARY_SOURCES})
    #target_compile_definitions( ${UI_MODULE_BINARY_BASEGAME} PRIVATE UI)
    #set_target_properties(      ${UI_MODULE_BINARY_BASEGAME} PROPERTIES OUTPUT_NAME ${UI_MODULE_BINARY})
    #set_output_dirs(            ${UI_MODULE_BINARY_BASEGAME} SUBDIRECTORY ${BASEGAME})
endif()
