#
# A client's own entity is in its snapshot once, whatever its slot holds (SV_BuildClientSnapshot)
#

# The code that sends the snapshot isn't linked in, which takes a linker that
# drops unused functions before it looks for what they call
if(UNIX)
    add_executable(test_snapshot_own_entity
        ${SOURCE_DIR}/server/tests/test_snapshot_own_entity.c
        ${SOURCE_DIR}/qcommon/q_math.c
    )

    target_compile_options(test_snapshot_own_entity PRIVATE -ffunction-sections)
    target_link_options(test_snapshot_own_entity PRIVATE $<IF:$<BOOL:${APPLE}>,-Wl$<COMMA>-dead_strip,-Wl$<COMMA>--gc-sections>)
    target_link_libraries(test_snapshot_own_entity PRIVATE m)

    add_test(NAME test_snapshot_own_entity COMMAND test_snapshot_own_entity)
    set_tests_properties(test_snapshot_own_entity PROPERTIES TIMEOUT 15)
endif()
