<#
.SYNOPSIS
  H6: build DXVK 2.7.1 (Direct3D 9-11 on Vulkan) for Windows ARM64 with llvm-mingw.
  Needs: git, the H3 build environment (D:\Codex\h3: llvm-mingw, venv with meson),
  MSYS2 mingw64 glslang (pacman -S mingw-w64-x86_64-glslang) and ninja.
  Output: <Out>\src\{d3d11,dxgi,d3d9,d3d10}\*.dll; mesa\buildenv\package.ps1 copies them into the kit.
#>
param(
  [string]$H3 = 'D:\Codex\h3',
  [string]$Out = 'D:\Codex\h3\build-dxvk'
)
$ErrorActionPreference = 'Stop'
. (Join-Path $H3 'env.ps1')
$env:PATH = "C:\msys64\mingw64\bin;$env:PATH"
$src = Join-Path $H3 'dxvk'
if (-not (Test-Path $src)) {
  git clone --depth 1 --branch v2.7.1 --recurse-submodules --shallow-submodules https://github.com/doitsujin/dxvk.git $src
  git -C $src apply (Join-Path $PSScriptRoot 'dxvk-2.7.1-libcxx22.patch')
  git -C $src apply (Join-Path $PSScriptRoot 'dxvk-2.7.1-swgpu-share.patch')   # W8a: shared textures through switchgpu
  git -C $src apply (Join-Path $PSScriptRoot 'dxvk-2.7.1-nvk-descriptor-sets.patch')   # 1.13.57: constants through hardware constant buffers
  git -C $src apply (Join-Path $PSScriptRoot 'dxvk-2.7.1-out-of-memory.patch')   # 1.13.59: an error instead of a crash when memory runs out
  git -C $src apply (Join-Path $PSScriptRoot 'dxvk-2.7.1-device-lost.patch')   # 1.13.72: a program does not wait for ever after the GPU was restarted
}
$lm = (Join-Path $H3 'tools\llvm-mingw-20261117-ucrt-x86_64\bin') -replace '\', '/'
$cross = Join-Path $src 'build-winarm64.txt'
(Get-Content (Join-Path $PSScriptRoot 'build-winarm64.txt.in') -Raw).Replace('@LLVM_MINGW_BIN@', $lm) | Set-Content -Path $cross -Encoding ascii
if (-not (Test-Path $Out)) { meson setup --cross-file $cross --buildtype release $Out $src }
ninja -C $Out
'built: ' + (Get-ChildItem $Out -Recurse -Filter *.dll | Where-Object { $_.Name -match '^(d3d11|dxgi|d3d9|d3d10core)\.dll$' } | ForEach-Object { $_.FullName }) -join ', '
