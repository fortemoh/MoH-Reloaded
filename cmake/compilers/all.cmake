include(compilers/appleclang)
include(compilers/clang)
include(compilers/gnu)

set(CMAKE_DEBUG_POSTFIX "-dbg")

add_compile_definitions(
    $<$<CONFIG:Debug>:_DEBUG>
    $<$<NOT:$<CONFIG:Debug>>:NDEBUG>
)
