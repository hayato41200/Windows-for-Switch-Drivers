<# Builds switchjoy.sys and switchjoysvc.exe (ARM64) and signs the package with the test certificate. #>
$ErrorActionPreference = 'Stop'
$Root = Split-Path (Split-Path $PSScriptRoot)
$Llvm = 'C:\Program Files\LLVM\bin'
$Kits = "${env:ProgramFiles(x86)}\Windows Kits\10"; $V = '10.0.26100.0'
$Msvc = (Get-ChildItem "${env:ProgramFiles(x86)}\Microsoft Visual Studio\*\*\VC\Tools\MSVC\*", "$env:ProgramFiles\Microsoft Visual Studio\*\*\VC\Tools\MSVC\*" -Directory -ErrorAction SilentlyContinue | Where-Object { Test-Path "$($_.FullName)\lib\arm64\libcmt.lib" } | Select-Object -Last 1).FullName
if (-not $Msvc) { throw 'MSVC ARM64 libraries are missing' }
$Out = Join-Path $Root 'build\SwitchJoy'; $Obj = Join-Path $Root 'build\SwitchJoySvc'
New-Item -ItemType Directory -Force $Out, $Obj | Out-Null
& "$Llvm\clang-cl.exe" --target=aarch64-pc-windows-msvc /c /O2 /MT /W4 /WX /GS -Wno-missing-field-initializers -Wno-unused-const-variable /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 `
  "/imsvc$Msvc\include" "/imsvc$Kits\Include\$V\ucrt" "/imsvc$Kits\Include\$V\um" "/imsvc$Kits\Include\$V\shared" "$PSScriptRoot\service\switchjoysvc.c" "/Fo$Obj\switchjoysvc.obj"
if ($LASTEXITCODE -ne 0) { throw 'compile failed: switchjoysvc' }
& "$Llvm\lld-link.exe" /nologo /machine:arm64 /subsystem:console /release /opt:ref "/out:$Obj\switchjoysvc.exe" "$Obj\switchjoysvc.obj" "/libpath:$Msvc\lib\arm64" "/libpath:$Kits\Lib\$V\ucrt\arm64" "/libpath:$Kits\Lib\$V\um\arm64" `
  kernel32.lib advapi32.lib cfgmgr32.lib bthprops.lib hid.lib
if ($LASTEXITCODE -ne 0) { throw 'link failed: switchjoysvc' }
& "$Root\tools\Build-Driver.ps1" -Name switchjoy -Sources "$PSScriptRoot\src\switchjoy.c" -Inf "$PSScriptRoot\switchjoy.inf" -OutDir $Out -Libs vhfkm.lib,libcntpr.lib -ExtraIncludes '$Kits\Include\10.0.26100.0\shared' -ExtraFiles "$Obj\switchjoysvc.exe"
