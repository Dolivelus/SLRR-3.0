@echo off
rem SLRR 3.0: side-by-side check runs, many at once (one game window each).
rem checks\jobs.txt (written by tools/gh_parallel.py) lists the runs: name, test script, frames.
rem Each window plays its scripted test with its share of the decompiled rewrites checked
rem against the translation. Leave the windows alone until they close by themselves.
rem Logs: checks\NAME.log. Saves: checks\NAME\ (started from checks\save-template).
cd /d "%~dp0"
if not exist checks\jobs.txt (
  echo No checks\jobs.txt here: nothing to run.
  pause
  exit /b 1
)
if not exist bin\slrr_vm_check.exe (
  echo bin\slrr_vm_check.exe is missing.
  pause
  exit /b 1
)
del /q checks\*.done 2>nul
rem A fourth field "native" runs the list natively, unchecked (SLRR_NATIVE): to find a rewrite
rem that passes the check but breaks the game.
for /f "usebackq tokens=1,2,3,4" %%a in ("checks\jobs.txt") do (
  if exist "checks\%%a" rmdir /s /q "checks\%%a"
  xcopy /e /i /q /y "checks\save-template" "checks\%%a" >nul
  if "%%d"=="native" (
    start "SLRR native %%a" /min cmd /c "set SLRR_NATIVE=@checks\%%a.list&& set SLRR_VERIFY=nothing&& set SLRR_WRITE_ROOT=checks\%%a&& bin\slrr_vm_check.exe SLRR --engine frames %%c @checks\%%b > checks\%%a.log 2>&1 & echo done> checks\%%a.done"
  ) else (
    start "SLRR check %%a" /min cmd /c "set SLRR_VERIFY=@checks\%%a.list&& set SLRR_WRITE_ROOT=checks\%%a&& bin\slrr_vm_check.exe SLRR --engine frames %%c @checks\%%b > checks\%%a.log 2>&1 & echo done> checks\%%a.done"
  )
)
echo Started. The windows close when their runs end; Claude reads the logs from checks\.
