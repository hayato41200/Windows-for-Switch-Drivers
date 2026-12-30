#!/bin/bash
# Build the Khronos Vulkan loader and vulkaninfo for Windows ARM64 (H3).
set -e
export PATH=/mingw64/bin:/usr/bin:$PATH
V=/d/Codex/h3/vk
TC=$V/toolchain-arm64.cmake
cmake -S $V/Vulkan-Headers -B $V/b-headers -G Ninja -DCMAKE_INSTALL_PREFIX=$V/install -DCMAKE_TOOLCHAIN_FILE=$TC >/dev/null
cmake --install $V/b-headers >/dev/null
cmake -S $V/Vulkan-Loader -B $V/b-loader -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=$V/install \
  -DCMAKE_TOOLCHAIN_FILE=$TC -DCMAKE_PREFIX_PATH=$V/install -DBUILD_TESTS=OFF -DUPDATE_DEPS=OFF -DLOADER_USE_UNSAFE_FILE_SEARCH=ON
cmake --build $V/b-loader
cmake --install $V/b-loader
cmake -S $V/Vulkan-Tools -B $V/b-tools -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=$V/install \
  -DCMAKE_TOOLCHAIN_FILE=$TC -DCMAKE_PREFIX_PATH=$V/install -DBUILD_CUBE=OFF -DBUILD_ICD=OFF -DBUILD_TESTS=OFF -DUPDATE_DEPS=OFF -DLOADER_USE_UNSAFE_FILE_SEARCH=ON
cmake --build $V/b-tools --target vulkaninfo
find $V/b-loader $V/b-tools -name "*.exe" -o -name "vulkan-1.dll" | head
# W0: a standard loader (no LOADER_USE_UNSAFE_FILE_SEARCH) for installing into System32;
# the ICD is then found through HKLM\SOFTWARE\Khronos\Vulkan\Drivers, which also works elevated.
cmake -S $V/Vulkan-Loader -B $V/b-loader-sys -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE=$TC -DCMAKE_PREFIX_PATH=$V/install -DBUILD_TESTS=OFF -DUPDATE_DEPS=OFF -DLOADER_USE_UNSAFE_FILE_SEARCH=OFF >/dev/null
cmake --build $V/b-loader-sys
ls -la $V/b-loader-sys/loader/vulkan-1.dll
# 1.13.74: the same loader for x64 and 32-bit programs (System32\swrvk_x64.dll, SysWOW64\vulkan-1.dll of switchdisplay)
for a in x64 x86; do
  cmake -S $V/Vulkan-Loader -B $V/b-loader-sys-$a -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=$V/toolchain-$a.cmake \
    -DCMAKE_PREFIX_PATH=$V/install -DBUILD_TESTS=OFF -DUPDATE_DEPS=OFF -DLOADER_USE_UNSAFE_FILE_SEARCH=OFF >/dev/null
  cmake --build $V/b-loader-sys-$a
  ls -la $V/b-loader-sys-$a/loader/vulkan-1.dll
done
