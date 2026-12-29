#
# Map script sandbox (script_fs_policy.h, script_cmd_filter.h, cvar.c, cmd.c):
# path/extension validation, protected cvars, and isolated script command buffer
#

add_executable(test_script_sandbox
    ${SOURCE_DIR}/qcommon/tests/test_script_sandbox.cpp
    ${SOURCE_DIR}/qcommon/tests/test_zone.c
    ${SOURCE_DIR}/qcommon/cmd.c
    ${SOURCE_DIR}/qcommon/cvar.c
    ${SOURCE_DIR}/qcommon/q_shared.c
)

target_compile_definitions(test_script_sandbox PRIVATE STANDALONE)
target_include_directories(test_script_sandbox PRIVATE ${SOURCE_DIR}/qcommon)

add_test(NAME test_script_sandbox COMMAND test_script_sandbox)
set_tests_properties(test_script_sandbox PROPERTIES TIMEOUT 60)
