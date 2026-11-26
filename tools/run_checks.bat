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
rem The engine's clock runs at a fixed 120 ms a frame (SLRR_FRAME_MS): the scripts play the same as
rem on the machine they were timed on, whatever the frame rate here.
set SLRR_FRAME_MS=120
rem A fourth field "native" runs the list natively, unchecked (SLRR_NATIVE): to find a rewrite
rem that passes the check but breaks the game. "record" runs no check and saves a screenshot every
rem N frames (the fifth field) in checks\NAME\shots (to see where a script goes). "shots" does the same
rem in the check build with checks\NAME.list native: screenshots to compare against the translation's.
for /f "usebackq tokens=1,2,3,4,5,6" %%a in ("checks\jobs.txt") do (
  rem a sixth field "det": the threads scheduled the same way every run (SLRR_DETERMINISTIC), and a
  rem hash of the engine's memory in the log every 100 frames (SLRR_STATE_HASH): runs to hold together
  if "%%f"=="det" (set SLRR_DETERMINISTIC=1&& set SLRR_STATE_HASH=100) else (set SLRR_DETERMINISTIC=&& set SLRR_STATE_HASH=)
  if exist "checks\%%a" rmdir /s /q "checks\%%a"
  xcopy /e /i /q /y "checks\save-template" "checks\%%a" >nul
  if "%%d"=="record" (
    mkdir "checks\%%a\shots"
    start "SLRR record %%a" /min cmd /c "set SLRR_WRITE_ROOT=checks\%%a&& bin\slrr_vm.exe SLRR --engine frames %%c record checks\%%a\shots every %%e @checks\%%b > checks\%%a.log 2>&1 & echo done> checks\%%a.done"
  ) else if "%%d"=="shots" (
    mkdir "checks\%%a\shots"
    start "SLRR shots %%a" /min cmd /c "set SLRR_NATIVE=@checks\%%a.list&& set SLRR_VERIFY=nothing&& set SLRR_WRITE_ROOT=checks\%%a&& bin\slrr_vm_check.exe SLRR --engine frames %%c record checks\%%a\shots every %%e @checks\%%b > checks\%%a.log 2>&1 & echo done> checks\%%a.done"
  ) else if "%%d"=="native" (
    start "SLRR native %%a" /min cmd /c "set SLRR_NATIVE=@checks\%%a.list&& set SLRR_VERIFY=nothing&& set SLRR_WRITE_ROOT=checks\%%a&& bin\slrr_vm_check.exe SLRR --engine frames %%c @checks\%%b > checks\%%a.log 2>&1 & echo done> checks\%%a.done"
  ) else (
    start "SLRR check %%a" /min cmd /c "set SLRR_VERIFY=@checks\%%a.list&& set SLRR_WRITE_ROOT=checks\%%a&& bin\slrr_vm_check.exe SLRR --engine frames %%c @checks\%%b > checks\%%a.log 2>&1 & echo done> checks\%%a.done"
  )
)
echo Started. The windows close when their runs end; Claude reads the logs from checks\.
