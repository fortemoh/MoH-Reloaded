#!/bin/bash
# The stufftext filter (code/cgame/cg_servercmds_filter.cpp) against the engine's own command buffer
# (code/qcommon/cmd.c): the unit test code/cgame/tests/test_stufftext_filter.cpp runs every text through both, the
# fixed ones (ordinary servers' and the hidden-command tricks) and a million random ones, and fails where they
# disagree. Run it after any change to either side. Built into build.noindex/sftest/ under AddressSanitizer and UBSan
# and run, ~5 s.
#   port/sftest.sh
set -euo pipefail
source "$(dirname "$0")/env.sh"

OUT="$OMM_BUILD/sftest"
mkdir -p "$OUT"
C="$OMM_ROOT/code"
SAN=(-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
clang -x c -std=gnu11 "${SAN[@]}" -D_LINUX=1 -I"$C/qcommon" -w -c "$C/qcommon/cmd.c" -o "$OUT/cmd.o"
clang -x c -std=gnu11 "${SAN[@]}" -D_LINUX=1 -I"$C/qcommon" -w -c "$C/qcommon/q_shared.c" -o "$OUT/q_shared.o"
clang -x c -std=gnu11 "${SAN[@]}" -D_LINUX=1 -I"$C/qcommon" -w -c "$C/qcommon/tests/test_zone.c" -o "$OUT/test_zone.o"
clang++ -std=gnu++17 "${SAN[@]}" -DCGAME_DLL -D_LINUX=1 -I"$C/cgame" -I"$C/qcommon" -I"$C/script" \
	-I"$C/gamespy/common" -I"$C/gamespy/gcdkey" -Wall -Wno-unused-parameter -Wno-unused-function \
	"$C/cgame/tests/test_stufftext_filter.cpp" "$OUT/cmd.o" "$OUT/q_shared.o" "$OUT/test_zone.o" -o "$OUT/test_stufftext_filter"
"$OUT/test_stufftext_filter"
