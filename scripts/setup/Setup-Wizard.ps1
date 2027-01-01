<#
  Splatoon Raiders PC - the one window for everything.

  Setup.bat starts this script. One window, one big button, no questions:
    - get the game files when the PC has none yet: download the 8 parts (about 13 GB, 3 at a
      time) from this project's `raiders-dump` release into parts\, unpack them into RaidersDump\;
    - build the game with the bundled installer (Setup-Raiders-PC.ps1, started hidden, its JSON
      progress events and Ninja's [n/m] lines read for the bar);
    - PLAY: starts RaidersPC\Play.bat.
  A dump folder of the player's own can be picked with the small "Use my own dump" button
  instead. The three rows of the window show the three stages in plain words; closing the window
  while it works leaves the work running, and Setup.bat opened again picks it up.
#>
param([string]$Dump = '')

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
[System.Windows.Forms.Application]::EnableVisualStyles()
[System.Net.ServicePointManager]::SecurityProtocol = [System.Net.SecurityProtocolType]::Tls12

$here = $PSScriptRoot
$ps1 = Join-Path $here 'Setup-Raiders-PC.ps1'
$dest = Join-Path $here 'RaidersPC'
$exe = Join-Path $dest 'spr-recomp.exe'
$playBat = Join-Path $dest 'Play.bat'
$logFile = Join-Path $here 'setup-log.txt'
$errFile = Join-Path $here 'setup-err.txt'
$partsDir = Join-Path $here 'parts'
$dumpDir = Join-Path $here 'RaidersDump'
$getLog = Join-Path $here 'get-dump.log'
$getErr = Join-Path $here 'get-dump-err.log'
$python = Join-Path $here 'python\python.exe'
$unpacker = Join-Path $here 'zip_dump.py'
$stateDir = Join-Path $env:LOCALAPPDATA 'RaidersPC'
$dumpMemo = Join-Path $stateDir 'dump.txt'
$runMemo = Join-Path $stateDir 'run.txt'
[void][System.IO.Directory]::CreateDirectory($stateDir)

# hide the console Setup.bat started with
try {
    Add-Type -Namespace SprSetup -Name Native -MemberDefinition '[DllImport("kernel32.dll")] public static extern IntPtr GetConsoleWindow(); [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);' -ErrorAction SilentlyContinue
    $h = [SprSetup.Native]::GetConsoleWindow()
    if ($h -ne [IntPtr]::Zero) { [void][SprSetup.Native]::ShowWindow($h, 0) }
} catch { }

$releaseUrl = 'https://github.com/Coolsbiii/splatoon-raiders-pc/releases/download/raiders-dump'
$metaUrl = $releaseUrl + '/dump-parts.json'
$apiUrl = 'https://api.github.com/repos/Coolsbiii/splatoon-raiders-pc/releases/tags/raiders-dump'
$maxStreams = 3
$curl = Join-Path $env:SystemRoot 'System32\curl.exe'

# seconds each installer step is expected to take: the weights of the build bar and of the
# estimate before a step reports anything (the compile step uses Ninja's counts instead)
$expected = @{
    'check' = 25; 'extract' = 60; 'dkb_data' = 45; 'dkb_translator' = 70; 'lift' = 260;
    'compile' = 1500; 'dkb_shaders' = 300; 'prepare' = 200; 'dkb_verify' = 20; 'cleanup' = 15;
}

$catalog = @{}
$catalogPath = Join-Path $here 'installer\text\en.json'
if (Test-Path -LiteralPath $catalogPath) {
    try {
        $j = Get-Content -Raw -Encoding UTF8 -LiteralPath $catalogPath | ConvertFrom-Json
        foreach ($p in $j.PSObject.Properties) { $catalog[$p.Name] = [string]$p.Value }
    } catch { }
}
function T([string]$id, $params) {
    if (-not $id) { return '' }
    if (-not $catalog.ContainsKey($id)) { return $id }
    $t = [string]$catalog[$id]
    if ($params) {
        foreach ($p in $params.PSObject.Properties) { $t = $t.Replace('{' + $p.Name + '}', [string]$p.Value) }
    }
    return $t
}

# ---------------------------------------------------------------- the window
$navy = [System.Drawing.Color]::FromArgb(24, 32, 54)
$green = [System.Drawing.Color]::FromArgb(30, 150, 78)
$ink = [System.Drawing.Color]::FromArgb(40, 40, 46)
$dim = [System.Drawing.Color]::FromArgb(120, 122, 130)
$blue = [System.Drawing.Color]::FromArgb(40, 110, 220)
$red = [System.Drawing.Color]::FromArgb(190, 40, 40)

$form = New-Object System.Windows.Forms.Form
$form.Text = 'Splatoon Raiders PC'
$form.ClientSize = New-Object System.Drawing.Size(700, 566)
$form.StartPosition = 'CenterScreen'
$form.FormBorderStyle = 'FixedDialog'
$form.MaximizeBox = $false
$form.BackColor = [System.Drawing.Color]::FromArgb(246, 247, 250)
$form.Font = New-Object System.Drawing.Font('Segoe UI', 10)

# official key art (assets\hero.jpg, assets\logo.png) shipped beside this script; the window works without it
$script:art = @()
function Load-Art([string]$name) {
    try {
        $p = Join-Path $here ('assets\' + $name)
        if (-not (Test-Path -LiteralPath $p)) { return $null }
        $bytes = [System.IO.File]::ReadAllBytes($p)
        $ms = New-Object System.IO.MemoryStream
        $ms.Write($bytes, 0, $bytes.Length)
        $ms.Position = 0
        $script:art += $ms
        return [System.Drawing.Image]::FromStream($ms)
    } catch { return $null }
}

$banner = New-Object System.Windows.Forms.Panel
$banner.Location = New-Object System.Drawing.Point(0, 0)
$banner.Size = New-Object System.Drawing.Size(700, 190)
$banner.BackColor = $navy
$form.Controls.Add($banner)

$heroImg = Load-Art 'hero.jpg'
if ($heroImg -ne $null) {
    $heroPic = New-Object System.Windows.Forms.PictureBox
    $heroPic.Image = $heroImg
    $heroPic.SizeMode = 'Zoom'
    $heroPic.BackColor = $navy
    $heroPic.Location = New-Object System.Drawing.Point(390, 0)
    $heroPic.Size = New-Object System.Drawing.Size(310, 190)
    $heroPic.TabStop = $false
    $banner.Controls.Add($heroPic)
}

$logoImg = Load-Art 'logo.png'
if ($logoImg -ne $null) {
    $logoPic = New-Object System.Windows.Forms.PictureBox
    $logoPic.Image = $logoImg
    $logoPic.SizeMode = 'Zoom'
    $logoPic.BackColor = $navy
    $logoPic.Location = New-Object System.Drawing.Point(14, 4)
    $logoPic.Size = New-Object System.Drawing.Size(220, 146)
    $logoPic.TabStop = $false
    $banner.Controls.Add($logoPic)
} else {
    $titleLbl = New-Object System.Windows.Forms.Label
    $titleLbl.Text = 'Splatoon Raiders PC'
    $titleLbl.Font = New-Object System.Drawing.Font('Segoe UI', 20, [System.Drawing.FontStyle]::Bold)
    $titleLbl.ForeColor = [System.Drawing.Color]::White
    $titleLbl.BackColor = $navy
    $titleLbl.Location = New-Object System.Drawing.Point(24, 12)
    $titleLbl.Size = New-Object System.Drawing.Size(350, 38)
    $banner.Controls.Add($titleLbl)
}

$subLbl = New-Object System.Windows.Forms.Label
$subLbl.Text = 'Game files, build, play. Nothing to type.'
$subLbl.Font = New-Object System.Drawing.Font('Segoe UI', 10)
$subLbl.ForeColor = [System.Drawing.Color]::FromArgb(190, 200, 220)
$subLbl.BackColor = $navy
$subLbl.Location = New-Object System.Drawing.Point(24, 154)
$subLbl.Size = New-Object System.Drawing.Size(354, 24)
$banner.Controls.Add($subLbl)

$card = New-Object System.Windows.Forms.Panel
$card.Location = New-Object System.Drawing.Point(24, 206)
$card.Size = New-Object System.Drawing.Size(652, 180)
$card.BackColor = [System.Drawing.Color]::White
$card.BorderStyle = 'FixedSingle'
$form.Controls.Add($card)

$rowTag = @()
$rowHead = @()
$rowDetail = @()
$rowText = @('1. Game files', '2. Build the game', '3. Play')
for ($i = 0; $i -lt 3; $i++) {
    $y = 16 + $i * 54
    $tag = New-Object System.Windows.Forms.Label
    $tag.Text = 'WAIT'
    $tag.Font = New-Object System.Drawing.Font('Segoe UI', 9, [System.Drawing.FontStyle]::Bold)
    $tag.ForeColor = $dim
    $tag.Location = New-Object System.Drawing.Point(16, $y + 2)
    $tag.Size = New-Object System.Drawing.Size(52, 22)
    $tag.TextAlign = 'MiddleCenter'
    $card.Controls.Add($tag)
    $rowTag += $tag

    $head = New-Object System.Windows.Forms.Label
    $head.Text = $rowText[$i]
    $head.Font = New-Object System.Drawing.Font('Segoe UI', 11, [System.Drawing.FontStyle]::Bold)
    $head.ForeColor = $ink
    $head.Location = New-Object System.Drawing.Point(78, $y - 2)
    $head.Size = New-Object System.Drawing.Size(560, 24)
    $card.Controls.Add($head)
    $rowHead += $head

    $detail = New-Object System.Windows.Forms.Label
    $detail.Text = ''
    $detail.Font = New-Object System.Drawing.Font('Segoe UI', 9)
    $detail.ForeColor = $dim
    $detail.Location = New-Object System.Drawing.Point(78, $y + 21)
    $detail.Size = New-Object System.Drawing.Size(560, 22)
    $card.Controls.Add($detail)
    $rowDetail += $detail
}

$bar = New-Object System.Windows.Forms.ProgressBar
$bar.Location = New-Object System.Drawing.Point(24, 404)
$bar.Size = New-Object System.Drawing.Size(400, 26)
$bar.Minimum = 0
$bar.Maximum = 1000
$form.Controls.Add($bar)

$pctLabel = New-Object System.Windows.Forms.Label
$pctLabel.Text = 'Ready when you are.'
$pctLabel.Font = New-Object System.Drawing.Font('Segoe UI', 10)
$pctLabel.ForeColor = $ink
$pctLabel.Location = New-Object System.Drawing.Point(24, 434)
$pctLabel.Size = New-Object System.Drawing.Size(400, 24)
$form.Controls.Add($pctLabel)

$btnMain = New-Object System.Windows.Forms.Button
$btnMain.Text = 'START'
$btnMain.Font = New-Object System.Drawing.Font('Segoe UI', 16, [System.Drawing.FontStyle]::Bold)
$btnMain.ForeColor = [System.Drawing.Color]::White
$btnMain.BackColor = $green
$btnMain.FlatStyle = 'Flat'
$btnMain.FlatAppearance.BorderSize = 0
$btnMain.Location = New-Object System.Drawing.Point(448, 400)
$btnMain.Size = New-Object System.Drawing.Size(228, 68)
$btnMain.Enabled = $false
$form.Controls.Add($btnMain)

$btnOwn = New-Object System.Windows.Forms.Button
$btnOwn.Text = 'Use my own dump...'
$btnOwn.Location = New-Object System.Drawing.Point(24, 482)
$btnOwn.Size = New-Object System.Drawing.Size(150, 32)
$form.Controls.Add($btnOwn)

$btnControls = New-Object System.Windows.Forms.Button
$btnControls.Text = 'Controls & devices...'
$btnControls.Location = New-Object System.Drawing.Point(180, 482)
$btnControls.Size = New-Object System.Drawing.Size(158, 32)
$form.Controls.Add($btnControls)

$btnLog = New-Object System.Windows.Forms.Button
$btnLog.Text = 'Show log'
$btnLog.Location = New-Object System.Drawing.Point(344, 482)
$btnLog.Size = New-Object System.Drawing.Size(88, 32)
$form.Controls.Add($btnLog)

$btnFolder = New-Object System.Windows.Forms.Button
$btnFolder.Text = 'Open folder'
$btnFolder.Location = New-Object System.Drawing.Point(438, 482)
$btnFolder.Size = New-Object System.Drawing.Size(106, 32)
$form.Controls.Add($btnFolder)

$tipLbl = New-Object System.Windows.Forms.Label
$tipLbl.Text = 'You can close this window at any time: it keeps working. Open Setup.bat again to see where it is.'
$tipLbl.Font = New-Object System.Drawing.Font('Segoe UI', 8.5)
$tipLbl.ForeColor = $dim
$tipLbl.Location = New-Object System.Drawing.Point(24, 528)
$tipLbl.Size = New-Object System.Drawing.Size(652, 24)
$form.Controls.Add($tipLbl)

# ---------------------------------------------------------------- state
$script:phase = 'idle'        # idle | download | unpack | build | done | failed
$script:failPhase = 'files'   # files | unpack | build
$script:useFiles = $false     # the files stage is part of the bar
$script:msg = ''
$script:dumpsrc = ''          # the dump path this build uses

# files stage
$script:parts = @()
$script:assetSize = @{}
$script:totalBytes = [double]0
$script:dl = @{}              # name -> @{ wc, tmp, final, expect, bytes, done, err, promoted }
$script:dlQueue = New-Object System.Collections.ArrayList
$script:readyBytes = [double]0
$script:dlShown = [double]0
$script:rate = 0.0
$script:lastBytes = [double]0
$script:lastTime = Get-Date
$script:unpackProc = $null
$script:unpackPart = 0
$script:unpackParts = 0
$script:unpackFrac = 0.0
$script:getPos = [long]0
$script:getPending = ''

# build stage
$script:buildProc = $null
$script:attachPid = 0
$script:buildPos = [long]0
$script:buildPending = ''
$script:steps = @()
$script:stepDone = @{}
$script:stepStart = @{}
$script:phaseFrac = @{}
$script:curStep = ''
$script:curPhase = ''
$script:endResult = ''
$script:lastError = ''

function Read-NewLogLines([string]$path, [long]$pos, [string]$pending) {
    if (-not (Test-Path -LiteralPath $path)) { return @{ lines = @(); pos = $pos; pending = $pending } }
    $lines = @()
    try {
        $fs = [System.IO.File]::Open($path, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, [System.IO.FileShare]::ReadWrite)
        try {
            if ($fs.Length -lt $pos) { $pos = 0; $pending = '' }
            if ($fs.Length -gt $pos) {
                [void]$fs.Seek($pos, [System.IO.SeekOrigin]::Begin)
                $count = [int][Math]::Min([long]1048576, $fs.Length - $pos)
                $buf = New-Object byte[] $count
                $read = $fs.Read($buf, 0, $count)
                if ($read -gt 0) {
                    $pos += $read
                    $text = $pending + [System.Text.Encoding]::UTF8.GetString($buf, 0, $read)
                    $parts = $text -split "`n"
                    $pending = [string]$parts[$parts.Length - 1]
                    for ($i = 0; $i -lt $parts.Length - 1; $i++) { $lines += ([string]$parts[$i]).TrimEnd("`r") }
                }
            }
        } finally { $fs.Dispose() }
    } catch { }
    return @{ lines = $lines; pos = $pos; pending = $pending }
}

function Get-DumpFolderReady {
    if (-not (Test-Path -LiteralPath $dumpDir)) { return $false }
    return (Test-Path -LiteralPath (Join-Path $dumpDir 'romfs\Shader')) -and (Test-Path -LiteralPath (Join-Path $dumpDir 'exefs\main.npdm'))
}
function Get-SavedDump {
    if ($Dump) { return $Dump }
    if (Test-Path -LiteralPath $dumpMemo) {
        $s = (Get-Content -Raw -LiteralPath $dumpMemo).Trim()
        if ($s -and (Test-Path -LiteralPath $s)) { return $s }
    }
    return ''
}
function Save-Dump([string]$path) { Set-Content -LiteralPath $dumpMemo -Value $path -Encoding UTF8 }

function Set-IniFile([string]$path, [string]$key, [string]$value) {
    $lines = @()
    if (Test-Path -LiteralPath $path) { $lines = @(Get-Content -LiteralPath $path) }
    $found = $false
    $out = @()
    $rx = '^\s*' + [regex]::Escape($key) + '\s*='
    foreach ($l in $lines) {
        if ($l -match $rx) { $out += ($key + ' = ' + $value); $found = $true }
        else { $out += $l }
    }
    if (-not $found) { $out += ($key + ' = ' + $value) }
    [System.IO.File]::WriteAllLines($path, [string[]]$out, (New-Object System.Text.UTF8Encoding($false)))
}

# controls changed before the first build wait in pending.ini; they go into spr.ini once it exists
function Apply-PendingSettings {
    $ini = Join-Path $dest 'spr.ini'
    $pending = Join-Path $stateDir 'pending.ini'
    if (-not (Test-Path -LiteralPath $ini) -or -not (Test-Path -LiteralPath $pending)) { return }
    try {
        foreach ($l in @(Get-Content -LiteralPath $pending)) {
            if ($l -match '^\s*([#;A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.*)$') {
                Set-IniFile $ini $Matches[1].Trim() $Matches[2].Trim()
            }
        }
        Remove-Item -LiteralPath $pending -Force -ErrorAction SilentlyContinue
    } catch { }
}

function Minutes-Text([double]$sec) {
    if ($sec -lt 50) { return 'less than a minute' }
    $m = [int][Math]::Round($sec / 60.0)
    if ($m -lt 2) { return 'about 1 minute' }
    return ('about {0} minutes' -f $m)
}

# ---------------------------------------------------------------- files stage
function Start-Files {
    $script:phase = 'download'
    $script:useFiles = $true
    $script:msg = ''
    $metaFile = Join-Path $here 'dump-parts.json'
    try {
        $wc0 = New-Object System.Net.WebClient
        $wc0.Headers.Add('User-Agent', 'RaidersPC-setup')
        $wc0.DownloadFile($metaUrl, $metaFile)
        $meta = Get-Content -Raw -LiteralPath $metaFile | ConvertFrom-Json
        $script:parts = @()
        foreach ($p in $meta.parts) { $script:parts += @{ name = [string]$p.name; bytes = [double]$p.bytes } }
    } catch {
        $script:phase = 'failed'
        $script:failPhase = 'files'
        $script:msg = 'Could not reach GitHub to read the file list. Check the internet connection, then press Retry.'
        return
    }
    if ($script:parts.Count -lt 1) {
        $script:phase = 'failed'
        $script:failPhase = 'files'
        $script:msg = 'The GitHub release listed no game file parts.'
        return
    }
    try {
        $wc1 = New-Object System.Net.WebClient
        $wc1.Headers.Add('User-Agent', 'RaidersPC-setup')
        $rel = $wc1.DownloadString($apiUrl) | ConvertFrom-Json
        foreach ($a in $rel.assets) { $script:assetSize[[string]$a.name] = [double]$a.size }
    } catch { }
    $script:totalBytes = 0.0
    foreach ($p in $script:parts) { $script:totalBytes += [double]$p.bytes }

    $need = $script:totalBytes * 2 + 2GB
    try {
        $root = [System.IO.Path]::GetPathRoot($here)
        $free = (New-Object System.IO.DriveInfo($root)).AvailableFreeSpace
        if ($free -lt $need) {
            $r = [System.Windows.Forms.MessageBox]::Show($form, ("This drive has {0:N1} GB free; the game files and the build need about {1:N0} GB.`r`n`r`nContinue anyway?" -f ($free / 1GB), ($need / 1GB)), 'Splatoon Raiders PC', [System.Windows.Forms.MessageBoxButtons]::YesNo)
            if ($r -ne [System.Windows.Forms.DialogResult]::Yes) { $script:phase = 'idle'; return }
        }
    } catch { }

    if (-not (Test-Path -LiteralPath $curl)) {
        $script:phase = 'failed'
        $script:failPhase = 'files'
        $script:msg = 'curl.exe was not found in Windows (System32). Use "Use my own dump..." with a dump folder, or update Windows.'
        return
    }
    [void][System.IO.Directory]::CreateDirectory($partsDir)
    $script:dl = @{}
    $script:dlQueue = New-Object System.Collections.ArrayList
    $script:readyBytes = [double]0
    $script:lastBytes = [double]0
    $script:lastTime = Get-Date
    $script:rate = 0.0
    foreach ($p in $script:parts) {
        $final = Join-Path $partsDir $p.name
        $want = 0.0
        if ($script:assetSize.ContainsKey($p.name)) { $want = [double]$script:assetSize[$p.name] }
        $have = [double]0
        if (Test-Path -LiteralPath $final) { $have = (Get-Item -LiteralPath $final).Length }
        if ($have -gt 0 -and ($want -le 0 -or $have -eq [long]$want)) {
            $script:readyBytes += [double]$p.bytes
            continue
        }
        $tmp = $final + '.part'
        if ((Test-Path -LiteralPath $tmp) -and $want -gt 0 -and ((Get-Item -LiteralPath $tmp).Length -eq [long]$want)) {
            Move-Item -LiteralPath $tmp -Destination $final -Force
            $script:readyBytes += [double]$p.bytes
            continue
        }
        # a partial .part left by an earlier run is kept: curl -C - carries on from its size
        $script:dl[$p.name] = @{ proc = $null; tmp = $tmp; final = $final; expect = $want; promoted = $false; exit = $null }
        [void]$script:dlQueue.Add($p.name)
    }
    $script:dlShown = $script:readyBytes
    Start-NextStreams
}

function Start-NextStreams {
    $active = 0
    foreach ($k in @($script:dl.Keys)) {
        $e = $script:dl[$k]
        if ($e.proc -and -not $e.proc.HasExited) { $active++ }
    }
    while ($active -lt $maxStreams -and $script:dlQueue.Count -gt 0) {
        $name = [string]$script:dlQueue[0]
        $script:dlQueue.RemoveAt(0)
        $e = $script:dl[$name]
        $argLine = '-L --fail --silent --show-error --retry 5 --retry-delay 2 --connect-timeout 30 -C - -o "{0}" "{1}"' -f $e.tmp, ($releaseUrl + '/' + $name)
        try {
            $p = Start-Process -FilePath $curl -ArgumentList $argLine -WindowStyle Hidden -PassThru
            try { $null = $p.Handle } catch { }
            $e.proc = $p
        } catch {
            $script:phase = 'failed'
            $script:failPhase = 'files'
            $script:msg = 'Could not start curl.exe: ' + $_.Exception.Message
            return
        }
        $active++
    }
    if ($active -eq 0 -and $script:dlQueue.Count -eq 0 -and $script:dl.Count -eq 0) { Start-Unpack }
}

function Tick-Downloads {
    $promoted = $false
    foreach ($name in @($script:dl.Keys)) {
        $e = $script:dl[$name]
        if (-not $e.proc -or -not $e.proc.HasExited) { continue }
        $code = 0
        try { $code = [int]$e.proc.ExitCode } catch { $code = 0 }
        $got = [double]0
        if (Test-Path -LiteralPath $e.tmp) { $got = (Get-Item -LiteralPath $e.tmp).Length }
        if ($got -gt 0 -and ($e.expect -le 0 -or $got -eq [long]$e.expect) -and ($code -eq 0 -or $got -gt 0)) {
            Move-Item -LiteralPath $e.tmp -Destination $e.final -Force
            $partBytes = 0.0
            foreach ($p in $script:parts) { if ($p.name -eq $name) { $partBytes = [double]$p.bytes } }
            $script:readyBytes += $partBytes
            $e.promoted = $true
            $promoted = $true
        } else {
            $script:phase = 'failed'
            $script:failPhase = 'files'
            if ($e.expect -gt 0 -and $got -lt [long]$e.expect) {
                $script:msg = ('{0} stopped at {1:N0} of {2:N0} MB (curl exit {3}). Press RETRY: it carries on from there.' -f $name, ($got / 1MB), ($e.expect / 1MB), $code)
            } else {
                $script:msg = ('Downloading {0} failed (curl exit {1}). Press RETRY: finished files are kept and it carries on.' -f $name, $code)
            }
            foreach ($k in @($script:dl.Keys)) {
                if ($script:dl.ContainsKey($k) -and $script:dl[$k].proc -and -not $script:dl[$k].proc.HasExited) {
                    try { $script:dl[$k].proc.Kill() } catch { }
                }
            }
            return
        }
    }
    if ($promoted) {
        foreach ($name in @($script:dl.Keys)) { if ($script:dl[$name].promoted) { $script:dl.Remove($name) } }
        Start-NextStreams
        if ($script:phase -ne 'download') { return }
    }
    $activeBytes = [double]0
    foreach ($name in @($script:dl.Keys)) {
        $e = $script:dl[$name]
        if (Test-Path -LiteralPath $e.tmp) { try { $activeBytes += (Get-Item -LiteralPath $e.tmp).Length } catch { } }
    }
    $totalDone = $script:readyBytes + $activeBytes
    $now = Get-Date
    $dt = ($now - $script:lastTime).TotalSeconds
    if ($dt -ge 0.4) {
        $inst = ($totalDone - $script:lastBytes) / $dt
        if ($inst -lt 0) { $inst = 0 }
        if ($script:rate -le 0) { $script:rate = $inst } else { $script:rate = 0.7 * $script:rate + 0.3 * $inst }
        $script:lastBytes = $totalDone
        $script:lastTime = $now
    }
    $script:dlShown = $totalDone
}

# ---------------------------------------------------------------- unpack stage
function Start-Unpack {
    if (-not (Test-Path -LiteralPath $python)) { $script:phase = 'failed'; $script:failPhase = 'files'; $script:msg = 'python\python.exe is missing: unzip the whole raiders-pc-setup zip again.'; return }
    if (-not (Test-Path -LiteralPath $unpacker)) { $script:phase = 'failed'; $script:failPhase = 'files'; $script:msg = 'zip_dump.py is missing: unzip the whole raiders-pc-setup zip again.'; return }
    try { Set-Content -LiteralPath $getLog -Value '' -Encoding UTF8 } catch { }
    try { Set-Content -LiteralPath $getErr -Value '' -Encoding UTF8 } catch { }
    $script:getPos = [long]0
    $script:getPending = ''
    $script:unpackPart = 0
    $script:unpackParts = $script:parts.Count
    $script:unpackFrac = 0.0
    $argList = @($unpacker, 'unpack', '--dst', $dumpDir, '--src')
    foreach ($p in $script:parts) { $argList += (Join-Path $partsDir $p.name) }
    $expectedFile = Join-Path $here 'tools\data\expected-raiders.json'
    if (Test-Path -LiteralPath $expectedFile) { $argList += @('--expected', $expectedFile) }
    $quoted = @()
    foreach ($a in $argList) { $quoted += ('"' + $a + '"') }
    $p = Start-Process -FilePath $python -ArgumentList ($quoted -join ' ') -WindowStyle Hidden -PassThru -RedirectStandardOutput $getLog -RedirectStandardError $getErr
    try { $null = $p.Handle } catch { }
    $script:unpackProc = $p
    $script:phase = 'unpack'
}

function Tick-Unpack {
    $r = Read-NewLogLines $getLog $script:getPos $script:getPending
    $script:getPos = $r.pos
    $script:getPending = $r.pending
    foreach ($line in $r.lines) {
        if ($line -match 'unpacking \d+ entries from dump-part-(\d+)\.zip') {
            $n = [int]$Matches[1]
            if ($n -ge 0 -and $n -lt $script:unpackParts) { $script:unpackPart = $n }
            $script:unpackFrac = 0.0
        } elseif ($line -match '^\s*(\d+)/(\d+) unpacked') {
            $d = [double]$Matches[1]
            $t = [double]$Matches[2]
            if ($t -gt 0) { $script:unpackFrac = $d / $t; if ($script:unpackFrac -gt 1) { $script:unpackFrac = 1 } }
        }
    }
    $proc = $script:unpackProc
    $exited = $true
    if ($proc) { try { $exited = $proc.HasExited } catch { $exited = $true } }
    if ($exited) {
        $code = 1
        if ($proc) { try { $code = [int]$proc.ExitCode } catch { $code = 1 } }
        $script:unpackProc = $null
        if ($code -eq 0 -and (Get-DumpFolderReady)) {
            Save-Dump $dumpDir
            Start-Build $dumpDir
        } else {
            $script:phase = 'failed'
            $script:failPhase = 'unpack'
            $script:msg = 'Unpacking stopped with an error. Press Retry, or Show log for the details.'
            try {
                $tail = (Get-Content -LiteralPath $getErr -Tail 3 -ErrorAction SilentlyContinue) -join ' '
                if ($tail) { $script:msg = $tail + ' ' + $script:msg }
            } catch { }
        }
    }
}

# ---------------------------------------------------------------- build stage
function Start-Build([string]$dumpPath) {
    if (-not $dumpPath) { return }
    if (-not (Test-Path -LiteralPath $ps1)) {
        $script:phase = 'failed'; $script:failPhase = 'build'
        $script:msg = 'Setup-Raiders-PC.ps1 is missing next to Setup.bat. Unzip the whole zip again.'
        return
    }
    $script:dumpsrc = $dumpPath
    Save-Dump $dumpPath
    $script:steps = @(); $script:stepDone = @{}; $script:stepStart = @{}; $script:phaseFrac = @{}
    $script:curStep = ''; $script:curPhase = ''; $script:endResult = ''; $script:lastError = ''
    $script:buildPos = [long]0; $script:buildPending = ''
    try { Set-Content -LiteralPath $logFile -Value '' -Encoding UTF8 } catch { }
    try { Set-Content -LiteralPath $errFile -Value '' -Encoding UTF8 } catch { }
    $jobs = [Math]::Max(2, [Math]::Min(12, [Environment]::ProcessorCount - 2))
    $argLine = '-NoProfile -ExecutionPolicy Bypass -File "{0}" -Dump "{1}" -Jobs {2}' -f $ps1, $dumpPath, $jobs
    try {
        $p = Start-Process -FilePath 'powershell.exe' -ArgumentList $argLine -WindowStyle Hidden -PassThru -RedirectStandardOutput $logFile -RedirectStandardError $errFile
    } catch {
        $script:phase = 'failed'; $script:failPhase = 'build'
        $script:msg = 'Could not start the build: ' + $_.Exception.Message
        return
    }
    try { $null = $p.Handle } catch { }
    $script:buildProc = $p
    $script:attachPid = 0
    $script:phase = 'build'
    $script:msg = ''
    Set-Content -LiteralPath $runMemo -Value ("{0}`n{1}`n{2}" -f $p.Id, $logFile, $dumpPath) -Encoding UTF8
}

function Attach-Build {
    if (-not (Test-Path -LiteralPath $runMemo)) { return $false }
    try {
        $rows = Get-Content -LiteralPath $runMemo
        if (-not $rows -or $rows.Count -lt 2) { return $false }
        $procId = [int]$rows[0]
        $p = Get-Process -Id $procId -ErrorAction SilentlyContinue
        if (-not $p) { return $false }
        $script:attachPid = $procId
        $script:buildProc = $null
        $script:buildPos = [long]0
        $script:buildPending = ''
        if ($rows.Count -ge 3) { $script:dumpsrc = [string]$rows[2] }
        $script:phase = 'build'
        return $true
    } catch { return $false }
}

function Handle-BuildLine([string]$line) {
    if ($line.StartsWith('{')) {
        $e = $null
        try { $e = $line | ConvertFrom-Json } catch { return }
        if ($null -eq $e -or -not $e.type) { return }
        switch ([string]$e.type) {
            'start' {
                $script:steps = @()
                foreach ($s in $e.steps) { $script:steps += [string]$s }
            }
            'step' {
                $id = [string]$e.step
                if ([string]$e.state -eq 'started') {
                    $script:curStep = $id
                    $script:stepStart[$id] = Get-Date
                    $script:curPhase = ''
                } else {
                    $script:stepDone[$id] = [string]$e.state
                    if ($script:curStep -eq $id) { $script:curStep = ''; $script:curPhase = '' }
                }
            }
            'progress' {
                $id = [string]$e.step
                if (-not $script:stepDone.ContainsKey($id)) { $script:curStep = $id }
                $script:curPhase = [string]$e.phase
                if (-not $script:stepStart.ContainsKey($id)) { $script:stepStart[$id] = Get-Date }
                if ($null -ne $e.done -and $null -ne $e.total) {
                    $tot = [double]$e.total
                    if ($tot -gt 0) {
                        $f = [double]$e.done / $tot
                        if ($f -gt 1) { $f = 1 }
                        if (-not $script:phaseFrac.ContainsKey($id) -or $f -gt [double]$script:phaseFrac[$id]) { $script:phaseFrac[$id] = $f }
                    }
                }
            }
            'error' { $script:lastError = T ([string]$e.id) $e.params }
            'warning' { }
            'end' { $script:endResult = [string]$e.result }
        }
        return
    }
    if ($line -match 'Drawing the keyboard and mouse prompts') { $script:curStep = 'prompts'; $script:curPhase = '' }
    elseif ($line -match 'Done\. Next:') { $script:endResult = 'ok' }
}

function Get-NinjaCounts {
    $p = Join-Path $here 'temp\logs\compile.log'
    if (-not (Test-Path -LiteralPath $p)) { return $null }
    try {
        $fs = [System.IO.File]::Open($p, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, [System.IO.FileShare]::ReadWrite)
        try {
            $len = $fs.Length
            $take = [int][Math]::Min([long]65536, $len)
            [void]$fs.Seek($len - $take, [System.IO.SeekOrigin]::Begin)
            $buf = New-Object byte[] $take
            $read = $fs.Read($buf, 0, $take)
            $text = [System.Text.Encoding]::UTF8.GetString($buf, 0, $read)
        } finally { $fs.Dispose() }
        $ms = [regex]::Matches($text, '\[(\d+)/(\d+)\]')
        if ($ms.Count -eq 0) { return $null }
        $m = $ms[$ms.Count - 1]
        $n = [int]$m.Groups[1].Value
        $tot = [int]$m.Groups[2].Value
        if ($tot -le 0 -or $n -gt $tot) { return $null }
        return @{ n = $n; total = $tot; frac = ([double]$n / [double]$tot) }
    } catch { return $null }
}

function Get-Weight([string]$s) {
    if ($expected.ContainsKey($s)) { return [double]$expected[$s] }
    return 60.0
}
function Get-CompileFrac {
    $c = Get-NinjaCounts
    if ($c) { return [double]$c.frac }
    return 0.0
}
function Get-BuildFrac {
    $s = $script:curStep
    $total = 0.0
    foreach ($x in $script:steps) { $total += Get-Weight $x }
    if ($total -le 0) { return 0.0 }
    $doneW = 0.0
    $curW = 0.0
    $curFrac = 0.0
    foreach ($x in $script:steps) {
        if ($script:stepDone.ContainsKey($x)) { $doneW += Get-Weight $x; continue }
        if ($x -ne $s) { continue }
        $curW = Get-Weight $x
        if ($x -eq 'compile') { $curFrac = Get-CompileFrac }
        if ($curFrac -le 0 -and $script:phaseFrac.ContainsKey($x)) { $curFrac = [double]$script:phaseFrac[$x] }
        if ($curFrac -le 0 -and $script:stepStart.ContainsKey($x)) {
            $el = ((Get-Date) - $script:stepStart[$x]).TotalSeconds
            if ($el -gt 0) { $curFrac = $el / (Get-Weight $x); if ($curFrac -gt 0.95) { $curFrac = 0.95 } }
        }
    }
    if ($s -eq 'prompts') { return 0.995 }
    $f = ($doneW + $curW * $curFrac) / $total
    if ($f -gt 0.995) { $f = 0.995 }
    return $f
}
function Get-BuildEta {
    $remain = 0.0
    if ($script:curStep -and $script:curStep -ne 'prompts') {
        $f = 0.0
        if ($script:curStep -eq 'compile') { $f = Get-CompileFrac }
        if ($f -le 0 -and $script:phaseFrac.ContainsKey($script:curStep)) { $f = [double]$script:phaseFrac[$script:curStep] }
        $el = 0.0
        if ($script:stepStart.ContainsKey($script:curStep)) { $el = ((Get-Date) - $script:stepStart[$script:curStep]).TotalSeconds }
        if ($f -gt 0.03 -and $el -gt 15) { $remain += $el * (1.0 - $f) / $f }
        else { $remain += (1.0 - $f) * (Get-Weight $script:curStep) }
    }
    foreach ($x in $script:steps) {
        if ($script:stepDone.ContainsKey($x)) { continue }
        if ($x -eq $script:curStep) { continue }
        $remain += Get-Weight $x
    }
    return $remain
}

function Tick-Build {
    $r = Read-NewLogLines $logFile $script:buildPos $script:buildPending
    $script:buildPos = $r.pos
    $script:buildPending = $r.pending
    foreach ($l in $r.lines) { Handle-BuildLine $l }

    $exited = $true
    if ($script:buildProc) { try { $exited = $script:buildProc.HasExited } catch { $exited = $true } }
    elseif ($script:attachPid -gt 0) { $exited = -not (Get-Process -Id $script:attachPid -ErrorAction SilentlyContinue) }
    if ($exited) {
        $r = Read-NewLogLines $logFile $script:buildPos $script:buildPending
        $script:buildPos = $r.pos
        $script:buildPending = $r.pending
        foreach ($l in $r.lines) { Handle-BuildLine $l }
        $code = 0
        if ($script:buildProc) { try { $code = [int]$script:buildProc.ExitCode } catch { $code = 0 } }
        $script:buildProc = $null
        $script:attachPid = 0
        Remove-Item -LiteralPath $runMemo -ErrorAction SilentlyContinue
        if ((Test-Path -LiteralPath $exe) -and ($code -eq 0 -or $script:endResult -eq 'ok')) {
            Apply-PendingSettings
            $script:phase = 'done'
        } else {
            $script:phase = 'failed'
            $script:failPhase = 'build'
            if ($script:lastError) { $script:msg = $script:lastError + ' Press Retry to carry on from where it stopped.' }
            else { $script:msg = 'The build stopped with an error. Press Retry to carry on, or Show log for the details.' }
        }
    }
}

# ---------------------------------------------------------------- the view
function Set-Row([int]$i, [string]$state, [string]$detail) {
    $tag = $rowTag[$i]
    switch ($state) {
        'wait' { $tag.Text = 'WAIT'; $tag.ForeColor = $dim }
        'now' { $tag.Text = 'NOW'; $tag.ForeColor = $blue }
        'ok' { $tag.Text = 'DONE'; $tag.ForeColor = $green }
        'err' { $tag.Text = 'ERR'; $tag.ForeColor = $red }
    }
    $rowDetail[$i].Text = $detail
}

function Refresh-Ui {
    if ($script:phase -eq 'download') { Tick-Downloads }
    elseif ($script:phase -eq 'unpack') { Tick-Unpack }
    elseif ($script:phase -eq 'build') { Tick-Build }

    $filesDone = ($script:phase -eq 'build' -or $script:phase -eq 'done') -and $script:useFiles
    $filesReady = Get-DumpFolderReady
    if ($script:phase -eq 'download') {
        $tot = $script:totalBytes
        $done = [double]$script:dlShown
        $eta = ''
        if ($script:rate -gt 50000 -and $tot -gt 0) { $eta = ' - ' + (Minutes-Text (($tot - $done) / $script:rate)) + ' left' }
        Set-Row 0 'now' ('Downloading the game files: {0:N1} of {1:N1} GB, {2:N1} MB/s{3}' -f ($done / 1GB), ($tot / 1GB), ($script:rate / 1MB), $eta)
    } elseif ($script:phase -eq 'unpack') {
        $pctU = 0
        if ($script:unpackParts -gt 0) { $pctU = [int][Math]::Round(100.0 * ($script:unpackPart + $script:unpackFrac) / $script:unpackParts) }
        Set-Row 0 'now' ('Unpacking the game files ({0}%) - a few minutes' -f $pctU)
    } elseif ($filesDone) {
        Set-Row 0 'ok' 'Ready - the game files are in RaidersDump'
    } elseif ($script:dumpsrc -and ($script:phase -eq 'build' -or $script:phase -eq 'done' -or $script:phase -eq 'failed')) {
        Set-Row 0 'ok' ('Using your dump: ' + $script:dumpsrc)
    } elseif ($filesReady) {
        Set-Row 0 'ok' ('Using the game files in ' + $dumpDir)
    } elseif ($script:phase -eq 'failed' -and $script:failPhase -eq 'files') {
        Set-Row 0 'err' $script:msg
    } else {
        Set-Row 0 'wait' 'Ready to start'
    }

    if ($script:phase -eq 'build') {
        $name = ''
        if ($script:curStep -eq 'prompts') { $name = 'Finishing: the PC settings and keyboard prompts' }
        elseif ($script:curStep) { $name = T ('step.' + $script:curStep) }
        if (-not $name) { $name = 'Starting the build' }
        $idx = 0; $n = $script:steps.Count
        if ($script:curStep -and $n -gt 0) {
            for ($i = 0; $i -lt $n; $i++) { if ($script:steps[$i] -eq $script:curStep) { $idx = $i + 1 } }
        }
        $left = Minutes-Text (Get-BuildEta)
        $detail = ('Step {0} of {1}: {2} - {3} left' -f $idx, $n, $name, $left)
        if ($script:curStep -eq 'compile') {
            $c = Get-NinjaCounts
            if ($c) { $detail = ('Step {0} of {1}: Compiling the game: {2} of {3} parts done - {4} left' -f $idx, $n, $c.n, $c.total, $left) }
        }
        Set-Row 1 'now' $detail
    } elseif ($script:phase -eq 'done') {
        Set-Row 1 'ok' 'The game is built (RaidersPC)'
    } elseif ($script:phase -eq 'failed' -and $script:failPhase -eq 'build') {
        Set-Row 1 'err' $script:msg
    } elseif ($script:phase -eq 'failed' -and $script:failPhase -eq 'unpack') {
        Set-Row 1 'wait' 'Waiting for the game files'
    } elseif ($script:phase -eq 'download' -or $script:phase -eq 'unpack') {
        Set-Row 1 'wait' 'Starts by itself when the game files are ready'
    } else {
        Set-Row 1 'wait' 'Waiting'
    }

    if ($script:phase -eq 'done') { Set-Row 2 'ok' 'Press PLAY. In the game: Options > Motion Controls > Off. F1 = PC menu.' }
    elseif ($script:phase -eq 'failed' -and $script:failPhase -eq 'unpack') { Set-Row 2 'wait' $script:msg }
    else { Set-Row 2 'wait' 'Not yet' }

    $pct = 0.0
    if ($script:phase -eq 'download') {
        if ($script:totalBytes -gt 0) { $pct = 30.0 * ([double]$script:dlShown) / $script:totalBytes }
    } elseif ($script:phase -eq 'unpack') {
        $f = 0.0
        if ($script:unpackParts -gt 0) { $f = ([double]$script:unpackPart + $script:unpackFrac) / $script:unpackParts }
        if ($f -gt 1) { $f = 1 }
        $pct = 30.0 + 15.0 * $f
    } elseif ($script:phase -eq 'build') {
        $bf = Get-BuildFrac
        if ($script:useFiles) { $pct = 45.0 + 54.5 * $bf } else { $pct = 99.5 * $bf }
    } elseif ($script:phase -eq 'done') { $pct = 100.0 }
    elseif ($script:phase -eq 'failed') {
        if ($script:failPhase -eq 'unpack') { $pct = 30.0 }
        elseif ($script:failPhase -eq 'build') {
            $bf = Get-BuildFrac
            if ($script:useFiles) { $pct = 45.0 + 54.5 * $bf } else { $pct = 99.5 * $bf }
        }
    }
    if ($pct -lt 0) { $pct = 0 }
    if ($pct -gt 100) { $pct = 100 }
    if ($script:phase -eq 'download' -or $script:phase -eq 'unpack' -or $script:phase -eq 'build') {
        $bar.Value = [int][Math]::Max(0, [Math]::Min(1000, [Math]::Round($pct * 10)))
        $pctLabel.Text = ('{0}% done' -f [int][Math]::Round($pct))
    } elseif ($script:phase -eq 'done') {
        $bar.Value = 1000
        $pctLabel.Text = '100% - ready to play'
    } elseif ($script:phase -eq 'failed') {
        $bar.Value = [int][Math]::Max(0, [Math]::Min(1000, [Math]::Round($pct * 10)))
        $pctLabel.Text = ('{0}% done - stopped with an error' -f [int][Math]::Round($pct))
    }

    if ($script:phase -eq 'done') { $btnMain.Text = 'PLAY'; $btnMain.Enabled = $true }
    elseif ($script:phase -eq 'failed') { $btnMain.Text = 'RETRY'; $btnMain.Enabled = $true }
    elseif ($script:phase -eq 'idle') { $btnMain.Text = 'START'; $btnMain.Enabled = $true }
    else { $btnMain.Text = 'Working...'; $btnMain.Enabled = $false }
    if ($script:phase -eq 'download' -or $script:phase -eq 'unpack' -or $script:phase -eq 'build') { $btnOwn.Enabled = $false } else { $btnOwn.Enabled = $true }
}

# ---------------------------------------------------------------- actions
function Auto-Start {
    if (Test-Path -LiteralPath $exe) { Apply-PendingSettings; $script:phase = 'done'; return }
    if (Attach-Build) { return }
    $own = Get-SavedDump
    if ($own) { Start-Build $own; return }
    if (Get-DumpFolderReady) { Start-Build $dumpDir; return }
    Start-Files
}

function Retry-Work {
    if ($script:failPhase -eq 'build') { Start-Build $script:dumpsrc; return }
    if ($script:failPhase -eq 'unpack') { Start-Unpack; return }
    Start-Files
}

function Pick-Dump {
    $r = [System.Windows.Forms.MessageBox]::Show($form, "Do you have your own Splatoon Raiders dump on this PC?`r`n`r`nYes: pick its folder (holds base and updates, or exefs and romfs)`r`nNo: pick a .nup file`r`n`r`nCancel: do nothing", 'Use my own dump', [System.Windows.Forms.MessageBoxButtons]::YesNoCancel)
    if ($r -eq [System.Windows.Forms.DialogResult]::Cancel) { return '' }
    if ($r -eq [System.Windows.Forms.DialogResult]::Yes) {
        $dlg = New-Object System.Windows.Forms.FolderBrowserDialog
        $dlg.Description = 'Pick your Splatoon Raiders dump folder'
        $dlg.ShowNewFolderButton = $false
        if ($dlg.ShowDialog($form) -eq [System.Windows.Forms.DialogResult]::OK) { return $dlg.SelectedPath }
        return ''
    }
    $dlg2 = New-Object System.Windows.Forms.OpenFileDialog
    $dlg2.Title = 'Pick your Splatoon Raiders .nup file'
    $dlg2.Filter = 'Splatoon Raiders .nup (*.nup)|*.nup|All files (*.*)|*.*'
    if ($dlg2.ShowDialog($form) -eq [System.Windows.Forms.DialogResult]::OK) { return $dlg2.FileName }
    return ''
}

$btnMain.Add_Click({
    try {
        if ($script:phase -eq 'done') {
            Apply-PendingSettings
            if (Test-Path -LiteralPath $playBat) { Start-Process -FilePath $playBat -WorkingDirectory $dest }
            else { Start-Process -FilePath $exe -WorkingDirectory $dest }
            $form.Close()
            return
        }
        if ($script:phase -eq 'failed') { Retry-Work; return }
        if ($script:phase -eq 'idle') { Auto-Start; return }
    } catch { }
})
$btnOwn.Add_Click({
    try {
        $p = Pick-Dump
        if (-not $p) { return }
        Save-Dump $p
        $script:useFiles = $false
        Start-Build $p
    } catch { }
})
$btnLog.Add_Click({
    try {
        if (Test-Path -LiteralPath $logFile) {
            if ((Get-Item -LiteralPath $logFile).Length -gt 0) { Start-Process -FilePath 'notepad.exe' -ArgumentList ('"' + $logFile + '"'); return }
        }
        if (Test-Path -LiteralPath $getLog) {
            if ((Get-Item -LiteralPath $getLog).Length -gt 0) { Start-Process -FilePath 'notepad.exe' -ArgumentList ('"' + $getLog + '"'); return }
        }
        if (Test-Path -LiteralPath $errFile) { Start-Process -FilePath 'notepad.exe' -ArgumentList ('"' + $errFile + '"'); return }
        if (Test-Path -LiteralPath $getErr) { Start-Process -FilePath 'notepad.exe' -ArgumentList ('"' + $getErr + '"'); return }
        [void][System.Windows.Forms.MessageBox]::Show($form, 'No log yet.', 'Splatoon Raiders PC')
    } catch { }
})
$btnControls.Add_Click({
    try {
        $cw = Join-Path $here 'Controls-Window.ps1'
        if (Test-Path -LiteralPath $cw) {
            Start-Process -FilePath 'powershell.exe' -ArgumentList ('-NoProfile -ExecutionPolicy Bypass -STA -File "{0}"' -f $cw)
        }
    } catch { }
})
$btnFolder.Add_Click({ try { Start-Process -FilePath 'explorer.exe' -ArgumentList ('"' + $here + '"') } catch { } })

$form.Add_FormClosing({
    param($sender, $e)
    if ($script:phase -eq 'download' -or $script:phase -eq 'unpack' -or $script:phase -eq 'build') {
        $ans = [System.Windows.Forms.MessageBox]::Show($form, "Still working.`r`n`r`nClosing this window lets it carry on in the background; Setup.bat opened again shows where it is. Close anyway?", 'Splatoon Raiders PC', [System.Windows.Forms.MessageBoxButtons]::OKCancel)
        if ($ans -ne [System.Windows.Forms.DialogResult]::OK) { $e.Cancel = $true }
    }
})

$timer = New-Object System.Windows.Forms.Timer
$timer.Interval = 400
$timer.Add_Tick({ try { Refresh-Ui } catch { } })

$form.Add_Shown({
    try {
        $timer.Start()
        Auto-Start
        Refresh-Ui
    } catch {
        $script:phase = 'failed'; $script:failPhase = 'files'
        $script:msg = 'Window error: ' + $_.Exception.Message
        Refresh-Ui
    }
})

[void]$form.ShowDialog()
