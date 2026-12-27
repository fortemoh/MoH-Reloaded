# The offline fixtures link only the input and snapshot functions under test.
if(UNIX)
    add_executable(test_mouse_capture
        ${SOURCE_DIR}/client/tests/test_mouse_capture.c
        ${SOURCE_DIR}/client/tests/test_mouse_owner.cpp
        ${SOURCE_DIR}/client/cl_input.cpp
        ${SOURCE_DIR}/client/cl_cgame.cpp
    )
    target_compile_definitions(test_mouse_capture PRIVATE APP_MODULE)
    target_include_directories(test_mouse_capture PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/generated
        ${SOURCE_DIR}/thirdparty/SDL3-3.4.18/include
        ${SOURCE_DIR}/fgame ${SOURCE_DIR}/qcommon ${SOURCE_DIR}/script
    )
    target_compile_options(test_mouse_capture PRIVATE -ffunction-sections -fdata-sections)
    target_link_options(test_mouse_capture PRIVATE $<IF:$<BOOL:${APPLE}>,-Wl$<COMMA>-dead_strip,-Wl$<COMMA>--gc-sections>)
    add_test(NAME test_mouse_capture COMMAND test_mouse_capture)
endif()
