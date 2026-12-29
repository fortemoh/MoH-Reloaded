#!/bin/bash
# A whole click, from the picture it was made on to the bullet: code/fgame/tests/test_click_shot.cpp runs two players on
# the real game library, with a client that sends its aim as this one does and leads as cg_remotePrediction does, and
# finds where each bullet passed the other player (the Vulkan side's ctest test_click_shot; cmake/tests is gone here,
# Phase 7a). The library and the test are built under AddressSanitizer and UBSan into build.noindex/clicktest/: ~1 min,
# then seconds.
#   port/clicktest.sh
set -euo pipefail
source "$(dirname "$0")/env.sh"

OUT="$OMM_BUILD/clicktest"
C="$OMM_ROOT/code"
SAN=(-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)

"$OMM_CMAKE" -S "$OMM_ROOT" -B "$OUT" -G Ninja \
	-DCMAKE_MAKE_PROGRAM="$OMM_NINJA" \
	-DBISON_EXECUTABLE="$OMM_BISON" \
	-DCMAKE_BUILD_TYPE=Debug \
	-DCMAKE_C_FLAGS="${SAN[*]}" \
	-DCMAKE_CXX_FLAGS="${SAN[*]}" \
	-DBUILD_CLIENT=OFF -DBUILD_SERVER=ON >/dev/null
"$OMM_CMAKE" --build "$OUT" --target game -j"$(sysctl -n hw.ncpu)" >/dev/null

OBJS=()
while IFS= read -r o; do OBJS+=("$o"); done < <(find "$OUT/CMakeFiles/game.dir" -name '*.o')
while IFS= read -r o; do OBJS+=("$o"); done < <(find "$OUT" -name 'lib*.a' | grep -E 'Detour|Recast')

clang++ -std=gnu++17 -w "${SAN[@]}" -DGAME_DLL -DWITH_SCRIPT_ENGINE -DARCHIVE_SUPPORTED \
	-I"$C" -I"$C/qcommon" -I"$C/script" -I"$C/corepp" \
	"$C/fgame/tests/test_click_shot.cpp" "$C/cgame/remote_predict.cpp" "${OBJS[@]}" -o "$OUT/test_click_shot"
"$OUT/test_click_shot"
