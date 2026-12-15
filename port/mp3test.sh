#!/bin/bash
# Offline registration test with a counted file source and mixer, no game data.
set -euo pipefail
source "$(dirname "$0")/env.sh"
cd "$OMM_ROOT"
clang++ -D_LINUX=1 -DAPP_MODULE -std=gnu++17 -Icode/qcommon -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Wl,-dead_strip code/client/{snd_dma_new.cpp,snd_mem_new.cpp,tests/test_resident_mp3.cpp} code/uilib/ucolor.cpp -o "$OMM_BUILD/test_mp3"
"$OMM_BUILD/test_mp3"
