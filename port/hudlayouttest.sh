#!/bin/bash
set -euo pipefail
source "$(dirname "$0")/env.sh"
cd "$OMM_ROOT"
flags=(-D_LINUX=1 -DAPP_MODULE -Icode/qcommon -Icode/client -Icode/script -Icode/uilib -O1 -g -fsanitize=address,undefined,float-cast-overflow -fno-sanitize-recover=all)
clang "${flags[@]}" -std=gnu17 -c code/qcommon/q_shared.c -o "$OMM_BUILD/hud_shared.o"
clang "${flags[@]}" -std=gnu17 -c code/qcommon/q_math.c -o "$OMM_BUILD/hud_math.o"
clang++ "${flags[@]}" -std=gnu++17 -Wl,-dead_strip code/client/tests/test_hudlayout.cpp code/uilib/ucolor.cpp "$OMM_BUILD/hud_shared.o" "$OMM_BUILD/hud_math.o" -o "$OMM_BUILD/test_hudlayout"
"$OMM_BUILD/test_hudlayout"
