#
# Remote prediction's model (code/cgame/remote_predict.cpp) against bg_pmove
#

add_executable(test_remote_predict
    ${SOURCE_DIR}/cgame/tests/test_remote_predict.cpp
    ${SOURCE_DIR}/cgame/remote_predict.cpp
    ${SOURCE_DIR}/fgame/bg_pmove.cpp
    ${SOURCE_DIR}/fgame/bg_slidemove.cpp
    ${SOURCE_DIR}/qcommon/q_math.c
    ${SOURCE_DIR}/qcommon/q_shared.c
    ${SOURCE_DIR}/qcommon/common_light.c
)

target_include_directories(test_remote_predict PRIVATE
    ${SOURCE_DIR}
    ${SOURCE_DIR}/fgame
    ${SOURCE_DIR}/qcommon
)

add_test(NAME test_remote_predict COMMAND test_remote_predict)
set_tests_properties(test_remote_predict PROPERTIES TIMEOUT 15)

add_executable(test_remote_smooth
    ${SOURCE_DIR}/cgame/tests/test_remote_smooth.cpp
    ${SOURCE_DIR}/cgame/cg_predict.c
    ${SOURCE_DIR}/cgame/remote_predict.cpp
    ${SOURCE_DIR}/fgame/bg_pmove.cpp
    ${SOURCE_DIR}/fgame/bg_slidemove.cpp
    ${SOURCE_DIR}/fgame/bg_misc.cpp
    ${SOURCE_DIR}/qcommon/q_math.c
    ${SOURCE_DIR}/qcommon/q_shared.c
    ${SOURCE_DIR}/qcommon/common_light.c
)

target_compile_definitions(test_remote_smooth PRIVATE CGAME_DLL)
target_compile_options(test_remote_smooth PRIVATE
    $<$<OR:$<C_COMPILER_ID:Clang,AppleClang,GNU>,$<CXX_COMPILER_ID:Clang,AppleClang,GNU>>:-O2>
)

target_include_directories(test_remote_smooth PRIVATE
    ${SOURCE_DIR}
    ${SOURCE_DIR}/cgame
    ${SOURCE_DIR}/fgame
    ${SOURCE_DIR}/qcommon
)

if (UNIX)
    target_link_libraries(test_remote_smooth PRIVATE m)
endif()

add_test(NAME test_remote_smooth COMMAND test_remote_smooth)
set_tests_properties(test_remote_smooth PROPERTIES TIMEOUT 180)
