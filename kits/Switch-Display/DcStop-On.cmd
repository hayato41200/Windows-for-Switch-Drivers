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
rem Stage 2b on (default): stop the DC while the screen is off. Restart Windows after.
reg delete HKLM\SYSTEM\CurrentControlSet\Services\switchdisplay\Parameters /v DcStop /f
pause
