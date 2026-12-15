#!/bin/bash
# Small renderer regressions, independent of game data and the window system.
set -euo pipefail
source "$(dirname "$0")/env.sh"
cd "$OMM_ROOT"
out="$OMM_BUILD/renderer-tests"
mkdir -p "$out"
compile=(-O1 -g -D_LINUX=1 -fsanitize=address,undefined -fno-sanitize-recover=all)
flags=("${compile[@]}" -Wl,-dead_strip)
clang "${compile[@]}" -c code/qcommon/q_math.c -o "$out/q_math.o"
clang "${flags[@]}" code/renderer_metal/tests/test_views.c "$out/q_math.o" code/qcommon/q_shared.c -o "$out/views"
"$out/views"
clang "${flags[@]}" code/renderer_metal/tests/test_sort.c -o "$out/sort"
"$out/sort"
clang "${flags[@]}" code/renderer_metal/tests/test_sprite.c -o "$out/sprite"
"$out/sprite"
clang "${flags[@]}" code/renderer_metal/tests/test_bsp.c "$out/q_math.o" -o "$out/bsp"
"$out/bsp"
clang "${flags[@]}" code/renderer_metal/tests/test_grid.c -o "$out/grid"
"$out/grid"
clang "${flags[@]}" code/renderer_metal/tests/test_terrain.c -o "$out/terrain"
"$out/terrain"
clang "${compile[@]}" -c code/renderer_metal/tr_surface.c -o "$out/tr_surface.o"
clang++ -std=c++17 "${flags[@]}" code/renderer_metal/tests/test_mesh.cpp "$out/q_math.o" "$out/tr_surface.o" -o "$out/mesh"
"$out/mesh"
clang++ -std=c++17 "${flags[@]}" code/renderer_metal/tests/test_lights.cpp -o "$out/lights"
"$out/lights"
clang "${flags[@]}" code/renderer_metal/tests/test_screenshots.c code/qcommon/q_shared.c -o "$out/screenshots"
"$out/screenshots"
echo 'static const unsigned char tr_mtl_metallib[1]; static const unsigned tr_mtl_metallib_len;' > "$out/tr_mtl_metallib.h"
clang "${flags[@]}" -fobjc-arc -I"$out" -framework Foundation -framework Metal -framework QuartzCore \
    code/renderer_metal/tests/test_completion.m -o "$out/completion"
"$out/completion"
