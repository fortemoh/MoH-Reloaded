#!/bin/bash
# Exercise UIConsole without a window or game data. Only replace the surrounding widgets and engine callbacks.
set -euo pipefail
source "$(dirname "$0")/env.sh"
cd "$OMM_ROOT"
out="$OMM_BUILD/consoletest"
mkdir -p "$out"
{
    sed '/^class UIFloatingConsole /,$d' code/uilib/uiconsole.h
    sed -n '/^UIConsole::UIConsole()/,/^CLASS_DECLARATION(UIFloatingWindow, UIFloatingConsole,/{ /^CLASS_DECLARATION/!p; }' code/uilib/uiconsole.cpp
} > "$out/console.inc"
clang++ -std=gnu++17 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -I"$out" \
    code/client/tests/test_console.cpp code/corepp/str.cpp -o "$out/test"
"$out/test"
