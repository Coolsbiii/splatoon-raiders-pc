<#
  Splatoon Raiders PC - get the game files: the one-click download of the dump the setup needs.

  The engine (this setup folder) carries no game data, so the 13 GB Splatoon Raiders files have to be
  on the PC first. They are published as eight stored zip parts on this project's `raiders-dump`
  release (the same files the GitHub build uses). Get-Dump.bat starts this script: it downloads the
  parts into parts\ beside this script (skipping any part already complete, so a retry resumes),
  unpacks them with the bundled Python and scripts/ci/zip_dump.py into RaidersDump\ (exefs\ and
  romfs\ directly, which Setup-Raiders-PC.ps1 reads) and then opens the setup window, which already
  knows that folder. Progress with percentages is shown for both halves.
#>
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
[System.Windows.Forms.Application]::EnableVisualStyles()
[System.Net.ServicePointManager]::SecurityProtocol = [System.Net.SecurityProtocolType]::Tls12

$here = $PSScriptRoot
$partsDir = Join-Path $here 'parts'
$dumpDir = Join-Path $here 'RaidersDump'
$logFile = Join-Path $here 'get-dump.log'
$errFile = Join-Path $here 'get-dump-err.log'
$python = Join-Path $here 'python\python.exe'
$unpacker = Join-Path $here 'zip_dump.py'
$wizard = Join-Path $here 'Setup-Wizard.ps1'
$stateDir = Join-Path $env:LOCALAPPDATA 'RaidersPC'
$dumpMemo = Join-Path $stateDir 'dump.txt'
[void][System.IO.Directory]::CreateDirectory($stateDir)

# hide the console Get-Dump.bat started with
try {
    Add-Type -Namespace SprGetDump -Name Native -MemberDefinition '[DllImport("kernel32.dll")] public static extern IntPtr GetConsoleWindow(); [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);' -ErrorAction SilentlyContinue
    $h = [SprGetDump.Native]::GetConsoleWindow()
    if ($h -ne [IntPtr]::Zero) { [void][SprGetDump.Native]::ShowWindow($h, 0) }
} catch { }

$releaseUrl = 'https://github.com/Coolsbiii/splatoon-raiders-pc/releases/download/raiders-dump'
$metaUrl = $releaseUrl + '/dump-parts.json'

# ---------------------------------------------------------------- the window
$form = New-Object System.Windows.Forms.Form
$form.Text = 'Splatoon Raiders PC - game files'
$form.ClientSize = New-Object System.Drawing.Size(640, 380)
$form.StartPosition = 'CenterScreen'
$form.FormBorderStyle = 'FixedDialog'
$form.MaximizeBox = $false
$form.BackColor = [System.Drawing.Color]::FromArgb(250, 250, 250)
$form.Font = New-Object System.Drawing.Font('Segoe UI', 10)

$head = New-Object System.Windows.Forms.Label
$head.Text = 'Splatoon Raiders PC - game files'
$head.Font = New-Object System.Drawing.Font('Segoe UI', 16, [System.Drawing.FontStyle]::Bold)
$head.Location = New-Object System.Drawing.Point(24, 18)
$head.Size = New-Object System.Drawing.Size(592, 34)
$form.Controls.Add($head)

$stepLabel = New-Object System.Windows.Forms.Label
$stepLabel.Text = 'The game files are about 13 GB'
$stepLabel.Font = New-Object System.Drawing.Font('Segoe UI', 11, [System.Drawing.FontStyle]::Bold)
$stepLabel.Location = New-Object System.Drawing.Point(24, 64)
$stepLabel.Size = New-Object System.Drawing.Size(592, 30)
$form.Controls.Add($stepLabel)

$bar = New-Object System.Windows.Forms.ProgressBar
$bar.Location = New-Object System.Drawing.Point(24, 102)
$bar.Size = New-Object System.Drawing.Size(592, 26)
$bar.Minimum = 0
$bar.Maximum = 1000
$form.Controls.Add($bar)

$pctLabel = New-Object System.Windows.Forms.Label
$pctLabel.Text = ''
$pctLabel.Location = New-Object System.Drawing.Point(24, 134)
$pctLabel.Size = New-Object System.Drawing.Size(592, 24)
$form.Controls.Add($pctLabel)

$detailLabel = New-Object System.Windows.Forms.Label
$detailLabel.Text = "The engine carries no game data. This downloads the Splatoon Raiders files (8 parts, about 13 GB) from this project's GitHub release into the 'parts' folder beside this window, unpacks them into 'RaidersDump' and then opens the setup window."
$detailLabel.Font = New-Object System.Drawing.Font('Segoe UI', 9)
$detailLabel.ForeColor = [System.Drawing.Color]::DimGray
$detailLabel.Location = New-Object System.Drawing.Point(24, 162)
$detailLabel.Size = New-Object System.Drawing.Size(592, 64)
$form.Controls.Add($detailLabel)

$whereLabel = New-Object System.Windows.Forms.Label
$whereLabel.Text = ''
$whereLabel.Font = New-Object System.Drawing.Font('Segoe UI', 8.5)
$whereLabel.ForeColor = [System.Drawing.Color]::Gray
$whereLabel.Location = New-Object System.Drawing.Point(24, 232)
$whereLabel.Size = New-Object System.Drawing.Size(592, 40)
$form.Controls.Add($whereLabel)

$tipLabel = New-Object System.Windows.Forms.Label
$tipLabel.Text = 'One time only. Needs about 28 GB free on this drive (13 GB of parts + 13 GB unpacked); the parts can be deleted afterwards.'
$tipLabel.Font = New-Object System.Drawing.Font('Segoe UI', 8.5)
$tipLabel.ForeColor = [System.Drawing.Color]::Gray
$tipLabel.Location = New-Object System.Drawing.Point(24, 280)
$tipLabel.Size = New-Object System.Drawing.Size(592, 36)
$form.Controls.Add($tipLabel)

$btnMain = New-Object System.Windows.Forms.Button
$btnMain.Text = 'Download (13 GB)'
$btnMain.Font = New-Object System.Drawing.Font('Segoe UI', 12, [System.Drawing.FontStyle]::Bold)
$btnMain.Location = New-Object System.Drawing.Point(404, 336)
$btnMain.Size = New-Object System.Drawing.Size(212, 36)
$form.Controls.Add($btnMain)

$btnLog = New-Object System.Windows.Forms.Button
$btnLog.Text = 'Show log'
$btnLog.Location = New-Object System.Drawing.Point(24, 336)
$btnLog.Size = New-Object System.Drawing.Size(104, 36)
$form.Controls.Add($btnLog)

$btnFolder = New-Object System.Windows.Forms.Button
$btnFolder.Text = 'Open folder'
$btnFolder.Location = New-Object System.Drawing.Point(138, 336)
$btnFolder.Size = New-Object System.Drawing.Size(114, 36)
$form.Controls.Add($btnFolder)

# ---------------------------------------------------------------- state
$script:phase = 'idle'          # idle | download | unpack | done | failed
$script:parts = @()
$script:totalBytes = [double]0
$script:bytesBefore = [double]0
$script:curIndex = 0
$script:curTmp = ''
$script:curFile = ''
$script:wc = $null
$script:unpackProc = $null
$script:logPos = [long]0
$script:logPending = ''
$script:unpackPart = 0
$script:unpackParts = 0
$script:unpackFrac = 0.0
$script:msg = ''
$script:rate = 0.0
$script:lastBytes = [double]0
$script:lastTime = Get-Date
$script:filesDone = 0
$script:assetSize = @{}
$script:dlDone = $false
$script:dlError = ''

function Save-Memo([string]$path) {
    Set-Content -LiteralPath $dumpMemo -Value $path -Encoding UTF8
}
function Get-WeightedPct {
    if ($script:phase -eq 'download') {
        if ($script:totalBytes -le 0) { return 0.0 }
        return 60.0 * $script:bytesBefore / $script:totalBytes
    }
    if ($script:phase -eq 'unpack') {
        if ($script:unpackParts -le 0) { return 60.0 }
        $f = ([double]$script:unpackPart + $script:unpackFrac) / [double]$script:unpackParts
        if ($f -gt 1) { $f = 1 }
        return 60.0 + 40.0 * $f
    }
    if ($script:phase -eq 'done') { return 100.0 }
    return 0.0
}

function Read-NewLogLines([string]$path, [long]$pos, [string]$pending) {
    # returns @{ lines = @(); pos = <long>; pending = <string> }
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

function Start-Download {
    $metaFile = Join-Path $here 'dump-parts.json'
    try {
        $wc0 = New-Object System.Net.WebClient
        $wc0.Headers.Add('User-Agent', 'RaidersPC-setup')
        $wc0.DownloadFile($metaUrl, $metaFile)
    } catch {
        $script:phase = 'failed'
        $script:msg = 'Could not reach GitHub to read the file list: ' + $_.Exception.Message
        return
    }
    try {
        $meta = Get-Content -Raw -LiteralPath $metaFile | ConvertFrom-Json
        $script:parts = @()
        foreach ($p in $meta.parts) { $script:parts += @{ name = [string]$p.name; bytes = [double]$p.bytes } }
    } catch {
        $script:phase = 'failed'
        $script:msg = 'The file list from GitHub could not be read.'
        return
    }
    # Exact zip sizes from the GitHub API: a finished download is checked against its real size (the json
    # bytes are the unpacked file sizes, a little smaller than the stored zip) and a complete part left on
    # disk by an earlier run is kept instead of fetched again.
    try {
        $wc1 = New-Object System.Net.WebClient
        $wc1.Headers.Add('User-Agent', 'RaidersPC-setup')
        $rel = $wc1.DownloadString('https://api.github.com/repos/Coolsbiii/splatoon-raiders-pc/releases/tags/raiders-dump') | ConvertFrom-Json
        foreach ($a in $rel.assets) { $script:assetSize[[string]$a.name] = [double]$a.size }
    } catch { }
    if ($script:parts.Count -lt 1) {
        $script:phase = 'failed'
        $script:msg = 'The GitHub release listed no game file parts.'
        return
    }
    $script:totalBytes = 0.0
    foreach ($p in $script:parts) { $script:totalBytes += [double]$p.bytes }

    # free space: the parts plus the unpacked tree, on the drive this folder sits on
    $need = $script:totalBytes * 2 + 2GB
    try {
        $root = [System.IO.Path]::GetPathRoot($here)
        $free = (New-Object System.IO.DriveInfo($root)).AvailableFreeSpace
        if ($free -lt $need) {
            $r = [System.Windows.Forms.MessageBox]::Show($form, ("This drive has {0:N1} GB free; the download and unpack need about {1:N0} GB.`r`n`r`nContinue anyway? (Move the setup folder to a bigger drive if not.)" -f ($free / 1GB), ($need / 1GB)), 'Splatoon Raiders PC - game files', [System.Windows.Forms.MessageBoxButtons]::YesNo)
            if ($r -ne [System.Windows.Forms.DialogResult]::Yes) { return }
        }
    } catch { }

    [void][System.IO.Directory]::CreateDirectory($partsDir)
    $script:bytesBefore = 0.0
    $script:curIndex = 0
    $script:phase = 'download'
    $script:lastBytes = 0.0
    $script:lastTime = Get-Date
    $script:rate = 0.0
    Start-NextPart
}

function Start-NextPart {
    while ($script:curIndex -lt $script:parts.Count) {
        $p = $script:parts[$script:curIndex]
        $final = Join-Path $partsDir $p.name
        $want = 0.0
        if ($script:assetSize.ContainsKey($p.name)) { $want = [double]$script:assetSize[$p.name] }
        if (Test-Path -LiteralPath $final) {
            $have = (Get-Item -LiteralPath $final).Length
            if ($want -le 0 -or $have -eq [long]$want) {
                $script:bytesBefore += [double]$p.bytes
                $script:curIndex++
                continue
            }
        }
        $script:curFile = $final
        $script:curTmp = $final + '.part'
        if ((Test-Path -LiteralPath $script:curTmp) -and $want -gt 0 -and ((Get-Item -LiteralPath $script:curTmp).Length -eq [long]$want)) {
            Move-Item -LiteralPath $script:curTmp -Destination $final -Force
            $script:bytesBefore += [double]$p.bytes
            $script:curIndex++
            continue
        }
        if (Test-Path -LiteralPath $script:curTmp) { Remove-Item -LiteralPath $script:curTmp -Force -ErrorAction SilentlyContinue }
        $script:dlDone = $false
        $script:dlError = ''
        $script:wc = New-Object System.Net.WebClient
        $script:wc.Headers.Add('User-Agent', 'RaidersPC-setup')
        $script:wc.add_DownloadFileCompleted({
            param($sender, $ev)
            if ($ev.Error) { $script:dlError = $ev.Error.Message }
            $script:dlDone = $true
        })
        try {
            $script:wc.DownloadFileAsync([Uri]($releaseUrl + '/' + $p.name), $script:curTmp)
        } catch {
            $script:phase = 'failed'
            $script:msg = 'Could not start the download: ' + $_.Exception.Message
            return
        }
        return
    }
    Start-Unpack
}

function Start-Unpack {
    if (-not (Test-Path -LiteralPath $python)) { $script:phase = 'failed'; $script:msg = 'python\python.exe is missing: unzip the whole raiders-pc-setup zip again.'; return }
    if (-not (Test-Path -LiteralPath $unpacker)) { $script:phase = 'failed'; $script:msg = 'zip_dump.py is missing: unzip the whole raiders-pc-setup zip again.'; return }
    try { Set-Content -LiteralPath $logFile -Value '' -Encoding UTF8 } catch { }
    try { Set-Content -LiteralPath $errFile -Value '' -Encoding UTF8 } catch { }
    $script:logPos = [long]0
    $script:logPending = ''
    $script:unpackPart = 0
    $script:unpackParts = $script:parts.Count
    $script:unpackFrac = 0.0
    $argList = @($unpacker, 'unpack', '--dst', $dumpDir, '--src')
    foreach ($p in $script:parts) { $argList += (Join-Path $partsDir $p.name) }
    $expected = Join-Path $here 'tools\data\expected-raiders.json'
    if (Test-Path -LiteralPath $expected) { $argList += @('--expected', $expected) }
    $quoted = @()
    foreach ($a in $argList) { $quoted += ('"' + $a + '"') }
    $p = Start-Process -FilePath $python -ArgumentList ($quoted -join ' ') -WindowStyle Hidden -PassThru -RedirectStandardOutput $logFile -RedirectStandardError $errFile
    try { $null = $p.Handle } catch { }
    $script:unpackProc = $p
    $script:phase = 'unpack'
}

function Start-Wizard {
    if (-not (Test-Path -LiteralPath $wizard)) { return }
    Start-Process -FilePath 'powershell.exe' -ArgumentList ('-NoProfile -ExecutionPolicy Bypass -STA -File "{0}"' -f $wizard)
}

function Tick-Download {
    if (-not $script:wc) { return }
    $p = $script:parts[$script:curIndex]
    $len = [double]0
    if (Test-Path -LiteralPath $script:curTmp) {
        try { $len = (Get-Item -LiteralPath $script:curTmp).Length } catch { $len = 0 }
    }
    $now = Get-Date
    $dt = ($now - $script:lastTime).TotalSeconds
    if ($dt -ge 0.4) {
        $inst = ($len - $script:lastBytes) / $dt
        if ($inst -lt 0) { $inst = 0 }
        if ($script:rate -le 0) { $script:rate = $inst } else { $script:rate = 0.7 * $script:rate + 0.3 * $inst }
        $script:lastBytes = $len
        $script:lastTime = $now
    }
    $totalDone = $script:bytesBefore + $len
    $pct = Get-WeightedPct
    $eta = ''
    if ($script:rate -gt 50000) {
        $sec = ($script:totalBytes - $totalDone) / $script:rate
        if ($sec -lt 60) { $eta = ' - less than a minute left' } else { $eta = (' - about {0} min left' -f [int][Math]::Round($sec / 60)) }
    }
    $bar.Value = [int][Math]::Max(0, [Math]::Min(600, [Math]::Round($pct * 10)))
    $stepLabel.Text = ('Downloading the game files: part {0} of {1}' -f ($script:curIndex + 1), $script:parts.Count)
    $pctLabel.Text = ('{0}%  -  {1:N1} of {2:N1} GB downloaded  -  {3:N1} MB/s{4}' -f [int][Math]::Round($pct), ($totalDone / 1GB), ($script:totalBytes / 1GB), ($script:rate / 1MB), $eta)
    if ($script:wc.IsBusy) { return }
    if (-not $script:dlDone) { return }   # the completion event is still on its way
    $want = 0.0
    if ($script:assetSize.ContainsKey($p.name)) { $want = [double]$script:assetSize[$p.name] }
    $got = [double]0
    if (Test-Path -LiteralPath $script:curTmp) { $got = (Get-Item -LiteralPath $script:curTmp).Length }
    $ok = ($script:dlError -eq '') -and ($got -gt 0) -and ($want -le 0 -or $got -eq [long]$want)
    if ($ok) {
        Move-Item -LiteralPath $script:curTmp -Destination $script:curFile -Force
        $script:bytesBefore += [double]$p.bytes
        $script:curIndex++
        $script:lastBytes = 0.0
        $script:lastTime = Get-Date
        $script:wc = $null
        Start-NextPart
    } else {
        $script:phase = 'failed'
        if ($script:dlError) {
            $script:msg = ('Download of {0} failed: {1} Press Retry: finished parts are kept.' -f $p.name, $script:dlError)
        } elseif ($want -gt 0 -and $got -ne [long]$want) {
            $script:msg = ('Download of {0} stopped early ({1:N0} MB of {2:N0} MB). Press Retry: finished parts are kept.' -f $p.name, ($got / 1MB), ($want / 1MB))
        } else {
            $script:msg = ('Download of {0} failed. Press Retry: finished parts are kept.' -f $p.name)
        }
        $script:wc = $null
    }
}

function Tick-Unpack {
    $r = Read-NewLogLines $logFile $script:logPos $script:logPending
    $script:logPos = $r.pos
    $script:logPending = $r.pending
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
    $pct = Get-WeightedPct
    $bar.Value = [int][Math]::Max(0, [Math]::Min(1000, [Math]::Round($pct * 10)))
    $stepLabel.Text = 'Unpacking the game files'
    $pctLabel.Text = ('{0}%  -  unpacking, a few minutes' -f [int][Math]::Round($pct))
    $proc = $script:unpackProc
    $exited = $true
    if ($proc) { try { $exited = $proc.HasExited } catch { $exited = $true } }
    if ($exited) {
        $code = 1
        if ($proc) { try { $code = [int]$proc.ExitCode } catch { $code = 1 } }
        $script:unpackProc = $null
        if ($code -eq 0 -and (Test-Path -LiteralPath (Join-Path $dumpDir 'romfs\Shader'))) {
            Save-Memo $dumpDir
            $script:phase = 'done'
        } else {
            $script:phase = 'failed'
            $script:msg = 'Unpacking stopped with an error. Press Retry, or Show log for the details.'
            try {
                $tail = (Get-Content -LiteralPath $errFile -Tail 4 -ErrorAction SilentlyContinue) -join ' '
                if ($tail) { $script:msg = $tail + ' ' + $script:msg }
            } catch { }
        }
    }
}

function Refresh-Ui {
    if ($script:phase -eq 'download') { Tick-Download }
    elseif ($script:phase -eq 'unpack') { Tick-Unpack }

    if ($script:phase -eq 'done') {
        $stepLabel.Text = 'Game files are ready'
        $bar.Value = 1000
        $pctLabel.Text = '100%'
        $detailLabel.ForeColor = [System.Drawing.Color]::DimGray
        $detailLabel.Text = ('The files are in {0}. Press Continue: the setup window opens and builds the game (about 15-25 minutes).' -f $dumpDir)
        $btnMain.Text = 'Continue to setup'
        $btnMain.Enabled = $true
    } elseif ($script:phase -eq 'failed') {
        $stepLabel.Text = 'Stopped with an error'
        $detailLabel.ForeColor = [System.Drawing.Color]::FromArgb(170, 30, 30)
        $detailLabel.Text = $script:msg
        $btnMain.Text = 'Retry'
        $btnMain.Enabled = $true
    } elseif ($script:phase -eq 'idle') {
        $btnMain.Text = 'Download (13 GB)'
        $btnMain.Enabled = $true
    } else {
        $btnMain.Text = 'Working...'
        $btnMain.Enabled = $false
    }
}

function Start-Or-Continue {
    if ($script:phase -eq 'done') {
        Start-Wizard
        $form.Close()
        return
    }
    if ($script:phase -eq 'failed') {
        $script:phase = 'idle'
        $script:msg = ''
        # resume: finished parts are kept; a failed unpack restarts from the parts
        if ((Test-Path -LiteralPath (Join-Path $dumpDir 'romfs\Shader')) -and (Test-Path -LiteralPath (Join-Path $dumpDir 'exefs\main.npdm'))) {
            Start-Unpack
            return
        }
    }
    Start-Download
}

$btnMain.Add_Click({ try { Start-Or-Continue } catch { $script:phase = 'failed'; $script:msg = 'Unexpected error: ' + $_.Exception.Message } })
$btnLog.Add_Click({
    if (Test-Path -LiteralPath $logFile) { Start-Process -FilePath 'notepad.exe' -ArgumentList ('"' + $logFile + '"') }
    elseif (Test-Path -LiteralPath $errFile) { Start-Process -FilePath 'notepad.exe' -ArgumentList ('"' + $errFile + '"') }
    else { [void][System.Windows.Forms.MessageBox]::Show($form, 'No log yet.', 'Splatoon Raiders PC - game files') }
})
$btnFolder.Add_Click({ Start-Process -FilePath 'explorer.exe' -ArgumentList ('"' + $here + '"') })

$form.Add_FormClosing({
    param($sender, $e)
    if ($script:phase -eq 'download' -or $script:phase -eq 'unpack') {
        $ans = [System.Windows.Forms.MessageBox]::Show($form, "The game files are still coming in.`r`n`r`nClosing now stops the download; Get-Dump.bat starts again where it got to. Close anyway?", 'Splatoon Raiders PC - game files', [System.Windows.Forms.MessageBoxButtons]::OKCancel)
        if ($ans -ne [System.Windows.Forms.DialogResult]::OK) { $e.Cancel = $true }
    }
})

$timer = New-Object System.Windows.Forms.Timer
$timer.Interval = 400
$timer.Add_Tick({ try { Refresh-Ui } catch { } })

$form.Add_Shown({
    try {
        $timer.Start()
        $whereLabel.Text = ("Saving to: {0}`r`nFolder: {1}" -f $dumpDir, $here)
        if ((Test-Path -LiteralPath (Join-Path $dumpDir 'romfs\Shader')) -and (Test-Path -LiteralPath (Join-Path $dumpDir 'exefs\main.npdm'))) {
            Save-Memo $dumpDir
            $script:phase = 'done'
        }
        Refresh-Ui
    } catch {
        [void][System.Windows.Forms.MessageBox]::Show($form, 'Window error: ' + $_.Exception.Message, 'Splatoon Raiders PC - game files')
    }
})

[void]$form.ShowDialog()
