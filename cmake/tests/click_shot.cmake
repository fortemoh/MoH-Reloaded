#
# A whole click on the real game module: from the picture it was made on to the bullet's trace
#

# (the unit tests run on Linux; not tried with MSVC, whose release builds make the tests too)
if(NOT BUILD_GAME_LIBRARIES OR MSVC)
    return()
endif()

add_executable(test_click_shot
    ${SOURCE_DIR}/fgame/tests/test_click_shot.cpp
    ${SOURCE_DIR}/cgame/remote_predict.cpp
    $<TARGET_OBJECTS:${GAME_MODULE_BINARY_BASEGAME}>
)

target_compile_definitions(test_click_shot PRIVATE GAME_DLL WITH_SCRIPT_ENGINE ARCHIVE_SUPPORTED)
target_link_libraries(test_click_shot PRIVATE RecastNavigation::Detour RecastNavigation::DetourCrowd RecastNavigation::Recast)
target_link_libraries(test_click_shot PRIVATE ${COMMON_LIBRARIES})

add_test(NAME test_click_shot COMMAND test_click_shot)
set_tests_properties(test_click_shot PROPERTIES TIMEOUT 60)
