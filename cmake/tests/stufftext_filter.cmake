#
# The stufftext filter (code/cgame/cg_servercmds_filter.cpp) against the engine's own command buffer
# (code/qcommon/cmd.c): run it after a change to either
#

add_executable(test_stufftext_filter
    ${SOURCE_DIR}/cgame/tests/test_stufftext_filter.cpp
    ${SOURCE_DIR}/qcommon/tests/test_zone.c
    ${SOURCE_DIR}/qcommon/cmd.c
    ${SOURCE_DIR}/qcommon/q_shared.c
)

target_compile_definitions(test_stufftext_filter PRIVATE CGAME_DLL)
target_include_directories(test_stufftext_filter PRIVATE ${SOURCE_DIR}/qcommon)

add_test(NAME test_stufftext_filter COMMAND test_stufftext_filter)
set_tests_properties(test_stufftext_filter PROPERTIES TIMEOUT 60)
