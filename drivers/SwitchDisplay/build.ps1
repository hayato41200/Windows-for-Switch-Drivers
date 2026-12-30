<#
.SYNOPSIS
  Builds switchdisplay.sys (WDDM display-only, plain WDM entry) against the
  10.0.26100 WDK (the 10.0.19041 kit has no d3dkmdt.h) and makes a test kit:
  build\SwitchDisplay-<ver>-testkit(.zip) = kits\Switch-Display + sys/inf/cat + test certificate.
  release\Make-Release.ps1 takes everything the INF names from build\SwitchDisplay.
#>
param([switch]$NoSign)
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$Build = Join-Path $Root $(if ($NoSign) { 'build\SwitchDisplay-unsigned' } else { 'build\SwitchDisplay' })
$Inf = Join-Path $PSScriptRoot 'switchdisplay.inf'
# 1.13.9 (step 2b): GPU mode needs swrumd.dll (System32) and DXVK + NVK (System32\swrdxvk), as switchrender.inf had.
# 1.13.48: swrumd.dll forwards to swrumd_a64.dll / swrumd_x64.dll; x64 programs get their own set (System32\swrdxvk-x64).
$umds = @('swrumd.dll', 'swrumd_a64.dll', 'swrumd_x64.dll', 'swrumd_x86.dll', 'swrgl.dll', 'vulkan-1.dll' | ForEach-Object { Join-Path $Root "build\swrumd\$_" })
& bash (Join-Path $Root 'drivers/SwitchRender/umd/build-umd.sh')
if ($LASTEXITCODE -ne 0 -or @($umds | Where-Object { -not (Test-Path $_) }).Count) { throw 'swrumd.dll build failed' }
$vk = Join-Path $Root 'build\Vulkan-arm64'
$dx = Join-Path $Root 'build\swrdxvk-display'
if (Test-Path $dx) { Remove-Item $dx -Recurse -Force }
New-Item -ItemType Directory -Force $dx | Out-Null
# 1.13.68: DXVK's d3d9 too (Direct3D 9 programs, swrumd OpenAdapter)
$map = [ordered]@{ 'd3d11.dll' = 'swr_d3d11.dll'; 'd3d9.dll' = 'swr_d3d9.dll'; 'dxgi.dll' = 'swr_dxgi.dll'; 'vulkan-1.dll' = 'vulkan-1.dll'; 'vulkan_nouveau.dll' = 'vulkan_nouveau.dll'; 'nouveau_icd.json' = 'nouveau_icd.json' }
foreach ($k in $map.Keys) {
    $src = Join-Path $vk $k
    if (-not (Test-Path $src)) { throw "missing $src (build the ARM64 Vulkan/DXVK set first)" }
    Copy-Item $src (Join-Path $dx $map[$k]) -Force
}
# 1.13.43 (step 2e): the standard Khronos loader for ordinary programs. SwitchCenter puts it into System32
# as vulkan-1.dll when Windows has none (the other one above allows the search swrumd needs).
$sysLoader = Join-Path $vk 'system\vulkan-1.dll'
if (-not (Test-Path $sysLoader)) { throw "missing $sysLoader" }
Copy-Item $sysLoader (Join-Path $dx 'vulkan-1-system.dll') -Force
# 1.13.74: the same loader for x64 and 32-bit programs; System32\vulkan-1.dll itself only forwards (vulkan-1-fwd.dll)
foreach ($k in 'x64', 'x86') {
    $src = Join-Path $Root "build\Vulkan-$k\system\vulkan-1.dll"
    if (-not (Test-Path $src)) { throw "missing $src (build the $k Vulkan loader first)" }
    Copy-Item $src (Join-Path $dx "vulkan-1-system_$k.dll") -Force
}
Copy-Item (Join-Path $Root 'build\swrumd\vulkan-1.dll') (Join-Path $dx 'vulkan-1-fwd.dll') -Force
$umds = @($umds | Where-Object { $_ -notlike '*vulkan-1.dll' })
$vkX = Join-Path $Root 'build\Vulkan-x64'
$mapX = [ordered]@{ 'd3d11.dll' = 'swr_d3d11_x64.dll'; 'd3d9.dll' = 'swr_d3d9_x64.dll'; 'dxgi.dll' = 'swr_dxgi_x64.dll'; 'vulkan-1.dll' = 'vulkan-1_x64.dll'; 'vulkan_nouveau.dll' = 'vulkan_nouveau_x64.dll'; 'nouveau_icd.json' = 'nouveau_icd_x64.json' }
foreach ($k in $mapX.Keys) {
    $src = Join-Path $vkX $k
    if (-not (Test-Path $src)) { throw "missing $src (build the x64 Vulkan/DXVK set first)" }
    Copy-Item $src (Join-Path $dx $mapX[$k]) -Force
}
# 1.13.58: 32-bit programs (SysWOW64\swrumd.dll + SysWOW64\swrdxvk)
$vk32 = Join-Path $Root 'build\Vulkan-x86'
$map32 = [ordered]@{ 'd3d11.dll' = 'swr_d3d11_x86.dll'; 'd3d9.dll' = 'swr_d3d9_x86.dll'; 'dxgi.dll' = 'swr_dxgi_x86.dll'; 'vulkan-1.dll' = 'vulkan-1_x86.dll'; 'vulkan_nouveau.dll' = 'vulkan_nouveau_x86.dll'; 'nouveau_icd.json' = 'nouveau_icd_x86.json' }
foreach ($k in $map32.Keys) {
    $src = Join-Path $vk32 $k
    if (-not (Test-Path $src)) { throw "missing $src (build the x86 Vulkan/DXVK set first)" }
    Copy-Item $src (Join-Path $dx $map32[$k]) -Force
}
# 1.13.73: Mesa's OpenGL (Zink) for the three kinds of programs
foreach ($k in 'arm64:a64', 'x64:x64', 'x86:x86') {
    $src = Join-Path $Root ('build\Vulkan-{0}\gl\libgallium_wgl.dll' -f ($k -split ':')[0])
    if (-not (Test-Path $src)) { throw "missing $src (build Mesa's OpenGL first)" }
    Copy-Item $src (Join-Path $dx ('swrgl_{0}.dll' -f ($k -split ':')[1])) -Force
}
$dxFiles = @(@($map.Values) + 'vulkan-1-system.dll' + 'vulkan-1-system_x64.dll' + 'vulkan-1-system_x86.dll' + 'vulkan-1-fwd.dll' + @($mapX.Values) + @($map32.Values) + 'swrgl_a64.dll' + 'swrgl_x64.dll' + 'swrgl_x86.dll' | ForEach-Object { Join-Path $dx $_ })
# libcntpr.lib: __security_push_cookie / __security_pop_cookie used by displib.lib on ARM64.
& (Join-Path $Root 'tools\Build-Driver.ps1') -Wdm -Name switchdisplay -Sources (Join-Path $PSScriptRoot 'src\switchdisplay.c') `
  -Libs displib.lib, libcntpr.lib, aux_klib.lib -Inf $Inf -ExtraFiles ($umds + $dxFiles) -OutDir $Build -Wdk 10.0.26100.0 -Ntddi 0x0A00000C -NoSign:$NoSign

$ver = (Select-String -Path $Inf -Pattern '^\s*DriverVer\s*=\s*[^,]+,\s*(\S+)').Matches[0].Groups[1].Value
$suffix = if ($NoSign) { '-unsigned' } else { '' }
$kit = Join-Path $Root "build\SwitchDisplay-$ver-testkit$suffix"
if (Test-Path $kit) { Remove-Item $kit -Recurse -Force }
New-Item -ItemType Directory -Force $kit | Out-Null
Copy-Item (Join-Path $Root 'kits\Switch-Display\*') $kit -Recurse
foreach ($ext in 'sys', 'inf') { Copy-Item (Join-Path $Build "switchdisplay.$ext") $kit }
foreach ($f in $umds) { Copy-Item (Join-Path $Build (Split-Path $f -Leaf)) $kit }
foreach ($f in $dxFiles) { Copy-Item (Join-Path $Build (Split-Path $f -Leaf)) $kit }
Copy-Item (Join-Path $Root 'mesa\licenses') $kit -Recurse
if ($NoSign) {
    $inf2cat = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\bin\10.0.26100.0\x86\Inf2Cat.exe'
    & $inf2cat "/driver:$kit" '/os:10_VB_ARM64' '/uselocaltime'
    if ($LASTEXITCODE -ne 0) { throw 'Inf2Cat failed (switchdisplay)' }
    Set-Content (Join-Path $kit 'UNSIGNED.txt') 'Unsigned build. Sign before installing.' -Encoding ASCII
} else {
    Copy-Item (Join-Path $Build 'switchdisplay.cat') $kit
    Copy-Item (Join-Path $Root 'tools\cert\SwitchWOA-Test.cer') $kit
}
$zip = "$kit.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path (Join-Path $kit '*') -DestinationPath $zip -CompressionLevel Optimal
Write-Host "Test kit: $zip"
Write-Host ('switchdisplay.sys SHA256 {0}' -f (Get-FileHash -Algorithm SHA256 (Join-Path $Build 'switchdisplay.sys')).Hash)
