#
# Multiplayer player movement steps evenly by one server frame per tick
#

add_executable(test_playermove
    ${SOURCE_DIR}/fgame/tests/test_playermove.cpp
)

add_test(NAME test_playermove COMMAND test_playermove)
set_tests_properties(test_playermove PROPERTIES TIMEOUT 15)
