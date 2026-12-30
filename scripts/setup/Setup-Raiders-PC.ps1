<#
.SYNOPSIS
  Splatoon Raiders PC one-click setup: builds the game from your own dump with the bundled installer.

.DESCRIPTION
  Run from the unzipped raiders-pc-setup folder:
    powershell -ExecutionPolicy Bypass -File .\Setup-Raiders-PC.ps1 -Dump "D:\Dumps\SplatoonRaiders"

  -Dump is the folder holding your dumped game (base\ and updates\65536\, or an already extracted
  exefs\ + romfs\, or an update romfs with the Shader folder) or a .nup file.

  What it does:
    1. finds the update 65536 ExeFS and RomFS in the dump
    2. runs the bundled upstream installer (python -m installer --game raiders --exefs ... --romfs ...)
       which lifts the game, compiles spr-recomp.exe and prepares the shader caches
    3. appends the PC defaults from spr-pc.ini (keyboard prompts, mouse camera, AMD knobs) to spr.ini
    4. redraws the keyboard/mouse prompts for that spr.ini and drops Play.bat beside the exe

  Needs about 6 GB free for the build besides the dump. The first install recompiles the game and
  takes about 30 minutes on a 6-core CPU; later runs resume where they stopped.
#>
param(
    [Parameter(Mandatory = $true)][string]$Dump,
    [string]$Dest = (Join-Path $PSScriptRoot 'RaidersPC'),
    [string]$Lang = 'en-US',
    [int]$Jobs = 4
)

$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$python = Join-Path $here 'python\python.exe'
if (-not (Test-Path $python)) {
    throw "python\python.exe not found in $here - run this script from the unzipped raiders-pc-setup folder."
}
if (-not (Test-Path $Dump)) { throw "dump not found: $Dump" }
$Dump = (Resolve-Path $Dump).Path
$Dest = [System.IO.Path]::GetFullPath($Dest)

$drive = Split-Path -Qualifier $Dest
$free = (Get-PSDrive ($drive.TrimEnd(':'))).Free
Write-Host ("dest: {0}  ({1:N1} GiB free on {2})" -f $Dest, ($free / 1GB), $drive)
if ($free -lt 8GB) { Write-Warning "less than 8 GB free on $drive; the build needs about 6 GB besides the dump" }

$nup = $null
$exefs = $null
$romfs = $null

if ($Dump -match '\.nup$') {
    $nup = $Dump
} else {
    # Candidate game roots: the folder itself and children up to two levels down (e.g. "SR ROM").
    $roots = @($Dump)
    Get-ChildItem -Path $Dump -Directory -Depth 2 -ErrorAction SilentlyContinue | ForEach-Object { $roots += $_.FullName }

    foreach ($r in $roots) {
        $candExefs = $null
        $candBaseExefs = Join-Path $r 'base\exefs'
        $candBaseRomfs = Join-Path $r 'base\romfs'
        $candDirectExefs = Join-Path $r 'exefs'
        $candDirectRomfs = Join-Path $r 'romfs'

        $updExefs = $null
        $updRomfs = $null
        $updates = Join-Path $r 'updates'
        if (Test-Path $updates) {
            $dirs = Get-ChildItem -Path $updates -Directory -ErrorAction SilentlyContinue | Sort-Object Name -Descending
            foreach ($d in $dirs) {
                if (-not $updExefs -and (Test-Path (Join-Path $d.FullName 'exefs\main.npdm'))) { $updExefs = Join-Path $d.FullName 'exefs' }
                if (-not $updRomfs -and (Test-Path (Join-Path $d.FullName 'romfs\Shader'))) { $updRomfs = Join-Path $d.FullName 'romfs' }
            }
        }

        if ($updExefs) { $candExefs = $updExefs }
        elseif (Test-Path (Join-Path $candBaseExefs 'main.npdm')) { $candExefs = $candBaseExefs }
        elseif (Test-Path (Join-Path $candDirectExefs 'main.npdm')) { $candExefs = $candDirectExefs }

        $candRomfs = $null
        if ($updRomfs) { $candRomfs = $updRomfs }
        elseif (Test-Path (Join-Path $candBaseRomfs 'Shader')) { $candRomfs = $candBaseRomfs }
        elseif (Test-Path (Join-Path $candDirectRomfs 'Shader')) { $candRomfs = $candDirectRomfs }

        if ($candExefs -and $candRomfs) {
            $exefs = $candExefs
            $romfs = $candRomfs
            break
        }
    }
}

if (-not $nup -and (-not $exefs -or -not $romfs)) {
    throw "no Splatoon Raiders dump found under $Dump. Expected base\exefs + base\romfs and updates\65536\exefs + updates\65536\romfs, or a .nup file."
}
if ($exefs) { Write-Host "exefs: $exefs"; Write-Host "romfs: $romfs" }
if ($nup) { Write-Host "nup:   $nup" }

$installArgs = @('-m', 'installer', '--game', 'raiders', '--dest', $Dest, '--lang', $Lang, '--jobs', $Jobs, '--no-update-check')
if ($nup) { $installArgs += @('--nup', $nup) } else { $installArgs += @('--exefs', $exefs, '--romfs', $romfs) }

Push-Location $here
try {
    Write-Host 'Running the bundled installer (lift, compile, shaders, prompts). This is the long step...'
    & $python @installArgs
    $code = $LASTEXITCODE
} finally {
    Pop-Location
}
if ($code -ne 0) { throw "installer failed with exit code $code (its log is under $Dest\..\.spr-setup or the temp folder named in its output)" }

# spr.ini: append the PC defaults once (the installer wrote spr.ini from spr.ini.example).
$ini = Join-Path $Dest 'spr.ini'
if (-not (Test-Path $ini)) { throw "installer finished but $ini is missing" }
$current = [System.IO.File]::ReadAllText($ini)
$defaults = [System.IO.File]::ReadAllText((Join-Path $here 'spr-pc.ini'))
if ($defaults.Contains('[pc]') -and $current.Contains('[pc]')) {
    Write-Host 'spr.ini already carries the [pc] defaults; keeping them as they are.'
} else {
    $utf8 = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText($ini, ($current.TrimEnd() + "`r`n`r`n" + $defaults), $utf8)
    Write-Host "added the PC defaults to $ini"
}

# Redraw the keyboard/mouse prompts for that spr.ini (the installer already wrote them for the defaults).
Write-Host 'Drawing the keyboard and mouse prompts...'
Push-Location $here
try {
    & $python (Join-Path $here 'tools\raiders_pc_prompts.py') --romfs (Join-Path $Dest 'romfs') `
        --out (Join-Path $Dest 'romfs-patches-pc') --style pc --binds $ini
    if ($LASTEXITCODE -ne 0) { Write-Warning 'prompt redraw failed; the prompts the installer wrote stay in place' }
} finally {
    Pop-Location
}

Copy-Item (Join-Path $here 'Play.bat') (Join-Path $Dest 'Play.bat') -Force
if (Test-Path (Join-Path $here 'README-PC.md')) { Copy-Item (Join-Path $here 'README-PC.md') (Join-Path $Dest 'README-PC.md') -Force }

Write-Host ''
Write-Host 'Done. Next:'
Write-Host "  1. Start the game with $Dest\Play.bat"
Write-Host '  2. In the game''s own Options, turn Motion Controls OFF (else the mouse cannot aim up/down)'
Write-Host '  3. F1 opens the PC menu: Controls tab, Screen tab, log at logs\spr.log'
Write-Host '  4. Controls: docs\CONTROLS-PC.md in the raiders-pc-setup folder, or the copied README-PC.md'
