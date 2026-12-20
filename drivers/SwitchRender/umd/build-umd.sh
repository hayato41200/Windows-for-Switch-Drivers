#!/bin/bash
# Builds swrumd.dll (ARM64) with llvm-mingw against the WDK d3d10umddi.h.
set -euo pipefail
cd "$(dirname "$0")"
LM=${LM:-/d/Codex/h3/tools/llvm-mingw-20261117-ucrt-x86_64}
WDK=${WDK:-"/c/Program Files (x86)/Windows Kits/10/Include/10.0.26100.0"}
OUT=${OUT:-../../../build/swrumd}
mkdir -p "$OUT"
"$LM/bin/aarch64-w64-mingw32-clang" -O2 -Wall -shared -static -o "$OUT/swrumd.dll" swrumd.c \
  -idirafter "$WDK/um" -idirafter "$WDK/shared" -idirafter "${MESA_INC:-/d/Codex/h3/mesa/include}" -Wl,--kill-at -ldxguid -lgdi32 -luser32 -lcfgmgr32 -ladvapi32
echo "built $OUT/swrumd.dll"
