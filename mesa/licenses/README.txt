Licences of the GPU mode parts in the switchdisplay package
==========================================================

swrumd.dll
  This project (MIT), drivers/SwitchRender/umd in
  https://github.com/hayato41200/Windows-for-Switch-Drivers

vulkan_nouveau.dll, nouveau_icd.json
  Mesa 26.3.1 NVK with mesa/patches of this project: Mesa-license.rst, Mesa-MIT.txt
  Linked in: zlib 1.3.1 (zlib-LICENSE.txt), rustc-hash 2.1.1 (rustc-hash-MIT.txt),
  the Rust standard library (Rust-std-COPYRIGHT.html), DirectX-Headers
  (DirectX-Headers-MIT.txt), BLAKE3 (Apache-2.0.txt)
  libelf (LGPL) is not used any more.

swr_d3d11.dll, swr_dxgi.dll
  DXVK 2.7.1 with mesa/buildenv/dxvk of this project: DXVK-zlib.txt
  Linked in: libdisplay-info (libdisplay-info-MIT.txt)

vulkan-1.dll, vulkan-1-system.dll
  Khronos Vulkan-Loader vulkan-sdk-1.4.363.0: Vulkan-Loader-LICENSE.txt,
  Vulkan-Loader-MIT.txt, Apache-2.0.txt

All of them: built with llvm-mingw 20261117 (llvm-mingw-LICENSE.txt,
  COPYING.MinGW-w64-runtime.txt, COPYING.winpthreads.txt)

No NVIDIA firmware is included.
