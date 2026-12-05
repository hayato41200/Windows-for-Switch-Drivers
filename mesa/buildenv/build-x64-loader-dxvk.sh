set -e
export PATH=/c/msys64/mingw64/bin:/c/msys64/usr/bin:/d/Codex/h3/venv/Scripts:$PATH
V=/d/Codex/h3/vk
TC=$V/toolchain-x64.cmake
cmake -S $V/Vulkan-Loader -B $V/b-loader-x64 -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=$V/install-x64 \
  -DCMAKE_TOOLCHAIN_FILE=$TC -DCMAKE_PREFIX_PATH=$V/install -DVulkanHeaders_DIR=$V/install/share/cmake/VulkanHeaders -DBUILD_TESTS=OFF -DUPDATE_DEPS=OFF -DLOADER_USE_UNSAFE_FILE_SEARCH=ON > /tmp/lx64.log 2>&1 || { tail -20 /tmp/lx64.log; exit 1; }
cmake --build $V/b-loader-x64 2>&1 | tail -3
ls -la $V/b-loader-x64/loader/vulkan-1.dll
cd /d/Codex/h3/dxvk
meson setup ../build-dxvk-x64 --cross-file=build-winx64-llvm.txt -Dbuildtype=release 2>&1 | tail -3
ninja -C ../build-dxvk-x64 2>&1 | tail -3
ls ../build-dxvk-x64/src/d3d11/d3d11.dll ../build-dxvk-x64/src/dxgi/dxgi.dll
