#!/bin/bash
# Remote prediction's model (code/cgame/remote_predict.cpp, cg_remotePrediction) against the game's own movement
# (code/fgame/bg_pmove.cpp): the unit test code/cgame/tests/test_remote_predict.cpp, the Mac's stand-in for the
# Vulkan side's ctest (cmake/tests/remote_predict.cmake; cmake/tests is gone here, Phase 7a). Built twice into
# build.noindex/rptest/: with the cgame's Release flags (-O3 -DNDEBUG and appleclang.cmake's -mllvm flag: the physics
# compared as the game computes it), and under AddressSanitizer and UBSan.
# And how evenly it draws a player beside the view, and how well shots at the drawn one land:
# code/cgame/tests/test_remote_smooth.cpp, the cgame's own drawing and movement between two simulated clients, a network
# and a server (its "table" prints every scenario, ping and frame rate). Built twice likewise.
#   port/rptest.sh
set -euo pipefail
source "$(dirname "$0")/env.sh"

OUT="$OMM_BUILD/rptest"
mkdir -p "$OUT"
C="$OMM_ROOT/code"
SRC=("$C/cgame/tests/test_remote_predict.cpp" "$C/cgame/remote_predict.cpp" "$C/fgame/bg_pmove.cpp"
	"$C/fgame/bg_slidemove.cpp" "$C/qcommon/q_math.c" "$C/qcommon/q_shared.c" "$C/qcommon/common_light.c")
INC=(-I"$C" -I"$C/fgame" -I"$C/qcommon")

# Always rebuild both small fixtures. The movement and prediction sources
# share inline logic (e.g. bg_lean.h) outside the old header timestamp list.
build() {	# name, flags (of the sources in SRC)
	local name=$1 f o objs=()
	shift
	mkdir -p "$OUT/$name.o"
	for f in "${SRC[@]}"; do
		o="$OUT/$name.o/$(basename "$f").o"
		case "$f" in
			*.c) clang -std=gnu17 -w "${INC[@]}" "$@" -c "$f" -o "$o" ;;
			*) clang++ -std=gnu++17 -w -mllvm -simplifycfg-merge-compatible-invokes=false "${INC[@]}" "$@" -c "$f" \
				-o "$o" ;;
		esac
		objs+=("$o")
	done
	clang++ "$@" -Wl,-dead_strip "${objs[@]}" -o "$OUT/$name"
}

build test_remote_predict -O3 -DNDEBUG -g
build test_remote_predict-asan -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all
"$OUT/test_remote_predict"
"$OUT/test_remote_predict-asan"

# the drawing: the test includes cg_remotepredict.cpp and links the cgame's own movement
SRC=("$C/cgame/tests/test_remote_smooth.cpp" "$C/cgame/cg_predict.c" "${SRC[@]:1}" "$C/fgame/bg_misc.cpp")
build test_remote_smooth -DCGAME_DLL -O3 -DNDEBUG -g
build test_remote_smooth-asan -DCGAME_DLL -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all
"$OUT/test_remote_smooth"
"$OUT/test_remote_smooth-asan"

# local player movement prediction
SRC=("$C/cgame/tests/test_self_predict.cpp" "$C/cgame/cg_predict.c" "$C/cgame/cg_view.c" "$C/fgame/bg_pmove.cpp"
	"$C/fgame/bg_slidemove.cpp" "$C/fgame/bg_misc.cpp" "$C/qcommon/q_math.c" "$C/qcommon/q_shared.c"
	"$C/qcommon/common_light.c")
build test_self_predict -DCGAME_DLL -O3 -DNDEBUG -g
build test_self_predict-asan -DCGAME_DLL -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all
"$OUT/test_self_predict"
"$OUT/test_self_predict-asan"
