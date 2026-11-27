@echo off
rem SLRR 3.0 - play the game with the coverage build: the same game as PLAY-engine.bat
rem (the same rewrites and fixes), but every engine function no test has reached yet
rem writes one line the first time it runs. Play anything you like; close the game when
rem you are done and tell Claude. Each session gets its own log in logs\coverage\.
rem Options as PLAY-engine.bat: size W H, fullscreen, fps N.
rem (bin\slrr_vm_trace.exe: tools/pc_build.sh kind trace, lifted with --trace at the
rem functions no run has reached.)
cd /d "%~dp0"
if not exist logs\coverage mkdir logs\coverage
for /f %%t in ('powershell -NoProfile -Command "Get-Date -Format yyyyMMdd-HHmmss"') do set TS=%%t
echo Coverage log: logs\coverage\play-%TS%.log
bin\slrr_vm_trace.exe "SLRR" --engine %* > "logs\coverage\play-%TS%.log" 2>&1
