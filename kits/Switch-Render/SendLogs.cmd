@echo off
rem Sends C:\SwitchWOA-Render.txt and the ETW trace to the PC share (no administrator needed).
powershell -ExecutionPolicy Bypass -File "%~dp0Render.ps1" -Mode SendLogs
pause
