#!/bin/bash
# Client scoreboard command fixtures. Offline, no game data.
set -euo pipefail
source "$(dirname "$0")/env.sh"
cd "$OMM_ROOT"
clang++ -D_LINUX=1 -std=gnu++17 -Icode/qcommon -O1 -g -fsanitize=address,undefined,float-cast-overflow \
    -fno-sanitize-recover=all code/client/{cl_scores.cpp,tests/test_scores.cpp} -o "$OMM_BUILD/test_scores"
"$OMM_BUILD/test_scores"
