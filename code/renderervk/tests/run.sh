#!/bin/bash
# Run from source root with an existing CMake build directory.
set -euo pipefail
ulimit -c 0
here=$(cd "$(dirname "$0")" && pwd)
sdl=$(realpath "${SDL3_DIR:?}/../../..")
out=$(mktemp -d)
trap 'rm -rf -- "$out"' EXIT
for probe in terrain lifetime worker reject framelog; do
  flags=(-std=gnu17 -O1 -g -fno-omit-frame-pointer -DNDEBUG -DREF_DLL=1 -DUSE_RENDERER_DLOPEN -D_LINUX=1
         -Icode/qcommon -Icode/renderervk -I"$1/generated" -I"$sdl/include" -ffunction-sections -fdata-sections
         -Wl,--gc-sections -no-pie -fsanitize="${SANITIZERS:-address,undefined}" -fno-sanitize-recover=all)
  "${CC:-cc}" "${flags[@]}" "$here/$probe.c" -L"$sdl/lib" -Wl,-rpath,"$sdl/lib" -lSDL3 -lm -pthread -o "$out/$probe"
  timeout 10s "$out/$probe"
done
