#
# Unit tests for keeping our usercmds away from the edge of the server's frames (the jagged ping)
#

add_executable(test_frameedge ${SOURCE_DIR}/client/tests/test_frameedge.cpp)
add_test(NAME test_frameedge COMMAND test_frameedge)
set_tests_properties(test_frameedge PROPERTIES TIMEOUT 15)
