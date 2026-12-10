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
rem 0.26.7: undo NoIdleOff.cmd (back to the default idle power-off, 10 s).
reg delete "HKLM\SYSTEM\CurrentControlSet\Services\switchgpu\Parameters" /v IdlePowerOffMs /f >nul 2>&1
echo GPU idle power-off is back to the default. Restart Windows to apply.
pause
