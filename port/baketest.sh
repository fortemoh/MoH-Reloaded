#!/bin/bash
set -euo pipefail
source "$(dirname "$0")/env.sh"
out="$OMM_BUILD/baketest"
mkdir -p "$out"
cd "$OMM_ROOT"
flags=(-Icode/qcommon -Icode/script -Icode/client -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all)
clang "${flags[@]}" -std=gnu17 -c code/qcommon/q_shared.c -o "$out/q_shared.o"
clang++ "${flags[@]}" -std=gnu++17 -Wl,-dead_strip port/baketest.cpp code/uilib/ucolor.cpp "$out/q_shared.o" -lz -o "$out/test"
"$out/test"
