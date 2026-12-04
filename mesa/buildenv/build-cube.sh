#!/bin/bash
# Build vkcube (Khronos Vulkan-Tools, prebuilt SPIR-V .inc) for Windows ARM64 (H5).
set -e
export PATH=/mingw64/bin:/usr/bin:$PATH
V=/d/Codex/h3/vk
TC=$V/toolchain-arm64.cmake
cmake -S $V/Vulkan-Tools -B $V/b-cube -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=$V/install \
  -DCMAKE_TOOLCHAIN_FILE=$TC -DCMAKE_PREFIX_PATH=$V/install -DBUILD_CUBE=ON -DBUILD_VULKANINFO=OFF -DBUILD_ICD=OFF \
  -DBUILD_TESTS=OFF -DUPDATE_DEPS=OFF -DGLSLANG_VALIDATOR=GLSLANG_VALIDATOR-NOTFOUND >/dev/null
cmake --build $V/b-cube --target vkcube
find $V/b-cube -name "vkcube*.exe"
