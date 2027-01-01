<#
  Splatoon Raiders PC setup window: the double-click front end for Setup-Raiders-PC.ps1.

  Setup.bat starts this script. It asks for the dump folder the first time and remembers the choice
  (%LOCALAPPDATA%\RaidersPC\dump.txt), runs the bundled Setup-Raiders-PC.ps1 in a hidden window with
  its output in setup-log.txt beside this script, and shows which step the installer is on, a
  progress bar with a percentage and a rough count of the minutes left. When the build is done the
  Play button starts RaidersPC\Play.bat. If the installer fails, the error is shown in plain words
  and the Retry button continues where it stopped (the installer resumes).

  The installer prints one JSON progress event per line (installer/events.py); this window reads
  those, the step names from installer/text/en.json, and Ninja's "[n/m]" lines in
  temp\logs\compile.log for the real share of the long compile step. The other steps have no
  counters, so their share is an estimate by time. Closing the window while the build runs leaves
  the build running; Setup.bat or Play.bat picks it up again.
#>
param([string]$Dump = '')

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
[System.Windows.Forms.Application]::EnableVisualStyles()

$here = $PSScriptRoot
$ps1 = Join-Path $here 'Setup-Raiders-PC.ps1'
$dest = Join-Path $here 'RaidersPC'
$exe = Join-Path $dest 'spr-recomp.exe'
$logFile = Join-Path $here 'setup-log.txt'
$errFile = Join-Path $here 'setup-err.txt'
$stateDir = Join-Path $env:LOCALAPPDATA 'RaidersPC'
$dumpMemo = Join-Path $stateDir 'dump.txt'
$runMemo = Join-Path $stateDir 'run.txt'
[void][System.IO.Directory]::CreateDirectory($stateDir)

# Hide the console Setup.bat started with, once the script is running: the window below is the face of setup.
try {
    Add-Type -Namespace SprWizard -Name Native -MemberDefinition '[DllImport("kernel32.dll")] public static extern IntPtr GetConsoleWindow(); [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);' -ErrorAction SilentlyContinue
    $h = [SprWizard.Native]::GetConsoleWindow()
    if ($h -ne [IntPtr]::Zero) { [void][SprWizard.Native]::ShowWindow($h, 0) }
} catch { }

# Seconds each installer step is expected to take (CI on 4 jobs, a 6-core desktop), the weights of
# the progress bar and of the estimate before a step reports anything. The compile step uses Ninja's
# own object counts instead once they appear.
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

$script:proc = $null
$script:attachPid = 0
$script:logPath = $logFile
$script:logPos = [long]0
$script:logPending = ''
$script:steps = @()
$script:stepDone = @{}
$script:stepStart = @{}
$script:phaseFrac = @{}
$script:curStep = ''
$script:curPhase = ''
$script:phaseUi = 'idle'
$script:running = $false
$script:endResult = ''
$script:lastError = ''
$script:memoDump = ''

function Get-SavedDump {
    if ($Dump) { return $Dump }
    if (Test-Path -LiteralPath $dumpMemo) {
        $s = (Get-Content -Raw -LiteralPath $dumpMemo).Trim()
        if ($s) { return $s }
    }
    return ''
}
function Save-Dump([string]$path) {
    Set-Content -LiteralPath $dumpMemo -Value $path -Encoding UTF8
}

# ---------------------------------------------------------------- the window
$form = New-Object System.Windows.Forms.Form
$form.Text = 'Splatoon Raiders PC setup'
$form.ClientSize = New-Object System.Drawing.Size(640, 404)
$form.StartPosition = 'CenterScreen'
$form.FormBorderStyle = 'FixedDialog'
$form.MaximizeBox = $false
$form.BackColor = [System.Drawing.Color]::FromArgb(250, 250, 250)
$form.Font = New-Object System.Drawing.Font('Segoe UI', 10)

$head = New-Object System.Windows.Forms.Label
$head.Text = 'Splatoon Raiders PC - setup'
$head.Font = New-Object System.Drawing.Font('Segoe UI', 16, [System.Drawing.FontStyle]::Bold)
$head.Location = New-Object System.Drawing.Point(24, 18)
$head.Size = New-Object System.Drawing.Size(592, 34)
$form.Controls.Add($head)

$stepLabel = New-Object System.Windows.Forms.Label
$stepLabel.Text = 'Starting...'
$stepLabel.Font = New-Object System.Drawing.Font('Segoe UI', 11, [System.Drawing.FontStyle]::Bold)
$stepLabel.Location = New-Object System.Drawing.Point(24, 64)
$stepLabel.Size = New-Object System.Drawing.Size(592, 30)
$form.Controls.Add($stepLabel)

$bar = New-Object System.Windows.Forms.ProgressBar
$bar.Location = New-Object System.Drawing.Point(24, 102)
$bar.Size = New-Object System.Drawing.Size(592, 26)
$bar.Minimum = 0
$bar.Maximum = 1000
$bar.Style = 'Continuous'
$form.Controls.Add($bar)

$pctLabel = New-Object System.Windows.Forms.Label
$pctLabel.Text = '0%'
$pctLabel.Font = New-Object System.Drawing.Font('Segoe UI', 10)
$pctLabel.Location = New-Object System.Drawing.Point(24, 134)
$pctLabel.Size = New-Object System.Drawing.Size(592, 24)
$form.Controls.Add($pctLabel)

$detailLabel = New-Object System.Windows.Forms.Label
$detailLabel.Text = ''
$detailLabel.Font = New-Object System.Drawing.Font('Segoe UI', 9)
$detailLabel.ForeColor = [System.Drawing.Color]::DimGray
$detailLabel.Location = New-Object System.Drawing.Point(24, 162)
$detailLabel.Size = New-Object System.Drawing.Size(592, 58)
$form.Controls.Add($detailLabel)

$whereLabel = New-Object System.Windows.Forms.Label
$whereLabel.Text = ''
$whereLabel.Font = New-Object System.Drawing.Font('Segoe UI', 8.5)
$whereLabel.ForeColor = [System.Drawing.Color]::Gray
$whereLabel.Location = New-Object System.Drawing.Point(24, 226)
$whereLabel.Size = New-Object System.Drawing.Size(592, 44)
$form.Controls.Add($whereLabel)

$tipLabel = New-Object System.Windows.Forms.Label
$tipLabel.Text = 'The first build takes about 20-30 minutes. You can close this window; the build keeps going.'
$tipLabel.Font = New-Object System.Drawing.Font('Segoe UI', 8.5)
$tipLabel.ForeColor = [System.Drawing.Color]::Gray
$tipLabel.Location = New-Object System.Drawing.Point(24, 286)
$tipLabel.Size = New-Object System.Drawing.Size(592, 36)
$form.Controls.Add($tipLabel)

$btnMain = New-Object System.Windows.Forms.Button
$btnMain.Text = 'Start setup'
$btnMain.Font = New-Object System.Drawing.Font('Segoe UI', 12, [System.Drawing.FontStyle]::Bold)
$btnMain.Location = New-Object System.Drawing.Point(448, 344)
$btnMain.Size = New-Object System.Drawing.Size(168, 44)
$btnMain.Enabled = $false
$form.Controls.Add($btnMain)

$btnDump = New-Object System.Windows.Forms.Button
$btnDump.Text = 'Choose dump...'
$btnDump.Location = New-Object System.Drawing.Point(24, 348)
$btnDump.Size = New-Object System.Drawing.Size(150, 36)
$form.Controls.Add($btnDump)

$btnLog = New-Object System.Windows.Forms.Button
$btnLog.Text = 'Show log'
$btnLog.Location = New-Object System.Drawing.Point(184, 348)
$btnLog.Size = New-Object System.Drawing.Size(104, 36)
$form.Controls.Add($btnLog)

$btnFolder = New-Object System.Windows.Forms.Button
$btnFolder.Text = 'Open folder'
$btnFolder.Location = New-Object System.Drawing.Point(298, 348)
$btnFolder.Size = New-Object System.Drawing.Size(114, 36)
$form.Controls.Add($btnFolder)

# ---------------------------------------------------------------- reading the log
function Read-NewLogLines {
    if (-not (Test-Path -LiteralPath $script:logPath)) { return @() }
    $lines = @()
    try {
        $fs = [System.IO.File]::Open($script:logPath, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, [System.IO.FileShare]::ReadWrite)
        try {
            if ($fs.Length -lt $script:logPos) { $script:logPos = 0; $script:logPending = '' }
            if ($fs.Length -gt $script:logPos) {
                [void]$fs.Seek($script:logPos, [System.IO.SeekOrigin]::Begin)
                $count = [int][Math]::Min([long]1048576, $fs.Length - $script:logPos)
                $buf = New-Object byte[] $count
                $read = $fs.Read($buf, 0, $count)
                if ($read -gt 0) {
                    $script:logPos += $read
                    $text = $script:logPending + [System.Text.Encoding]::UTF8.GetString($buf, 0, $read)
                    $parts = $text -split "`n"
                    $script:logPending = [string]$parts[$parts.Length - 1]
                    for ($i = 0; $i -lt $parts.Length - 1; $i++) { $lines += ([string]$parts[$i]).TrimEnd("`r") }
                }
            }
        } finally { $fs.Dispose() }
    } catch { }
    return $lines
}

function Handle-Line([string]$line) {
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
    elseif ($line -match 'Shaders|shader') { if ($script:curStep -eq '') { $script:curStep = 'dkb_shaders' } }
}

# Ninja's last "[n/m]" line of the compile log: the real share of the compile step.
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
        $f = [double]$n / [double]$tot
        return @{ n = $n; total = $tot; frac = $f }
    } catch { return $null }
}

function Get-Weight([string]$s) {
    if ($expected.ContainsKey($s)) { return [double]$expected[$s] }
    return 60.0
}

function Current-Frac {
    $s = $script:curStep
    if (-not $s -or $s -eq 'prompts') { return 1.0 }
    if ($s -eq 'compile') {
        $c = Get-NinjaCounts
        if ($c) { return [double]$c.frac }
    }
    if ($script:phaseFrac.ContainsKey($s)) { return [double]$script:phaseFrac[$s] }
    if ($script:stepStart.ContainsKey($s)) {
        $el = ((Get-Date) - $script:stepStart[$s]).TotalSeconds
        if ($el -gt 0) {
            $f = $el / (Get-Weight $s)
            if ($f -gt 0.95) { $f = 0.95 }
            return $f
        }
    }
    return 0.0
}

function Minutes-Text([double]$sec) {
    if ($sec -lt 50) { return 'less than a minute' }
    $m = [int][Math]::Round($sec / 60.0)
    if ($m -lt 2) { return 'about 1 minute' }
    return ('about {0} minutes' -f $m)
}

function Refresh-Ui {
    $lines = Read-NewLogLines
    foreach ($l in $lines) { Handle-Line $l }

    if ($script:running) {
        $exited = $true
        if ($script:proc) {
            try { $exited = $script:proc.HasExited } catch { $exited = $true }
        } elseif ($script:attachPid -gt 0) {
            $exited = -not (Get-Process -Id $script:attachPid -ErrorAction SilentlyContinue)
        }
        if ($exited) {
            $lines = Read-NewLogLines
            foreach ($l in $lines) { Handle-Line $l }
            $code = 0
            if ($script:proc) {
                try { $code = [int]$script:proc.ExitCode } catch { $code = 0 }
            }
            $script:running = $false
            $script:proc = $null
            $script:attachPid = 0
            Remove-Item -LiteralPath $runMemo -ErrorAction SilentlyContinue
            if ((Test-Path -LiteralPath $exe) -and ($code -eq 0 -or $script:endResult -eq 'ok')) {
                $script:phaseUi = 'done'
            } else {
                $script:phaseUi = 'failed'
            }
        }
    }

    if ($script:phaseUi -eq 'done') {
        $stepLabel.Text = 'Ready - the game is built'
        $bar.Value = 1000
        $pctLabel.Text = '100%'
        $detailLabel.ForeColor = [System.Drawing.Color]::DimGray
        $detailLabel.Text = 'Start it with the Play button. In the game''s own Options set Motion Controls to Off (that is what lets the mouse aim up and down). F1 opens the PC menu.'
        $btnMain.Text = 'Play'
        $btnMain.Enabled = $true
        $btnDump.Enabled = $true
        $tipLabel.Text = 'Play starts RaidersPC\Play.bat. The log of a game run is RaidersPC\logs\spr.log.'
        return
    }
    if ($script:phaseUi -eq 'failed') {
        $stepLabel.Text = 'Setup stopped with an error'
        $detailLabel.ForeColor = [System.Drawing.Color]::FromArgb(170, 30, 30)
        $msg = 'Something went wrong. Press Retry to carry on from where it stopped, or Show log for the details.'
        if ($script:lastError) { $msg = $script:lastError + "`r`n" + $msg }
        $detailLabel.Text = $msg
        $btnMain.Text = 'Retry'
        $btnMain.Enabled = $true
        $btnDump.Enabled = $true
        return
    }
    if ($script:phaseUi -eq 'idle') {
        $stepLabel.Text = 'Choose your Splatoon Raiders dump folder to begin'
        $btnMain.Text = 'Start setup'
        $btnMain.Enabled = ($script:memoDump -ne '')
        $btnDump.Enabled = $true
        return
    }

    # running: the numbers
    $total = 0.0
    foreach ($s in $script:steps) { $total += Get-Weight $s }
    if ($total -le 0) {
        $stepLabel.Text = 'Starting...'
        $pctLabel.Text = 'looking at the dump...'
        $bar.Value = 5
        $btnMain.Text = 'Building...'
        $btnMain.Enabled = $false
        $btnDump.Enabled = $false
        return
    }
    $curFrac = Current-Frac
    $curW = 0.0
    $doneW = 0.0
    $idx = 0
    $curIdx = 0
    for ($i = 0; $i -lt $script:steps.Count; $i++) {
        $s = [string]$script:steps[$i]
        if ($script:stepDone.ContainsKey($s)) { $doneW += Get-Weight $s }
        elseif ($s -eq $script:curStep) { $curW = Get-Weight $s; $curIdx = $i + 1 }
    }
    $pct = 100.0 * ($doneW + $curW * $curFrac) / $total
    if ($pct -gt 99.5) { $pct = 99.5 }
    if ($pct -lt 0) { $pct = 0 }

    $remain = 0.0
    for ($i = 0; $i -lt $script:steps.Count; $i++) {
        $s = [string]$script:steps[$i]
        if ($script:stepDone.ContainsKey($s)) { continue }
        if ($s -eq $script:curStep) {
            $el = 0.0
            if ($script:stepStart.ContainsKey($s)) { $el = ((Get-Date) - $script:stepStart[$s]).TotalSeconds }
            if ($curFrac -gt 0.03 -and $el -gt 15) { $remain += $el * (1.0 - $curFrac) / $curFrac }
            else { $remain += (1.0 - $curFrac) * (Get-Weight $s) }
        } else {
            $remain += Get-Weight $s
        }
    }

    $bar.Value = [int][Math]::Max(0, [Math]::Min(1000, [Math]::Round($pct * 10)))
    $pctLabel.Text = ('{0}%  -  {1} left' -f [int][Math]::Round($pct), (Minutes-Text $remain))

    $stepName = ''
    if ($script:curStep -and $script:curStep -ne 'prompts') { $stepName = T ('step.' + $script:curStep) }
    if ($script:curStep -eq 'prompts') { $stepName = 'Finishing: the PC settings and keyboard prompts' }
    if (-not $stepName) { $stepName = 'Working...' }
    if ($script:steps.Count -gt 0 -and $curIdx -gt 0) { $stepLabel.Text = ('{0}  ({1} of {2})' -f $stepName, $curIdx, $script:steps.Count) }
    else { $stepLabel.Text = $stepName }

    $detail = ''
    if ($script:curStep -eq 'compile') {
        $c = Get-NinjaCounts
        if ($c) { $detail = ('Compiling: {0} of {1} objects done.' -f $c.n, $c.total) }
        else { $detail = 'Compiling the game code: this is the long step (usually 10-25 minutes).' }
    } elseif ($script:curStep -and $script:curPhase) {
        $ph = T ('phase.' + $script:curStep + '.' + $script:curPhase)
        if ($ph -ne ('phase.' + $script:curStep + '.' + $script:curPhase)) { $detail = $ph + '.' }
    }
    if ($script:curStep -eq 'dkb_shaders') { $detail = 'Translating the game''s shaders once; takes a few minutes.' }
    $detailLabel.ForeColor = [System.Drawing.Color]::DimGray
    $detailLabel.Text = $detail

    $btnMain.Text = 'Building...'
    $btnMain.Enabled = $false
    $btnDump.Enabled = $false
}

# ---------------------------------------------------------------- starting and attaching
function Start-Setup([string]$dumpPath) {
    if (-not $dumpPath) { return }
    if (-not (Test-Path -LiteralPath $dumpPath)) {
        [void][System.Windows.Forms.MessageBox]::Show($form, "That folder or file no longer exists:`r`n$dumpPath", 'Splatoon Raiders PC setup')
        return
    }
    if (-not (Test-Path -LiteralPath $ps1)) {
        [void][System.Windows.Forms.MessageBox]::Show($form, "Setup-Raiders-PC.ps1 is missing next to Setup.bat. Unzip the whole zip again.", 'Splatoon Raiders PC setup')
        return
    }
    Save-Dump $dumpPath
    $script:memoDump = $dumpPath
    $script:steps = @(); $script:stepDone = @{}; $script:stepStart = @{}; $script:phaseFrac = @{}
    $script:curStep = ''; $script:curPhase = ''; $script:endResult = ''; $script:lastError = ''
    $script:logPos = [long]0; $script:logPending = ''
    $script:logPath = $logFile
    try { Set-Content -LiteralPath $logFile -Value '' -Encoding UTF8 } catch { }
    try { Set-Content -LiteralPath $errFile -Value '' -Encoding UTF8 } catch { }
    $jobs = [Math]::Max(2, [Math]::Min(12, [Environment]::ProcessorCount - 2))
    $argLine = '-NoProfile -ExecutionPolicy Bypass -File "{0}" -Dump "{1}" -Jobs {2}' -f $ps1, $dumpPath, $jobs
    try {
        $p = Start-Process -FilePath 'powershell.exe' -ArgumentList $argLine -WindowStyle Hidden -PassThru -RedirectStandardOutput $logFile -RedirectStandardError $errFile
    } catch {
        $script:phaseUi = 'failed'
        $script:lastError = 'Could not start the setup process: ' + $_.Exception.Message
        return
    }
    $script:proc = $p
    $script:attachPid = 0
    $script:running = $true
    $script:phaseUi = 'running'
    try { $null = $p.Handle } catch { }   # cache the handle so ExitCode stays readable after it exits
    Set-Content -LiteralPath $runMemo -Value ("{0}`n{1}`n{2}" -f $p.Id, $logFile, $dumpPath) -Encoding UTF8
    $whereLabel.Text = ("Dump: {0}`r`nInto: {1}" -f $dumpPath, $dest)
}

function Attach-Running {
    if (-not (Test-Path -LiteralPath $runMemo)) { return $false }
    try {
        $rows = Get-Content -LiteralPath $runMemo
        if (-not $rows -or $rows.Count -lt 2) { return $false }
        $procId = [int]$rows[0]
        $p = Get-Process -Id $procId -ErrorAction SilentlyContinue
        if (-not $p) { return $false }
        $script:attachPid = $procId
        $script:proc = $null
        $script:logPath = [string]$rows[1]
        $script:logPos = [long]0
        $script:logPending = ''
        $script:running = $true
        $script:phaseUi = 'running'
        if ($rows.Count -ge 3) { $whereLabel.Text = ("Dump: {0}`r`nInto: {1}" -f [string]$rows[2], $dest) }
        return $true
    } catch { return $false }
}

function Pick-Folder {
    $dlg = New-Object System.Windows.Forms.FolderBrowserDialog
    $dlg.Description = 'Pick your Splatoon Raiders dump folder: the one that holds "base" and "updates" (or "exefs" and "romfs")'
    $dlg.ShowNewFolderButton = $false
    if ($script:memoDump -and (Test-Path -LiteralPath $script:memoDump) -and (Test-Path -LiteralPath $script:memoDump -PathType Container)) {
        $dlg.SelectedPath = $script:memoDump
    }
    if ($dlg.ShowDialog($form) -eq [System.Windows.Forms.DialogResult]::OK) { return $dlg.SelectedPath }
    return ''
}
function Pick-Nup {
    $dlg = New-Object System.Windows.Forms.OpenFileDialog
    $dlg.Title = 'Pick your Splatoon Raiders .nup file'
    $dlg.Filter = 'Splatoon Raiders .nup (*.nup)|*.nup|All files (*.*)|*.*'
    if ($dlg.ShowDialog($form) -eq [System.Windows.Forms.DialogResult]::OK) { return $dlg.FileName }
    return ''
}

function Choose-Dump {
    $r = [System.Windows.Forms.MessageBox]::Show($form, "Where is your dumped Splatoon Raiders?`r`n`r`nYes: a folder (it holds base and updates, or exefs and romfs)`r`nNo: a .nup file", 'Choose your dump', [System.Windows.Forms.MessageBoxButtons]::YesNoCancel)
    if ($r -eq [System.Windows.Forms.DialogResult]::Yes) { return Pick-Folder }
    if ($r -eq [System.Windows.Forms.DialogResult]::No) { return Pick-Nup }
    return ''
}

# ---------------------------------------------------------------- button handlers
$btnDump.Add_Click({
    $p = Choose-Dump
    if (-not $p) { return }
    $script:memoDump = $p
    Save-Dump $p
    $whereLabel.Text = ("Dump: {0}`r`nInto: {1}" -f $p, $dest)
    if (-not $script:running) {
        if ($script:phaseUi -eq 'done') {
            $ans = [System.Windows.Forms.MessageBox]::Show($form, 'The game is already built. Build it again (it resumes quickly if nothing changed)?', 'Splatoon Raiders PC setup', [System.Windows.Forms.MessageBoxButtons]::YesNo)
            if ($ans -ne [System.Windows.Forms.DialogResult]::Yes) { return }
        }
        Start-Setup $p
    }
})
$btnMain.Add_Click({
    if ($script:phaseUi -eq 'done') {
        $play = Join-Path $dest 'Play.bat'
        if (Test-Path -LiteralPath $play) {
            Start-Process -FilePath $play -WorkingDirectory $dest
        } else {
            $exePath = Join-Path $dest 'spr-recomp.exe'
            Start-Process -FilePath $exePath -WorkingDirectory $dest
        }
        return
    }
    if (-not $script:running) {
        $p = $script:memoDump
        if (-not $p) { $p = Choose-Dump }
        if ($p) { Start-Setup $p }
    }
})
$btnLog.Add_Click({
    $p = $script:logPath
    if (Test-Path -LiteralPath $p) { Start-Process -FilePath 'notepad.exe' -ArgumentList ('"' + $p + '"') }
    elseif (Test-Path -LiteralPath $logFile) { Start-Process -FilePath 'notepad.exe' -ArgumentList ('"' + $logFile + '"') }
    else { [void][System.Windows.Forms.MessageBox]::Show($form, 'No log yet.', 'Splatoon Raiders PC setup') }
})
$btnFolder.Add_Click({
    Start-Process -FilePath 'explorer.exe' -ArgumentList ('"' + $here + '"')
})

$form.Add_FormClosing({
    param($sender, $e)
    if ($script:running) {
        $ans = [System.Windows.Forms.MessageBox]::Show($form, "Setup is still running.`r`n`r`nClosing this window does not stop it: the build keeps going in the background, and Setup.bat or RaidersPC\Play.bat picks it up again.", 'Splatoon Raiders PC setup', [System.Windows.Forms.MessageBoxButtons]::OKCancel)
        if ($ans -ne [System.Windows.Forms.DialogResult]::OK) { $e.Cancel = $true }
    }
})

$timer = New-Object System.Windows.Forms.Timer
$timer.Interval = 500
$timer.Add_Tick({
    try { Refresh-Ui } catch { }
})

$form.Add_Shown({
    try {
        $script:memoDump = Get-SavedDump
        if ($script:memoDump) { $whereLabel.Text = ("Dump: {0}`r`nInto: {1}" -f $script:memoDump, $dest) }
        $timer.Start()
        if (Test-Path -LiteralPath $exe) {
            $script:phaseUi = 'done'
            Refresh-Ui
            return
        }
        if (Attach-Running) { Refresh-Ui; return }
        if (-not $script:memoDump) {
            $p = Choose-Dump
            if ($p) { $script:memoDump = $p; Save-Dump $p }
        }
        if ($script:memoDump) {
            Start-Setup $script:memoDump
        } else {
            $script:phaseUi = 'idle'
            Refresh-Ui
        }
        Refresh-Ui
    } catch {
        [void][System.Windows.Forms.MessageBox]::Show($form, 'Setup window error: ' + $_.Exception.Message, 'Splatoon Raiders PC setup')
    }
})

[void]$form.ShowDialog()
