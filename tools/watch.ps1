# SLRR 3.0: the test runner that stays open on the PC (started by run_watch.bat).
#
# It waits for checks\go.txt to name a new round, then runs the jobs in checks\jobs.txt, a few at
# a time (checks\slots.txt, 4 if missing), each in its own small window that draws nothing it does
# not have to, and writes checks\done_ROUND.txt (and done.txt) when all have ended. A run that
# goes past its time limit (checks\timeout.txt minutes, 20 if missing) is killed. Claude writes
# the jobs and go.txt from its side and reads the logs back: nobody has to click anything.
#
# jobs.txt, one run a line:  NAME SCRIPT FRAMES [MODE [EVERY [det]]]
#   MODE  check  (default) the rewrites in checks\NAME.list checked against the translation
#         native the list run natively, unchecked
#         shots  the list native, a screenshot every EVERY frames in checks\NAME\shots
#         record the normal build, screenshots every EVERY frames
#         trace  the coverage build (bin\slrr_vm_trace.exe): what ran that never had, as [cover] lines
#         checkdraw  like check, drawing every EVERY frames (screenshots as hashes): D3DX and the
#                    drawing code run only on frames that draw
#   NAME wsl  runs checks\NAME.sh in WSL as root (builds: tools/pc_build.sh), log checks\NAME.log
#   det   the threads scheduled the same way every run and a hash of the engine's memory every
#         100 frames (SLRR_DETERMINISTIC, SLRR_STATE_HASH): runs to hold against each other;
#         screenshots as hashes in the log. detpng: the same with real screenshots (to write scripts)
# A seventh field names the template folder in checks\ to start from (save-template by default):
# reads look in the run's folder first, so a template carrying scripts (the test harness's
# GameLogic.class) changes the game for that run only.
# Logs: checks\NAME.log; saves: checks\NAME\ (a copy of checks\save-template).
# checks\stop.txt ends the runner. A new watch.ps1 (Claude sends updates) restarts it by itself.

$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not (Test-Path (Join-Path $root 'bin'))) { $root = Split-Path -Parent $root }   # tools\watch.ps1 in the repo
Set-Location $root
$checks = Join-Path $root 'checks'
$self = $MyInvocation.MyCommand.Path
$selfTime = (Get-Item $self).LastWriteTime
# the project folder as WSL sees it (C:\Hry\SLRR 3 project -> /mnt/c/Hry/SLRR 3 project)
$wslRoot = '/mnt/' + $root.Substring(0, 1).ToLower() + ($root.Substring(2) -replace '\\', '/')
$last = ''
if (Test-Path "$checks\done.txt") { $last = (Get-Content "$checks\done.txt" -Raw).Trim() }
Write-Host "SLRR test runner in $root. Waiting for rounds (checks\go.txt). Close this window or write checks\stop.txt to end it."

function Start-Job1($j) {
    $name = $j.Name
    if ($j.Mode -eq 'wsl') {
        Remove-Item -Force "$checks\$name.done" -ErrorAction SilentlyContinue
        $cmd = "wsl.exe -u root -- bash `"$wslRoot/checks/$name.sh`" > checks\$name.log 2>&1"
        $p = Start-Process -FilePath 'cmd.exe' -ArgumentList '/c', $cmd -WindowStyle Minimized -PassThru
        return [pscustomobject]@{ Name = $name; Proc = $p; Start = Get-Date }
    }
    $dir = Join-Path $checks $name
    if (Test-Path $dir) { Remove-Item -Recurse -Force $dir -ErrorAction SilentlyContinue }
    Copy-Item -Recurse -Force (Join-Path $checks $j.Tpl) $dir   # the run's write root, read first: a template can carry patched scripts
    Remove-Item -Force "$checks\$name.done" -ErrorAction SilentlyContinue
    $env:SLRR_FRAME_MS = '120'
    $env:SLRR_WRITE_ROOT = "checks\$name"
    $env:SLRR_VERIFY = $null; $env:SLRR_NATIVE = $null; $env:SLRR_DETERMINISTIC = $null; $env:SLRR_STATE_HASH = $null
    $env:SLRR_SHOT_HASH = $null
    # a deterministic run: its screenshots as hashes in the log (the PNGs of two dozen runs filled the disk)
    if ($j.Det) { $env:SLRR_DETERMINISTIC = '1'; $env:SLRR_STATE_HASH = '100'; $env:SLRR_SHOT_HASH = '1' }
    if ($j.Png) { $env:SLRR_DETERMINISTIC = '1'; $env:SLRR_STATE_HASH = '100' }   # detpng: deterministic, real screenshots (writing scripts)
    # checks\NAME.env: KEY=VALUE lines for that run only (a trace: X86_FILE_TRACE=1)
    foreach ($k in $script:runEnv) { Remove-Item "env:$k" -ErrorAction SilentlyContinue }
    $script:runEnv = @()
    if (Test-Path "$checks\$name.env") {
        foreach ($l in Get-Content "$checks\$name.env") {
            if ($l -match '^\s*([A-Za-z_][A-Za-z0-9_]*)=(.*)$') { Set-Item "env:$($Matches[1])" $Matches[2]; $script:runEnv += $Matches[1] }
        }
    }
    $exe = 'bin\slrr_vm_check.exe'
    $rec = ''
    switch ($j.Mode) {
        'record' { $exe = 'bin\slrr_vm.exe'; New-Item -ItemType Directory -Force "$dir\shots" | Out-Null; $rec = "record checks\$name\shots every $($j.Every)" }
        'shots'  { $env:SLRR_NATIVE = "@checks\$name.list"; $env:SLRR_VERIFY = 'nothing'; New-Item -ItemType Directory -Force "$dir\shots" | Out-Null; $rec = "record checks\$name\shots every $($j.Every)" }
        'native' { $env:SLRR_NATIVE = "@checks\$name.list"; $env:SLRR_VERIFY = 'nothing' }
        'trace'  { $exe = 'bin\slrr_vm_trace.exe' }   # the coverage build: [cover] lines in the log
        'checkdraw' { $env:SLRR_VERIFY = "@checks\$name.list"; New-Item -ItemType Directory -Force "$dir\shots" | Out-Null; $env:SLRR_SHOT_HASH = '1'; $rec = "record checks\$name\shots every $($j.Every)" }   # checked, drawing every EVERY frames (D3DX runs only when something draws)
        default  { $env:SLRR_VERIFY = "@checks\$name.list" }
    }
    # windowed and drawing only what is recorded: the GPU stays out of it (a check run draws nothing)
    $cmd = "$exe SLRR --engine windowed size 400 300 nodraw frames $($j.Frames) $rec @checks\$($j.Script) > checks\$name.log 2>&1"
    $p = Start-Process -FilePath 'cmd.exe' -ArgumentList '/c', $cmd -WindowStyle Minimized -PassThru
    return [pscustomobject]@{ Name = $name; Proc = $p; Start = Get-Date }
}

while ($true) {
    if (Test-Path "$checks\stop.txt") { Write-Host 'stop.txt: ending.'; Remove-Item -Force "$checks\stop.txt"; break }
    if ((Get-Item $self).LastWriteTime -ne $selfTime) {   # updated: start the new one in its own window, end this one
        Write-Host 'watch.ps1 changed: restarting.'
        Start-Process -FilePath 'powershell.exe' -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$self`"" -WindowStyle Minimized
        break
    }
    $go = ''
    if (Test-Path "$checks\go.txt") { $go = (Get-Content "$checks\go.txt" -Raw).Trim() }
    if ($go -eq '' -or $go -eq $last) { Start-Sleep -Seconds 2; continue }

    $slots = 4; if (Test-Path "$checks\slots.txt") { $slots = [int](Get-Content "$checks\slots.txt" -Raw).Trim() }
    $limit = 20; if (Test-Path "$checks\timeout.txt") { $limit = [int](Get-Content "$checks\timeout.txt" -Raw).Trim() }
    $queue = New-Object System.Collections.Queue
    foreach ($l in Get-Content "$checks\jobs.txt") {
        $t = ($l.Trim() -split '\s+')
        if ($t.Count -ge 2 -and $t[1] -eq 'wsl') { $queue.Enqueue([pscustomobject]@{ Name = $t[0]; Mode = 'wsl' }); continue }
        if ($t.Count -lt 3 -or $t[0] -eq '') { continue }
        $queue.Enqueue([pscustomobject]@{
            Name = $t[0]; Script = $t[1]; Frames = $t[2]
            Mode = $(if ($t.Count -gt 3) { $t[3] } else { 'check' })
            Every = $(if ($t.Count -gt 4) { $t[4] } else { '0' })
            Det = ($t.Count -gt 5 -and $t[5] -eq 'det')
            Png = ($t.Count -gt 5 -and $t[5] -eq 'detpng')
            Tpl = $(if ($t.Count -gt 6) { $t[6] } else { 'save-template' }) })
    }
    $total = $queue.Count
    Write-Host ("{0:HH:mm:ss} round {1}: {2} runs, {3} at a time" -f (Get-Date), $go, $total, $slots)
    $running = @()
    while ($queue.Count -gt 0 -or $running.Count -gt 0) {
        while ($queue.Count -gt 0 -and $running.Count -lt $slots) { $running += Start-Job1 $queue.Dequeue() }
        Start-Sleep -Seconds 1
        $still = @()
        foreach ($r in $running) {
            if ($r.Proc.HasExited) {
                Set-Content "$checks\$($r.Name).done" 'done'
            } elseif (((Get-Date) - $r.Start).TotalMinutes -gt $limit) {
                & taskkill.exe /T /F /PID $r.Proc.Id | Out-Null
                Add-Content "$checks\$($r.Name).log" "`n[runner] killed after $limit minutes"
                Set-Content "$checks\$($r.Name).done" 'timeout'
            } else { $still += $r }
        }
        $running = $still
    }
    # a new file per round: done.txt can be held open from the other side (the VM that reads it)
    Set-Content "$checks\done_$go.txt" $go -ErrorAction SilentlyContinue
    try { Set-Content "$checks\done.txt" $go -ErrorAction Stop } catch { }
    $last = $go
    Write-Host ("{0:HH:mm:ss} round {1} done" -f (Get-Date), $go)
}
