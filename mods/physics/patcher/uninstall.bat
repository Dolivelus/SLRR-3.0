@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0SLRR3-Physics.ps1" uninstall %*
pause
