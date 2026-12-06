#!/bin/bash
# W7a: the H6 Direct3D 11 tests (drivers/SwitchGpu/vktest) for the render kit,
# run there with -swr (switchrender adapter, D3D11 runtime + swrumd.dll).
set -euo pipefail
cd "$(dirname "$0")"
LM=${LM:-/d/Codex/h3/tools/llvm-mingw-20261117-ucrt-x86_64}
SRC=../../SwitchGpu/vktest
OUT=${OUT:-../../../build/d3dh6}
mkdir -p "$OUT"
"$LM/bin/aarch64-w64-mingw32-clang" -O2 -Wall -o "$OUT/d3dh6.exe" "$SRC/d3dh6.c" -ld3d11 -ldxgi -ldxguid -static
"$LM/bin/aarch64-w64-mingw32-clang" -O2 -Wall -o "$OUT/d3dh6w.exe" "$SRC/d3dh6w.c" -ld3d11 -ldxgi -ldxguid -lgdi32 -luser32 -static
echo "built $OUT/d3dh6.exe $OUT/d3dh6w.exe"
