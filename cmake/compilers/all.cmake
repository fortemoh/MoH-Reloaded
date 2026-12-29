include(compilers/clang)
include(compilers/gcc)
include(compilers/gnu)
include(compilers/msvc)

set(CMAKE_DEBUG_POSTFIX "-dbg")

add_compile_definitions(
    $<$<CONFIG:Debug>:_DEBUG>
    $<$<NOT:$<CONFIG:Debug>>:NDEBUG>
)
