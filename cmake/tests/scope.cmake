add_executable(test_scope ${SOURCE_DIR}/client/tests/test_scope.cpp)
add_test(NAME test_scope COMMAND test_scope)
set_tests_properties(test_scope PROPERTIES TIMEOUT 15)
