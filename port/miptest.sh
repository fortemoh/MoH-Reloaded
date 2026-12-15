#!/bin/bash
# Run after port/build.sh metal (for the embedded shader header). No window or game data.
set -euo pipefail
source "$(dirname "$0")/env.sh"
cd "$OMM_ROOT"
clang -O2 -fobjc-arc -D_LINUX=1 -I"$OMM_BUILD/metal/renderer_metal" -Icode/qcommon \
    -Wl,-dead_strip -framework Metal -framework QuartzCore -framework Foundation \
    code/renderer_metal/tests/test_mips.m -o "$OMM_BUILD/test_mips"
MTL_DEBUG_LAYER=1 "$OMM_BUILD/test_mips"
