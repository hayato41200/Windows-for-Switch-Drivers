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
rem GPU mode: write logs and traces to C:\Users\Public (for a bug report). Restart Windows after. DebugOff.cmd ends it.
reg add HKLM\SYSTEM\CurrentControlSet\Services\switchdisplay\Parameters /v RenderDebug /t REG_DWORD /d 1 /f
pause
