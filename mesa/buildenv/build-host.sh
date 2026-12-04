#!/bin/bash
# Build Mesa's host tools (mesa_clc, vtn_bindgen2) in MSYS2 mingw64 for the H3 cross build.
set -e
export PATH=/mingw64/bin:/usr/bin:$PATH
cd /d/Codex/h3/mesa
meson setup ../build-host --prefix=/d/Codex/h3/hosttools -Dbuildtype=release \
  -Dvulkan-drivers= -Dgallium-drivers= -Dplatforms= -Dopengl=false -Dgles1=disabled -Dgles2=disabled \
  -Dglx=disabled -Degl=disabled -Dllvm=enabled -Dshared-llvm=enabled \
  -Dmesa-clc=enabled -Dinstall-mesa-clc=true -Dprecomp-compiler=enabled -Dinstall-precomp-compiler=true \
  -Dzstd=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dbuild-tests=false
ninja -C ../build-host src/compiler/clc/mesa_clc.exe src/compiler/spirv/vtn_bindgen2.exe
