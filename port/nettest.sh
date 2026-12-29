#!/bin/bash
# The network unit tests that came with the ports from openmohaa-server (the Vulkan side's ctest: test_huffman_table,
# test_sector, test_snapshot_send, test_snapshot_store, test_send_queue): the Huffman code table against the tree walk,
# bit for bit (code/qcommon/huffman.cpp), the world sectors' entity lists (code/server/sv_sector.h), which clients get a
# snapshot and whether a client's own entity history still reaches a delta's base (SV_IsValidSnapshotClient,
# SV_ClientHasEntityHistory, code/server/server.h), the shared entity states of the snapshot ring
# (code/server/sv_snapshot_store.h) and the per-client send queue (SV_Netchan_Append, SV_Netchan_Pop); and the clock a
# player's commands run on (code/fgame/g_playermove.h).
# Built into build.noindex/nettest/ and run, ~5 s.
#   port/nettest.sh
set -euo pipefail
source "$(dirname "$0")/env.sh"

OUT="$OMM_BUILD/nettest"
mkdir -p "$OUT"
C="$OMM_ROOT/code"
INC=(-D_LINUX=1 -I"$C/gamespy/common" -I"$C/gamespy/gcdkey" -I"$C/qcommon" -I"$C/script")

for t in test_sector test_snapshot_send test_snapshot_store test_send_queue; do
	clang -std=gnu17 -O2 -g -w "${INC[@]}" "$C/server/tests/$t.c" -o "$OUT/$t"
	"$OUT/$t"
done

# a client's own entity is in its snapshot once (SV_BuildClientSnapshot; -dead_strip drops what sends it)
clang -std=gnu17 -O2 -g -w -Wl,-dead_strip "${INC[@]}" "$C/server/tests/test_snapshot_own_entity.c" "$C/qcommon/q_math.c" -o "$OUT/test_snapshot_own_entity"
"$OUT/test_snapshot_own_entity"

clang -std=gnu17 -O2 -g -w "${INC[@]}" -c "$C/qcommon/q_shared.c" -o "$OUT/q_shared.o"
clang -std=gnu17 -O2 -g -w "${INC[@]}" -c "$C/qcommon/common_light.c" -o "$OUT/common_light.o"
clang++ -std=gnu++17 -O2 -g -w "${INC[@]}" "$C/qcommon/tests/test_huffman_table.cpp" "$C/qcommon/huffman.cpp" \
	"$OUT/q_shared.o" "$OUT/common_light.o" -o "$OUT/test_huffman_table"
"$OUT/test_huffman_table"

clang++ -std=gnu++17 -O2 -g -w "${INC[@]}" "$C/fgame/tests/test_playermove.cpp" -o "$OUT/test_playermove"
"$OUT/test_playermove"

clang++ -std=gnu++17 -O2 -g -w "${INC[@]}" "$C/fgame/tests/test_vote_state.cpp" -o "$OUT/test_vote_state"
"$OUT/test_vote_state"

clang -std=gnu17 -O2 -g -w "${INC[@]}" "$C/client/tests/test_rcon.c" -o "$OUT/test_rcon"
"$OUT/test_rcon"
