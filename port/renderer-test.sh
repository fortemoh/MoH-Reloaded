#!/bin/bash
# Small renderer regressions, independent of game data and the window system.
set -euo pipefail
source "$(dirname "$0")/env.sh"
cd "$OMM_ROOT"
out="$OMM_BUILD/renderer-tests"
mkdir -p "$out"
flags=(-O1 -g -D_LINUX=1 -Wl,-dead_strip -fsanitize=address,undefined -fno-sanitize-recover=all)
clang "${flags[@]}" code/renderer_metal/tests/test_views.c code/qcommon/{q_math,q_shared}.c -o "$out/views"
"$out/views"
clang++ -std=c++17 "${flags[@]}" code/renderer_metal/tests/test_lights.cpp -o "$out/lights"
"$out/lights"
clang "${flags[@]}" code/renderer_metal/tests/test_screenshots.c code/qcommon/q_shared.c -o "$out/screenshots"
"$out/screenshots"
echo 'static const unsigned char tr_mtl_metallib[1]; static const unsigned tr_mtl_metallib_len;' > "$out/tr_mtl_metallib.h"
clang "${flags[@]}" -fobjc-arc -I"$out" -framework Foundation -framework Metal -framework QuartzCore \
    code/renderer_metal/tests/test_completion.m -o "$out/completion"
"$out/completion"
