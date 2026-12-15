#!/bin/bash
# The scope lines' width (cg_scope_width) and their boxes: code/client/cl_scope.h against the unit test
# code/client/tests/test_scope.cpp, the Mac's stand-in for the Vulkan side's ctest (cmake/tests/scope.cmake).
# Built into build.noindex/scopetest/ and run, ~1 s.
#   port/scopetest.sh
set -euo pipefail
source "$(dirname "$0")/env.sh"

OUT="$OMM_BUILD/scopetest"
mkdir -p "$OUT"
clang++ -std=gnu++17 -O2 -g -Wall -Wextra "$OMM_ROOT/code/client/tests/test_scope.cpp" -o "$OUT/test_scope"
"$OUT/test_scope"
