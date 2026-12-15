#!/bin/bash
set -euo pipefail
source "$(dirname "$0")/env.sh"
cd "$OMM_ROOT"
out="$OMM_BUILD/keytest"
mkdir -p "$out"
touch "$out/q_version.generated.h"
clang -std=gnu17 -DAPP_MODULE -I"$out" -Icode/qcommon -Icode/script -Icode/client -fobjc-arc -O1 -g -Wl,-dead_strip \
    -fsanitize=address,undefined -fno-sanitize-recover=all -framework AppKit -framework Carbon \
    -framework GameController -framework CoreGraphics port/keytest.m -o "$out/test"
"$out/test"
