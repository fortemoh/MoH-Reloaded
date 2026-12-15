#!/bin/bash
# Offline gameplay and menu fixtures. No game data or network services.
set -euo pipefail
source "$(dirname "$0")/env.sh"
cd "$OMM_ROOT"
out="$OMM_BUILD/compat"
mkdir -p "$out"
flags=(-Icode -Icode/qcommon -Icode/fgame -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -w)
clang -std=gnu17 "${flags[@]}" -c code/qcommon/q_shared.c -o "$out/q_shared.o"
clang++ -std=gnu++17 "${flags[@]}" -DCGAME_DLL -Wl,-dead_strip port/tests/quickmessages.cpp \
	code/cgame/cg_ui.cpp code/fgame/bg_misc.cpp "$out/q_shared.o" -o "$out/quickmessages"
"$out/quickmessages"
sed -n '/Search for free locations next to spawnpoints/,/spot = GetRandomSpawnpointFromList/{ /spot = GetRandomSpawnpointFromList/!p; }' \
	code/fgame/dm_manager.cpp > "$out/adjacent.inc"
clang++ -std=gnu++17 "${flags[@]}" -I"$out" port/tests/adjacent_spawns.cpp -o "$out/adjacent"
"$out/adjacent"
for test in ladder crate spawn_pick; do
	clang++ -std=gnu++17 "${flags[@]}" "code/fgame/tests/test_$test.cpp" -o "$out/$test"
	"$out/$test"
done
clang -std=gnu17 "${flags[@]}" -DCGAME_DLL -Wl,-dead_strip port/tests/followeyes.c \
	code/qcommon/{q_math.c,common_light.c} "$out/q_shared.o" -o "$out/followeyes"
"$out/followeyes"
sed -n '/^static void Draw_Tile(/,/^\/\*/ { /^\/\*/!p; }' code/renderer_metal/tr_draw.c > "$out/tiles.inc"
clang -std=gnu17 "${flags[@]}" -I"$out" port/tests/tiles.c -o "$out/tiles"
"$out/tiles"
clang -std=gnu17 "${flags[@]}" -Wl,-dead_strip port/tests/discord.c "$out/q_shared.o" \
	code/qcommon/common_light.c -o "$out/discord"
"$out/discord"
