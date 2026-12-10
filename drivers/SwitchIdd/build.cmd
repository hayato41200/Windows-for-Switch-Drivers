@echo off
rem Builds switchidd.dll (ARM64, UMDF 2.25 + IddCx 1.4) with MSVC, signs it with the
rem SwitchWOA-Test certificate and makes the catalog. Output: build\SwitchIdd (repo root).
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvarsamd64_arm64.bat" >nul || exit /b 1
set "KIT=C:\Program Files (x86)\Windows Kits\10"
set "VER=10.0.26100.0"
set "SIGNTOOL=%KIT%\bin\%VER%\x64\signtool.exe"
set "INF2CAT=%KIT%\bin\%VER%\x86\Inf2Cat.exe"
set "SRC=%~dp0"
set "OUT=%~dp0..\..\build\SwitchIdd"
if exist "%OUT%" rmdir /s /q "%OUT%"
mkdir "%OUT%\obj" || exit /b 1

cl /nologo /c /W4 /wd4100 /wd4324 /wd4005 /O2 /Gy /GS /EHsc /std:c++17 /DUNICODE /D_UNICODE ^
  /DUMDF_VERSION_MAJOR=2 /DUMDF_VERSION_MINOR=25 ^
  /DIDDCX_VERSION_MAJOR=1 /DIDDCX_VERSION_MINOR=4 /DIDDCX_MINIMUM_VERSION_REQUIRED=4 ^
  /I"%KIT%\Include\wdf\umdf\2.25" /I"%KIT%\Include\%VER%\um\iddcx\1.4" ^
  /Fo"%OUT%\obj\\" "%SRC%src\SwitchIdd.cpp" || exit /b 1
link /nologo /DLL /OUT:"%OUT%\switchidd.dll" "%OUT%\obj\SwitchIdd.obj" ^
  "%KIT%\Lib\%VER%\um\arm64\iddcx\1.4\iddcxstub.lib" ^
  "%KIT%\Lib\wdf\umdf\arm64\2.25\WdfDriverStubUm.lib" ^
  d3d11.lib dxgi.lib avrt.lib gdi32.lib kernel32.lib user32.lib ntdll.lib || exit /b 1
rmdir /s /q "%OUT%\obj"
del /q "%OUT%\*.lib" "%OUT%\*.exp" 2>nul
copy /y "%SRC%switchidd.inf" "%OUT%\" >nul || exit /b 1
if "%1"=="nosign" goto done

set "THUMB=%SWOA_THUMB%"
if "%THUMB%"=="" for /f "usebackq delims=" %%T in (`powershell -NoProfile -Command "(Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -eq 'CN=SwitchWOA Test Driver Signing' -and $_.NotAfter -gt (Get-Date) } | Select-Object -First 1).Thumbprint"`) do set "THUMB=%%T"
if "%THUMB%"=="" ( echo no SwitchWOA-Test certificate & exit /b 1 )
"%SIGNTOOL%" sign /q /fd sha256 /sha1 %THUMB% /s My "%OUT%\switchidd.dll" || exit /b 1
"%INF2CAT%" /driver:"%OUT%" /os:10_VB_ARM64 /uselocaltime >nul || exit /b 1
"%SIGNTOOL%" sign /q /fd sha256 /sha1 %THUMB% /s My "%OUT%\switchidd.cat" || exit /b 1
:done
echo BUILD OK
