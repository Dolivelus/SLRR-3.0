# SLRR 3.0 physics mod - installer / uninstaller
#
#   install.bat            install into the game folder this mod folder sits in
#   uninstall.bat          put the original files back
#   status.bat             say what is installed
#
# or directly:
#   powershell -ExecutionPolicy Bypass -File SLRR3-Physics.ps1 install  [-Game <folder>] [-Force]
#
# Every file the mod replaces is listed in manifest.txt with the SHA-256 of the
# original it expects and of the file it brings. A file is only replaced when
# it is exactly that original, so the mod never overwrites another mod's
# version of the same file (use -Force to do it anyway; the file is still
# backed up). Originals go to SLRR3-Physics-backup\ in the game folder and come
# back on uninstall. PowerShell 5.1, which every Windows 10/11 has.

param(
    [Parameter(Position = 0)][ValidateSet('install', 'uninstall', 'status')][string]$Action = 'status',
    [string]$Game = '',
    [switch]$Force
)

$ErrorActionPreference = 'Stop'
$ModDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$ModName = 'SLRR 3.0 physics mod'
$BackupName = 'SLRR3-Physics-backup'

function Find-Game {
    param([string]$Start)
    if ($Start) {
        if (Test-Path (Join-Path $Start 'parts\scripts')) { return (Resolve-Path $Start).Path }
        throw "'$Start' does not look like an SLRR folder (no parts\scripts)."
    }
    # the mod folder dropped into the game folder, or next to it
    $d = $ModDir
    for ($i = 0; $i -lt 3 -and $d; $i++) {
        if (Test-Path (Join-Path $d 'parts\scripts')) { return $d }
        $d = Split-Path -Parent $d
    }
    throw "Could not find the game. Put this folder inside your SLRR folder, or run with -Game <folder>."
}

function Hash([string]$p) {
    if (-not (Test-Path -LiteralPath $p)) { return '' }
    return (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash.ToLower()
}

function Read-Manifest {
    $rows = @()
    foreach ($line in Get-Content -LiteralPath (Join-Path $ModDir 'manifest.txt')) {
        $t = $line.Trim()
        if (-not $t -or $t.StartsWith('#')) { continue }
        $f = $t -split '\s*\|\s*'
        $rows += [pscustomobject]@{ Path = $f[0]; Original = $f[1].ToLower(); New = $f[2].ToLower() }
    }
    return $rows
}

$GameDir = Find-Game $Game
$Backup = Join-Path $GameDir $BackupName
$Log = Join-Path $GameDir 'SLRR3-Physics.log'
function Say([string]$m) { Write-Host $m; Add-Content -LiteralPath $Log -Value ("{0:yyyy-MM-dd HH:mm:ss}  {1}" -f (Get-Date), $m) }

Write-Host "$ModName - $Action"
Write-Host "game folder: $GameDir`n"
$rows = Read-Manifest
$problems = 0

foreach ($r in $rows) {
    $dst = Join-Path $GameDir $r.Path
    $src = Join-Path $ModDir (Join-Path 'files' $r.Path)
    $bak = Join-Path $Backup $r.Path
    $now = Hash $dst
    $state = if ($now -eq $r.New) { 'mod' } elseif ($now -eq $r.Original) { 'original' } elseif ($now -eq '') { 'missing' } else { 'other' }

    if ($Action -eq 'status') {
        $label = @{ mod = 'installed'; original = 'original (not installed)'; missing = 'MISSING'; other = 'changed by something else' }[$state]
        Write-Host ("  {0,-26} {1}" -f $label, $r.Path)
    }
    elseif ($Action -eq 'install') {
        if ($state -eq 'mod') {
            Write-Host "  already installed   $($r.Path)"
        }
        elseif ($state -eq 'other' -and -not $Force) {
            Say "  SKIPPED - not the file this mod was made for (another mod changed it?): $($r.Path)"
            $problems++
        }
        elseif ($state -eq 'missing' -and ($r.Original -ne '-' -or -not (Test-Path -LiteralPath (Split-Path -Parent (Split-Path -Parent $dst))))) {
            # e.g. a MrSir_Running_Gear class when that pack is not in this install
            Say "  not in this install, skipped: $($r.Path)"
        }
        else {
            if ($state -ne 'missing') {
                New-Item -ItemType Directory -Force -Path (Split-Path -Parent $bak) | Out-Null
                if (-not (Test-Path -LiteralPath $bak)) { Copy-Item -LiteralPath $dst -Destination $bak }
            }
            New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dst) | Out-Null
            Copy-Item -LiteralPath $src -Destination $dst -Force
            if ((Hash $dst) -ne $r.New) { Say "  FAILED to write $($r.Path)"; $problems++ }
            else { Say "  installed           $($r.Path)" }
        }
    }
    elseif ($Action -eq 'uninstall') {
        if ($state -eq 'original') {
            Write-Host "  already original    $($r.Path)"
        }
        elseif ($state -eq 'other' -and -not $Force) {
            Say "  SKIPPED - changed since the mod was installed, left alone: $($r.Path)"
            $problems++
        }
        elseif ($r.Original -eq '-') {
            # a file the mod added (e.g. a source the game shipped without)
            if ($state -eq 'mod') { Remove-Item -LiteralPath $dst -Force; Say "  removed             $($r.Path)" }
        }
        elseif (Test-Path -LiteralPath $bak) {
            Copy-Item -LiteralPath $bak -Destination $dst -Force
            Say "  restored            $($r.Path)"
        }
        else {
            Say "  NO BACKUP for $($r.Path) - reinstall that file from the game"
            $problems++
        }
    }
}

if ($Action -eq 'uninstall' -and $problems -eq 0 -and (Test-Path -LiteralPath $Backup)) {
    Remove-Item -LiteralPath $Backup -Recurse -Force
}
Write-Host ''
if ($problems) { Write-Host "$problems file(s) need attention - see above and SLRR3-Physics.log"; exit 1 }
Write-Host 'done.'
exit 0
