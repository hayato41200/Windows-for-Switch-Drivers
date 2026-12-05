<#
.SYNOPSIS
  H3: collect the ARM64 Vulkan pieces for the Switch test kit into
  <repo>\build\Vulkan-arm64 (build\ is not in git). drivers\SwitchGpu\build.ps1
  copies that folder into the kit as "vulkan" when it exists.

  - vulkan_nouveau.dll + nouveau_icd.json : Mesa NVK with nvkmd/swgpu (MIT)
  - vulkan-1.dll                          : Khronos Vulkan loader (Apache-2.0)
  - vulkaninfo.exe                        : Khronos Vulkan-Tools (Apache-2.0)
#>
param(
  [string]$MesaBuild = 'D:\Codex\h3\build-arm64',
  [string]$VkBuild = 'D:\Codex\h3\vk'
)
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$out = Join-Path $Root 'build\Vulkan-arm64'
if (Test-Path $out) { Remove-Item $out -Recurse -Force }
New-Item -ItemType Directory -Force $out | Out-Null
Copy-Item (Join-Path $MesaBuild 'src\nouveau\vulkan\vulkan_nouveau.dll') $out
Copy-Item (Join-Path $VkBuild 'b-loader\loader\vulkan-1.dll') $out
# W0: the standard loader (no unsafe file search) for System32 when Windows has none
$sysLoader = Join-Path $VkBuild 'b-loader-sys\loader\vulkan-1.dll'
if (Test-Path $sysLoader) { New-Item -ItemType Directory -Force (Join-Path $out 'system') | Out-Null; Copy-Item $sysLoader (Join-Path $out 'system') }
Copy-Item (Join-Path $VkBuild 'b-tools\vulkaninfo\vulkaninfo.exe') $out
# H4 test program (drivers\SwitchGpu\vktest\build-vktest.sh)
$vkh4 = Join-Path $Root 'build\vktest\vkh4.exe'
if (Test-Path $vkh4) { Copy-Item $vkh4 $out }
$vkh5 = Join-Path $Root 'build\vktest\vkh5.exe'
if (Test-Path $vkh5) { Copy-Item $vkh5 $out }
# H6: DXVK (Direct3D 9-11 on Vulkan, ARM64 build) and the D3D11 test
$dxvk = 'D:\Codex\h3\build-dxvk\src'
foreach ($d in @('d3d11\d3d11.dll', 'dxgi\dxgi.dll', 'd3d9\d3d9.dll', 'd3d10\d3d10core.dll')) { $f = Join-Path $dxvk $d; if (Test-Path $f) { Copy-Item $f $out } }
$d3dh6 = Join-Path $Root 'build\vktest\d3dh6.exe'
if (Test-Path $d3dh6) { Copy-Item $d3dh6 $out }
$d3dh6w = Join-Path $Root 'build\vktest\d3dh6w.exe'
if (Test-Path $d3dh6w) { Copy-Item $d3dh6w $out }
# A: OpenGL = Mesa WGL + Zink (build-arm64-gl) in vulkan\gl, with its own copy of the kit loader
$glBuild = 'D:\Codex\h3\build-arm64-gl'
$glFiles = @('src\gallium\targets\libgl-gdi\opengl32.dll', 'src\gallium\targets\wgl\libgallium_wgl.dll', 'subprojects\zlib-1.3.1\libz-1.dll')
if (Test-Path (Join-Path $glBuild $glFiles[0])) {
  $glOut = Join-Path $out 'gl'
  New-Item -ItemType Directory -Force $glOut | Out-Null
  foreach ($f in $glFiles) { Copy-Item (Join-Path $glBuild $f) $glOut }
  Copy-Item (Join-Path $VkBuild 'b-loader\loader\vulkan-1.dll') $glOut
  $glza = Join-Path $Root 'build\vktest\glza.exe'
  if (Test-Path $glza) { Copy-Item $glza $glOut }
}
# H5 window test (buildenv\build-cube.sh)
$cube = Join-Path $VkBuild 'b-cube\cube\vkcube.exe'
if (Test-Path $cube) { Copy-Item $cube $out }
# Relative library path: the loader resolves it next to the JSON file.
$icd = '{ "file_format_version": "1.0.1", "ICD": { "library_path": ".\\vulkan_nouveau.dll", "api_version": "1.4.363", "library_arch": "64" } }'
Set-Content -Path (Join-Path $out 'nouveau_icd.json') -Value $icd -Encoding ascii
$lic = @(
  'vulkan_nouveau.dll: Mesa 26.3.1 NVK (MIT) with the switchgpu nvkmd backend, see mesa\patches in Windows-for-Switch-Drivers.',
  'vulkan-1.dll: Khronos Vulkan-Loader vulkan-sdk-1.4.363.0 (Apache-2.0).',
  'vkh4.exe: H4 test program (MIT), drivers\SwitchGpu\vktest.',
  'd3d11.dll, dxgi.dll, d3d9.dll, d3d10core.dll: DXVK 2.7.1 (zlib license), ARM64 build, https://github.com/doitsujin/dxvk.',
  'd3dh6.exe, d3dh6w.exe: H6 test programs (MIT), drivers\SwitchGpu\vktest.',
  'gl\opengl32.dll, gl\libgallium_wgl.dll: Mesa 26.3.1 WGL + Zink (MIT); gl\libz-1.dll: zlib; gl\glza.exe: OpenGL test (MIT).',
  'vulkaninfo.exe, vkcube.exe: Khronos Vulkan-Tools vulkan-sdk-1.4.363.0 (Apache-2.0).',
  'Built with llvm-mingw 20261117 and Rust 1.100 (aarch64-pc-windows-gnullvm).'
)
Set-Content -Path (Join-Path $out 'NOTICE-vulkan.txt') -Value $lic -Encoding ascii
# B: x64 programs (Windows x64 emulation) use the x64 builds in build\Vulkan-x64,
# copied into the kit as "vulkan-x64" (mesa\buildenv\cross-x64.ini, build-x64-loader-dxvk.sh).
$x64 = Join-Path $Root 'build\Vulkan-x64'
if (Test-Path $x64) { Remove-Item $x64 -Recurse -Force }
$x64Nvk = 'D:\Codex\h3\build-x64\src\nouveau\vulkan\vulkan_nouveau.dll'
if (Test-Path $x64Nvk) {
  New-Item -ItemType Directory -Force $x64 | Out-Null
  Copy-Item $x64Nvk $x64
  Copy-Item (Join-Path $VkBuild 'b-loader-x64\loader\vulkan-1.dll') $x64
  foreach ($d in @('d3d11\d3d11.dll', 'dxgi\dxgi.dll')) { Copy-Item (Join-Path 'D:\Codex\h3\build-dxvk-x64\src' $d) $x64 }
  $cubeX64 = Join-Path $VkBuild 'b-cube-x64\cube\vkcube.exe'
  if (Test-Path $cubeX64) { Copy-Item $cubeX64 $x64 }
  foreach ($t in @('vkh5.exe', 'd3dh6.exe', 'd3dh6w.exe')) { $f = Join-Path $Root "build\vktest-x64\$t"; if (Test-Path $f) { Copy-Item $f $x64 } }
  Set-Content -Path (Join-Path $x64 'nouveau_icd.json') -Value $icd -Encoding ascii
  $licX64 = @(
    'x64 builds for x64 programs (Windows x64 emulation on ARM64):',
    'vulkan_nouveau.dll: Mesa 26.3.1 NVK (MIT) with the switchgpu nvkmd backend, see mesa\patches in Windows-for-Switch-Drivers.',
    'vulkan-1.dll: Khronos Vulkan-Loader vulkan-sdk-1.4.363.0 (Apache-2.0); vkcube.exe: Khronos Vulkan-Tools (Apache-2.0).',
    'd3d11.dll, dxgi.dll: DXVK 2.7.1 (zlib license), x64 build, https://github.com/doitsujin/dxvk.',
    'vkh5.exe, d3dh6.exe, d3dh6w.exe: test programs (MIT), drivers\SwitchGpu\vktest.',
    'Built with llvm-mingw 20261117 and Rust 1.100 (x86_64-pc-windows-gnullvm).'
  )
  Set-Content -Path (Join-Path $x64 'NOTICE-vulkan.txt') -Value $licX64 -Encoding ascii
}
Get-ChildItem $out -File -Recurse | ForEach-Object { '{0,-22} {1,10}  {2}' -f $_.Name, $_.Length, (Get-FileHash $_.FullName -Algorithm SHA256).Hash }
