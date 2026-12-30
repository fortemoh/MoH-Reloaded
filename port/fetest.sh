#!/bin/bash
# Our usercmds kept away from the edge of the server's frames (the jagged ping): code/client/cl_frameedge_logic.h
# against the unit test code/client/tests/test_frameedge.cpp, the Mac's stand-in for the Vulkan side's ctest
# (cmake/tests/frameedge.cmake; cmake/tests is gone here, Phase 7a). Built into build.noindex/fetest/ and run, ~1 s.
#   port/fetest.sh
set -euo pipefail
source "$(dirname "$0")/env.sh"

OUT="$OMM_BUILD/fetest"
mkdir -p "$OUT"
clang++ -std=gnu++17 -O2 -g -Wall -Wextra "$OMM_ROOT/code/client/tests/test_frameedge.cpp" -o "$OUT/test_frameedge"
"$OUT/test_frameedge"
