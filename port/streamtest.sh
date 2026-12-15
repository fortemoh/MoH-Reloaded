#!/bin/bash
set -euo pipefail
source "$(dirname "$0")/env.sh"
cd "$OMM_ROOT"
clang++ -D_LINUX=1 -DAPP_MODULE -std=gnu++17 -Icode/qcommon -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Wl,-dead_strip code/client/tests/test_stream.cpp code/uilib/ucolor.cpp -o "$OMM_BUILD/test_stream"
"$OMM_BUILD/test_stream"
