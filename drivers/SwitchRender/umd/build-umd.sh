#!/bin/bash
# Builds the user-mode driver with llvm-mingw against the WDK d3d10umddi.h:
#   swrumd_a64.dll, swrumd_x64.dll  the driver itself for ARM64 and for emulated x64 programs
#   swrumd.dll                      ARM64X, only a forwarder: each kind of process is forwarded to its own one
set -euo pipefail
cd "$(dirname "$0")"
LM=${LM:-/d/Codex/h3/tools/llvm-mingw-20261117-ucrt-x86_64}
WDK=${WDK:-"/c/Program Files (x86)/Windows Kits/10/Include/10.0.26100.0"}
OUT=${OUT:-../../../build/swrumd}
mkdir -p "$OUT"
for a in aarch64:a64 x86_64:x64; do
  "$LM/bin/${a%%:*}-w64-mingw32-clang" -O2 -Wall -shared -static -o "$OUT/swrumd_${a##*:}.dll" swrumd.c d3d9route.c \
    -idirafter "$WDK/um" -idirafter "$WDK/shared" -idirafter "${MESA_INC:-/d/Codex/h3/mesa/include}" -Wl,--kill-at -ldxguid -lgdi32 -luser32 -lcfgmgr32 -ladvapi32
done
# swrumd_x86.dll: 32-bit programs, installed as SysWOW64\swrumd.dll (no forwarder needed there)
"$LM/bin/i686-w64-mingw32-clang" -O2 -Wall -Wno-c23-extensions -shared -static -o "$OUT/swrumd_x86.dll" swrumd.c d3d9route.c \
  -idirafter "$WDK/um" -idirafter "$WDK/shared" -idirafter "${MESA_INC:-/d/Codex/h3/mesa/include}" -Wl,--kill-at -ldxguid -lgdi32 -luser32 -lcfgmgr32 -ladvapi32
"$LM/bin/aarch64-w64-mingw32-clang" -O2 -c forward/loadcfg.c -o "$OUT/fwd_n.o"
"$LM/bin/arm64ec-w64-mingw32-clang" -O2 -c forward/loadcfg.c -o "$OUT/fwd_e.o"
"$LM/bin/arm64ec-w64-mingw32-clang" -c forward/chpe.s -o "$OUT/fwd_chpe.o"
MSYS2_ARG_CONV_EXCL='*' "$LM/bin/ld.lld.exe" -flavor link /nologo /dll /noentry /nodefaultlib /machine:arm64x \
  /defArm64Native:forward/arm64.def /def:forward/x64.def "$OUT/fwd_n.o" "$OUT/fwd_e.o" "$OUT/fwd_chpe.o" "/out:$OUT/swrumd.dll"
# both halves must be there, or x64 programs fail with 0x800700C1 again
R=$("$LM/bin/llvm-readobj.exe" --file-headers --coff-exports "$OUT/swrumd.dll")
grep -q 'ARM64X' <<<"$R" && grep -q 'swrumd_a64.OpenAdapter$' <<<"$R" && grep -q 'swrumd_x64.OpenAdapter$' <<<"$R" && grep -q 'swrumd_a64.OpenAdapter10_2' <<<"$R" && grep -q 'swrumd_x64.OpenAdapter10_2' <<<"$R" || { echo "swrumd.dll: not a two-sided forwarder" >&2; exit 1; }
# swrgl.dll: the same kind of forwarder for OpenGL, to Mesa's libgallium_wgl.dll as swrgl_a64.dll / swrgl_x64.dll
MSYS2_ARG_CONV_EXCL='*' "$LM/bin/ld.lld.exe" -flavor link /nologo /dll /noentry /nodefaultlib /machine:arm64x \
  /defArm64Native:forward/gl-arm64.def /def:forward/gl-x64.def "$OUT/fwd_n.o" "$OUT/fwd_e.o" "$OUT/fwd_chpe.o" "/out:$OUT/swrgl.dll"
R=$("$LM/bin/llvm-readobj.exe" --file-headers --coff-exports "$OUT/swrgl.dll")
grep -q 'ARM64X' <<<"$R" && grep -q 'swrgl_a64.DrvSetContext$' <<<"$R" && grep -q 'swrgl_x64.DrvSetContext$' <<<"$R" || { echo "swrgl.dll: not a two-sided forwarder" >&2; exit 1; }
# vulkan-1.dll of System32: Khronos' loader for both kinds of programs, as swrvk_a64.dll / swrvk_x64.dll
"$LM/bin/llvm-windres" -O coff --target=aarch64-w64-mingw32 -I "$LM/generic-w64-mingw32/include" forward/vk.rc "$OUT/fwd_vk.o"
MSYS2_ARG_CONV_EXCL='*' "$LM/bin/ld.lld.exe" -flavor link /nologo /dll /noentry /nodefaultlib /machine:arm64x \
  /defArm64Native:forward/vk-arm64.def /def:forward/vk-x64.def "$OUT/fwd_n.o" "$OUT/fwd_e.o" "$OUT/fwd_chpe.o" "$OUT/fwd_vk.o" "/out:$OUT/vulkan-1.dll"
R=$("$LM/bin/llvm-readobj.exe" --file-headers --coff-exports "$OUT/vulkan-1.dll")
grep -q 'ARM64X' <<<"$R" && grep -q 'swrvk_a64.vkCmdDraw$' <<<"$R" && grep -q 'swrvk_x64.vkCmdDraw$' <<<"$R" || { echo "vulkan-1.dll: not a two-sided forwarder" >&2; exit 1; }
rm -f "$OUT/vulkan-1.lib"
rm -f "$OUT"/fwd_*.o "$OUT/swrumd.lib" "$OUT/swrgl.lib"
echo "built $OUT/swrumd.dll, swrumd_a64.dll, swrumd_x64.dll, swrumd_x86.dll"
