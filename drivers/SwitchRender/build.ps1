<#
.SYNOPSIS
  Builds switchrender.sys (WDDM render-only, plain WDM entry) against the
  10.0.26100 WDK (the 10.0.19041 kit has no d3dkmdt.h) and makes a test kit:
  build\SwitchRender-<ver>-testkit(.zip) = kits\Switch-Render + sys/inf/cat + test certificate.
  Not part of the OTA release yet.
#>
param([switch]$NoSign)
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$Build = Join-Path $Root $(if ($NoSign) { 'build\SwitchRender-unsigned' } else { 'build\SwitchRender' })
$Inf = Join-Path $PSScriptRoot 'switchrender.inf'
# W6: the user-mode driver swrumd.dll (llvm-mingw, Git Bash).
$umd = Join-Path $Root 'build\swrumd\swrumd.dll'
& bash (Join-Path $PSScriptRoot 'umd/build-umd.sh')
if ($LASTEXITCODE -ne 0 -or -not (Test-Path $umd)) { throw 'swrumd.dll build failed' }
Copy-Item (Join-Path $Root 'build\swrumd\swrumd_a64.dll') $umd -Force   # this kit has no x64 half, so no forwarder
# W6d: DXVK (renamed swr_d3d11/swr_dxgi so they never clash with the system DLLs) + NVK,
# installed to System32\swrdxvk by the INF. Source: build\Vulkan-arm64 (Mesa NVK + DXVK ARM64 build).
$vk = Join-Path $Root 'build\Vulkan-arm64'
$dx = Join-Path $Root 'build\swrdxvk'
if (Test-Path $dx) { Remove-Item $dx -Recurse -Force }
New-Item -ItemType Directory -Force $dx | Out-Null
$map = [ordered]@{ 'd3d11.dll' = 'swr_d3d11.dll'; 'dxgi.dll' = 'swr_dxgi.dll'; 'vulkan-1.dll' = 'vulkan-1.dll'; 'vulkan_nouveau.dll' = 'vulkan_nouveau.dll'; 'nouveau_icd.json' = 'nouveau_icd.json' }
foreach ($k in $map.Keys) {
    $src = Join-Path $vk $k
    if (-not (Test-Path $src)) { throw "missing $src (build the ARM64 Vulkan/DXVK set first)" }
    Copy-Item $src (Join-Path $dx $map[$k]) -Force
}
$dxFiles = @($map.Values | ForEach-Object { Join-Path $dx $_ })
# libcntpr.lib: __security_push_cookie / __security_pop_cookie used by displib.lib on ARM64.
& (Join-Path $Root 'tools\Build-Driver.ps1') -Wdm -Name switchrender -Sources (Join-Path $PSScriptRoot 'src\switchrender.c') `
  -Libs displib.lib, libcntpr.lib -Inf $Inf -ExtraFiles (@($umd) + $dxFiles) -OutDir $Build -Wdk 10.0.26100.0 -Ntddi 0x0A00000C -NoSign:$NoSign

$ver = (Select-String -Path $Inf -Pattern '^\s*DriverVer\s*=\s*[^,]+,\s*(\S+)').Matches[0].Groups[1].Value
$suffix = if ($NoSign) { '-unsigned' } else { '' }
$kit = Join-Path $Root "build\SwitchRender-$ver-testkit$suffix"
if (Test-Path $kit) { Remove-Item $kit -Recurse -Force }
New-Item -ItemType Directory -Force $kit | Out-Null
Copy-Item (Join-Path $Root 'kits\Switch-Render\*') $kit -Recurse
# kmttest.exe is built by kmttest\build-kmttest.sh (llvm-mingw) into build\kmttest; not in git.
$kmt = Join-Path $Root 'build\kmttest\kmttest.exe'
if (Test-Path $kmt) { Copy-Item $kmt $kit -Force } else { Write-Warning 'build\kmttest\kmttest.exe missing: run drivers\SwitchRender\kmttest\build-kmttest.sh' }
# d3dprobe.exe (W6a): built here with llvm-mingw like swrumd.dll.
& bash (Join-Path $PSScriptRoot 'd3dprobe/build-d3dprobe.sh')
if ($LASTEXITCODE -ne 0) { throw 'd3dprobe build failed' }
Copy-Item (Join-Path $Root 'build\d3dprobe\d3dprobe.exe') $kit -Force
# W7a: d3dh6.exe / d3dh6w.exe (H6 tests from SwitchGpu\vktest), run with -swr.
& bash (Join-Path $PSScriptRoot 'd3dprobe/build-h6.sh')
if ($LASTEXITCODE -ne 0) { throw 'd3dh6 build failed' }
foreach ($e in 'd3dh6.exe', 'd3dh6w.exe') { Copy-Item (Join-Path $Root "build\d3dh6\$e") $kit -Force }
foreach ($ext in 'sys', 'inf') { Copy-Item (Join-Path $Build "switchrender.$ext") $kit }
Copy-Item (Join-Path $Build 'swrumd.dll') $kit
foreach ($f in $map.Values) { Copy-Item (Join-Path $Build $f) $kit }
Copy-Item (Join-Path $vk 'NOTICE-vulkan.txt') $kit
# W8b1: the test indirect display SwitchIdd (MSVC, UMDF2 + IddCx; its own catalog).
$env:SWOA_THUMB = (Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -eq 'CN=SwitchWOA Test Driver Signing' -and $_.NotAfter -gt (Get-Date) } | Select-Object -First 1).Thumbprint
$iddArgs = @('/c', (Join-Path $Root 'drivers\SwitchIdd\build.cmd'))
if ($NoSign) { $iddArgs += 'nosign' }
& cmd.exe @iddArgs
if ($LASTEXITCODE -ne 0) { throw 'switchidd build failed' }
foreach ($f in 'switchidd.dll', 'switchidd.inf', 'switchidd.cat') {
    $src = Join-Path $Root "build\SwitchIdd\$f"
    if (Test-Path $src) { Copy-Item $src $kit -Force }
}
if ($NoSign) {
    $inf2cat = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\bin\10.0.26100.0\x86\Inf2Cat.exe'
    & $inf2cat "/driver:$kit" '/os:10_VB_ARM64' '/uselocaltime'
    if ($LASTEXITCODE -ne 0) { throw 'Inf2Cat failed (switchrender)' }
    Set-Content (Join-Path $kit 'UNSIGNED.txt') 'Unsigned build. Sign before installing.' -Encoding ASCII
} else {
    Copy-Item (Join-Path $Build 'switchrender.cat') $kit
    Copy-Item (Join-Path $Root 'tools\cert\SwitchWOA-Test.cer') $kit
}
$zip = "$kit.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path (Join-Path $kit '*') -DestinationPath $zip -CompressionLevel Optimal
Write-Host "Test kit: $zip"
Write-Host ('switchrender.sys SHA256 {0}' -f (Get-FileHash -Algorithm SHA256 (Join-Path $Build 'switchrender.sys')).Hash)
