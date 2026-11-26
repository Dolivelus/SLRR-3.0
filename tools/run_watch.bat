@echo off
rem SLRR 3.0: start the test runner (tools\watch.ps1). Leave its window open: Claude starts rounds
rem by writing checks\go.txt, and the runner runs them. Close the window to stop it.
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0watch.ps1"
pause
