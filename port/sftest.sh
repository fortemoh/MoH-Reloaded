#!/bin/bash
# The stufftext filter (code/cgame/cg_servercmds_filter.cpp) and map script sandbox (code/qcommon/script_fs_policy.h,
# code/qcommon/script_cmd_filter.h, code/qcommon/cvar.c, code/qcommon/cmd.c) against the engine's own command buffer:
# test_stufftext_filter runs fixed texts and a million random texts through both the filter and cmd.c;
# test_script_sandbox verifies script path/extension policy, protected cvars, and the isolated script command buffer.
# Built into build.noindex/sftest/ under AddressSanitizer and UBSan and run, ~5 s.
#   port/sftest.sh
set -euo pipefail
source "$(dirname "$0")/env.sh"

OUT="$OMM_BUILD/sftest"
mkdir -p "$OUT"
C="$OMM_ROOT/code"
SAN=(-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
clang -x c -std=gnu11 "${SAN[@]}" -D_LINUX=1 -I"$C/qcommon" -w -c "$C/qcommon/cmd.c" -o "$OUT/cmd.o"
clang -x c -std=gnu11 "${SAN[@]}" -D_LINUX=1 -DSTANDALONE -I"$C/qcommon" -w -c "$C/qcommon/cvar.c" -o "$OUT/cvar.o"
clang -x c -std=gnu11 "${SAN[@]}" -D_LINUX=1 -I"$C/qcommon" -w -c "$C/qcommon/q_shared.c" -o "$OUT/q_shared.o"
clang -x c -std=gnu11 "${SAN[@]}" -D_LINUX=1 -I"$C/qcommon" -w -c "$C/qcommon/tests/test_zone.c" -o "$OUT/test_zone.o"
clang++ -std=gnu++17 "${SAN[@]}" -DCGAME_DLL -D_LINUX=1 -I"$C/cgame" -I"$C/qcommon" -I"$C/script" \
	-I"$C/gamespy/common" -I"$C/gamespy/gcdkey" -Wall -Wno-unused-parameter -Wno-unused-function \
	"$C/cgame/tests/test_stufftext_filter.cpp" "$OUT/cmd.o" "$OUT/q_shared.o" "$OUT/test_zone.o" -o "$OUT/test_stufftext_filter"
"$OUT/test_stufftext_filter"
clang++ -std=gnu++17 "${SAN[@]}" -D_LINUX=1 -DSTANDALONE -I"$C/qcommon" -Wall -Wno-unused-parameter -Wno-unused-function \
	"$C/qcommon/tests/test_script_sandbox.cpp" "$OUT/cmd.o" "$OUT/cvar.o" "$OUT/q_shared.o" "$OUT/test_zone.o" \
	-o "$OUT/test_script_sandbox"
"$OUT/test_script_sandbox"
