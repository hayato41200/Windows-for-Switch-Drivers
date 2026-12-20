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
$umd = Join-Path $Root 'build\swrumd\swrumd.dll'
& bash (Join-Path $Root 'drivers/SwitchRender/umd/build-umd.sh')
if ($LASTEXITCODE -ne 0 -or -not (Test-Path $umd)) { throw 'swrumd.dll build failed' }
$vk = Join-Path $Root 'build\Vulkan-arm64'
$dx = Join-Path $Root 'build\swrdxvk-display'
if (Test-Path $dx) { Remove-Item $dx -Recurse -Force }
New-Item -ItemType Directory -Force $dx | Out-Null
$map = [ordered]@{ 'd3d11.dll' = 'swr_d3d11.dll'; 'dxgi.dll' = 'swr_dxgi.dll'; 'vulkan-1.dll' = 'vulkan-1.dll'; 'vulkan_nouveau.dll' = 'vulkan_nouveau.dll'; 'nouveau_icd.json' = 'nouveau_icd.json' }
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
$dxFiles = @(@($map.Values) + 'vulkan-1-system.dll' | ForEach-Object { Join-Path $dx $_ })
# libcntpr.lib: __security_push_cookie / __security_pop_cookie used by displib.lib on ARM64.
& (Join-Path $Root 'tools\Build-Driver.ps1') -Wdm -Name switchdisplay -Sources (Join-Path $PSScriptRoot 'src\switchdisplay.c') `
  -Libs displib.lib, libcntpr.lib -Inf $Inf -ExtraFiles (@($umd) + $dxFiles) -OutDir $Build -Wdk 10.0.26100.0 -Ntddi 0x0A00000C -NoSign:$NoSign

$ver = (Select-String -Path $Inf -Pattern '^\s*DriverVer\s*=\s*[^,]+,\s*(\S+)').Matches[0].Groups[1].Value
$suffix = if ($NoSign) { '-unsigned' } else { '' }
$kit = Join-Path $Root "build\SwitchDisplay-$ver-testkit$suffix"
if (Test-Path $kit) { Remove-Item $kit -Recurse -Force }
New-Item -ItemType Directory -Force $kit | Out-Null
Copy-Item (Join-Path $Root 'kits\Switch-Display\*') $kit -Recurse
foreach ($ext in 'sys', 'inf') { Copy-Item (Join-Path $Build "switchdisplay.$ext") $kit }
Copy-Item (Join-Path $Build 'swrumd.dll') $kit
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
