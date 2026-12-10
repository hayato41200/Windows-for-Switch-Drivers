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
rem Install the SwitchWOA test watcher (starts at sign-in, runs steps sent from the PC).
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0Setup.ps1"
pause
