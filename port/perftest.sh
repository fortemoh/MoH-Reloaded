#!/bin/bash
# Offline regression tests. Use 'modes', 'cache' or 'attachments' to run a single prediction test.
set -euo pipefail
source "$(dirname "$0")/env.sh"
cd "$OMM_ROOT"
out="$OMM_BUILD/perftest"
mkdir -p "$out"
flags=(-Icode -Icode/qcommon -Icode/fgame -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -w)
for unit in q_math q_shared common_light; do
	clang "${flags[@]}" -std=gnu17 -c "code/qcommon/$unit.c" -o "$out/$unit.o"
done
clang++ "${flags[@]}" -std=gnu++17 -DCGAME_DLL -Wl,-dead_strip port/tests/prediction.cpp code/cgame/remote_predict.cpp \
	"$out/q_math.o" "$out/q_shared.o" "$out/common_light.o" -o "$out/prediction"
"$out/prediction" "$@"
if [ $# -eq 0 ]; then
	python3 port/tests/movement_test.py
	clang "${flags[@]}" -std=gnu17 -DCGAME_DLL -Wl,-dead_strip port/tests/clipboxes.c \
		"$out/q_math.o" "$out/q_shared.o" "$out/common_light.o" -o "$out/clipboxes"
	"$out/clipboxes"
	clang "${flags[@]}" -std=gnu17 -DCGAME_DLL -Wl,-dead_strip port/tests/entities.c \
		"$out/q_math.o" "$out/q_shared.o" "$out/common_light.o" -o "$out/entities"
	"$out/entities"
	clang++ "${flags[@]}" -std=gnu++17 -Wl,-dead_strip port/tests/latency.cpp -o "$out/latency"
	"$out/latency"
	clang++ "${flags[@]}" -std=gnu++17 -DAPP_MODULE -Wl,-dead_strip port/tests/cmdmouse.cpp code/client/cl_cgame.cpp -o "$out/cmdmouse"
	"$out/cmdmouse"
	# This translation unit tests only CPU-side records. No generated shader library required.
	echo 'static const unsigned char tr_mtl_metallib[] = {0}; static const unsigned tr_mtl_metallib_len = 1;' > "$out/tr_mtl_metallib.h"
	clang -std=gnu17 -fobjc-arc -O1 -w -Icode/qcommon -I"$out" -Wl,-dead_strip port/tests/latency_ring.m \
		-framework Metal -framework QuartzCore -framework Foundation -o "$out/ring"
	"$out/ring"
	python3 -B -m unittest discover -s port/tests -v
fi
