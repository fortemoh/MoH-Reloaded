#!/bin/bash
# ThreadSanitizer test of tr_mtl.m with a controlled drawable source. No shader library needed.
set -euo pipefail
source "$(dirname "$0")/env.sh"
out="$OMM_BUILD/late"
mkdir -p "$out"
echo 'static const unsigned char tr_mtl_metallib[1]; static const unsigned tr_mtl_metallib_len;' > "$out/tr_mtl_metallib.h"
clang -O1 -g -fsanitize=thread -fobjc-arc -I"$out" -Wl,-dead_strip -framework Foundation -framework Metal \
    -framework QuartzCore "$OMM_PORT/latetest.m" -o "$out/latetest"
perl -e 'alarm 60; exec { $ARGV[0] } @ARGV or die "exec $ARGV[0]: $!\n"' "$out/latetest"
