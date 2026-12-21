@echo off
rem Double-click: if not administrator, ask UAC and run this file again elevated.
rem Run as administrator: show buttons and sticks for a minute.
net session >nul 2>&1
if errorlevel 1 (
  powershell -NoProfile -ExecutionPolicy Bypass -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
  if errorlevel 1 (
    echo Could not start as administrator.
    pause
  )
  exit /b
)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0Joy.ps1" -Mode Watch
pause
