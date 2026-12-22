#
# Local player top-speed memory and lateral prediction-error fade
#

add_executable(test_self_predict
    ${SOURCE_DIR}/cgame/tests/test_self_predict.cpp
    ${SOURCE_DIR}/cgame/cg_predict.c
    ${SOURCE_DIR}/cgame/cg_view.c
    ${SOURCE_DIR}/fgame/bg_pmove.cpp
    ${SOURCE_DIR}/fgame/bg_slidemove.cpp
    ${SOURCE_DIR}/qcommon/q_math.c
    ${SOURCE_DIR}/qcommon/q_shared.c
    ${SOURCE_DIR}/qcommon/common_light.c
)

target_compile_definitions(test_self_predict PRIVATE CGAME_DLL)

target_include_directories(test_self_predict PRIVATE
    ${SOURCE_DIR}
    ${SOURCE_DIR}/cgame
    ${SOURCE_DIR}/fgame
    ${SOURCE_DIR}/qcommon
)

if (UNIX)
    target_link_libraries(test_self_predict PRIVATE m)
endif()

add_test(NAME test_self_predict COMMAND test_self_predict)
set_tests_properties(test_self_predict PROPERTIES TIMEOUT 15)
