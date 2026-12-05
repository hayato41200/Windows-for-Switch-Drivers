#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
LM=${LM:-/d/Codex/h3/tools/llvm-mingw-20261117-ucrt-x86_64}
OUT=${OUT:-../../../build/kmttest}
mkdir -p "$OUT"
"$LM/bin/aarch64-w64-mingw32-clang" -O2 -Wall -static -o "$OUT/kmttest.exe" kmttest.c -lgdi32
echo "built $OUT/kmttest.exe"
