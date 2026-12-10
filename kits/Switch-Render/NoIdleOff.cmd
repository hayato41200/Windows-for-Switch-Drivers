@echo off
rem Double-click: if not administrator, ask UAC and run this file again elevated.
net session >nul 2>&1
if errorlevel 1 (
  powershell -NoProfile -ExecutionPolicy Bypass -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
  if errorlevel 1 (
    echo Could not start as administrator.
    pause
  )
  exit /b
)
rem 0.26.7: turn off switchgpu idle power-off (G1) for the GPU fault test.
reg add "HKLM\SYSTEM\CurrentControlSet\Services\switchgpu\Parameters" /v IdlePowerOffMs /t REG_DWORD /d 0 /f
if errorlevel 1 (
  echo Could not write the setting.
  pause
  exit /b 1
)
echo.
echo GPU idle power-off is now OFF (IdlePowerOffMs = 0).
echo Next: restart Windows, run Install.cmd, then Panel.cmd.
echo To undo later: IdleOffBack.cmd, then restart Windows.
pause
