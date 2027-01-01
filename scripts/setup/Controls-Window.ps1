<#
  Splatoon Raiders PC - Controls & devices window.

  Opened by the "Controls & devices..." button of Setup-Wizard.ps1. Lets the player pick what they
  play with (keyboard + mouse, Xbox pad, PlayStation pad, Switch pad), turn controller motion /
  Switch 2 Bluetooth on or off, see every Switch button and stick direction with its controller
  button and keyboard key, and change any of them (click "Change key" and press the new key; pick
  the controller button from the list). Changes are saved to RaidersPC\spr.ini as the same
  pad_layout / motion / switch2 / bind_<BUTTON> lines the F1 menu writes; before the first build
  they wait in %LOCALAPPDATA%\RaidersPC\pending.ini and Setup-Wizard.ps1 applies them once spr.ini
  exists.
#>
param()
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
[System.Windows.Forms.Application]::EnableVisualStyles()

$here = $PSScriptRoot
$dest = Join-Path $here 'RaidersPC'
$ini = Join-Path $dest 'spr.ini'
$stateDir = Join-Path $env:LOCALAPPDATA 'RaidersPC'
$pending = Join-Path $stateDir 'pending.ini'
[void][System.IO.Directory]::CreateDirectory($stateDir)

try {
    Add-Type -Namespace SprControls -Name Native -MemberDefinition '[DllImport("kernel32.dll")] public static extern IntPtr GetConsoleWindow(); [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);' -ErrorAction SilentlyContinue
    $h = [SprControls.Native]::GetConsoleWindow()
    if ($h -ne [IntPtr]::Zero) { [void][SprControls.Native]::ShowWindow($h, 0) }
} catch { }

$navy = [System.Drawing.Color]::FromArgb(24, 32, 54)
$green = [System.Drawing.Color]::FromArgb(30, 150, 78)
$ink = [System.Drawing.Color]::FromArgb(40, 40, 46)
$dim = [System.Drawing.Color]::FromArgb(120, 122, 130)
$blue = [System.Drawing.Color]::FromArgb(40, 110, 220)
$cardBg = [System.Drawing.Color]::White
$btnBg = [System.Drawing.Color]::FromArgb(232, 235, 242)

# ---------------------------------------------------------------- settings files
function Read-Map([string]$path) {
    $m = @{}
    if (Test-Path -LiteralPath $path) {
        foreach ($l in @(Get-Content -LiteralPath $path)) {
            if ($l -match '^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.*?)\s*$') { $m[$Matches[1].ToLower()] = $Matches[2] }
        }
    }
    return $m
}
function Get-Setting([string]$key, [string]$def) {
    $v = $null
    if (Test-Path -LiteralPath $pending) { $pm = Read-Map $pending; if ($pm.ContainsKey($key.ToLower())) { $v = [string]$pm[$key.ToLower()] } }
    if ($null -eq $v) { $im = Read-Map $ini; if ($im.ContainsKey($key.ToLower())) { $v = [string]$im[$key.ToLower()] } }
    if ($null -eq $v -or $v -eq '') { return $def }
    return $v
}
function Write-Lines([string]$path, [string[]]$lines) {
    [System.IO.File]::WriteAllLines($path, $lines, (New-Object System.Text.UTF8Encoding($false)))
}
function Set-IniKey([string]$path, [string]$key, [string]$value) {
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
    Write-Lines $path $out
}
function Set-GameSetting([string]$key, [string]$value) {
    if (Test-Path -LiteralPath $ini) { Set-IniKey $ini $key $value }
    else { Set-IniKey $pending $key $value }
}

# ---------------------------------------------------------------- the control table
# defaults: the same bindings the runtime uses (docs/CONTROLS-PC.md)
$spec = @(
    @('A', 'A', 'east', @('e'), $true),
    @('B', 'B', 'south', @('space'), $true),
    @('X', 'X', 'north', @('lshift'), $true),
    @('Y', 'Y', 'west', @('f'), $true),
    @('ZL', 'ZL (left trigger)', 'zl', @('mouse_r', 'z'), $true),
    @('ZR', 'ZR (right trigger / fire)', 'zr', @('mouse_l', 'x'), $true),
    @('L', 'L (left shoulder)', 'l', @('q'), $true),
    @('R', 'R (right shoulder)', 'r', @('r'), $true),
    @('PLUS', '+ (Plus / pause)', 'start', @('tab'), $true),
    @('MINUS', '- (Minus)', 'back', @('m'), $true),
    @('UP', 'D-pad up', 'dpad_up', @('2'), $true),
    @('DOWN', 'D-pad down', 'dpad_down', @('4'), $true),
    @('LEFT', 'D-pad left', 'dpad_left', @('1'), $true),
    @('RIGHT', 'D-pad right', 'dpad_right', @('3'), $true),
    @('LCLICK', 'Left stick click (L3)', 'lstick', @('lctrl'), $true),
    @('RCLICK', 'Right stick click (R3)', 'rstick', @('c'), $true),
    @('LSTICK_UP', 'Left stick up (move)', '', @('w'), $false),
    @('LSTICK_DOWN', 'Left stick down (move)', '', @('s'), $false),
    @('LSTICK_LEFT', 'Left stick left (move)', '', @('a'), $false),
    @('LSTICK_RIGHT', 'Left stick right (move)', '', @('d'), $false),
    @('RSTICK_UP', 'Right stick up (camera)', '', @('up'), $false),
    @('RSTICK_DOWN', 'Right stick down (camera)', '', @('down'), $false),
    @('RSTICK_LEFT', 'Right stick left (camera)', '', @('left'), $false),
    @('RSTICK_RIGHT', 'Right stick right (camera)', '', @('right'), $false)
)
$padChoices = @(
    @('', '(no controller button)'),
    @('south', 'South - Xbox A / PS cross'),
    @('east', 'East - Xbox B / PS circle'),
    @('west', 'West - Xbox X / PS square'),
    @('north', 'North - Xbox Y / PS triangle'),
    @('l', 'L shoulder'),
    @('r', 'R shoulder'),
    @('zl', 'ZL trigger'),
    @('zr', 'ZR trigger'),
    @('start', 'Start / Options'),
    @('back', 'Back / Share'),
    @('lstick', 'Left stick click'),
    @('rstick', 'Right stick click'),
    @('dpad_left', 'D-pad left'),
    @('dpad_up', 'D-pad up'),
    @('dpad_right', 'D-pad right'),
    @('dpad_down', 'D-pad down'),
    @('lpaddle1', 'Left paddle 1'),
    @('rpaddle1', 'Right paddle 1'),
    @('lpaddle2', 'Left paddle 2'),
    @('rpaddle2', 'Right paddle 2')
)

$script:model = @()
function Load-Model {
    $script:model = @()
    foreach ($s in $spec) {
        $id = [string]$s[0]; $label = [string]$s[1]; $padDef = [string]$s[2]; $keysDef = @($s[3]); $canpad = [bool]$s[4]
        $pad = $padDef
        $keys = @($keysDef)
        $line = Get-Setting ('bind_' + $id) ''
        if ($line -ne '') {
            if ($line -match '^\s*none\s*$') {
                $pad = ''
                $keys = @()
            } else {
                if ($canpad) { $pad = '' }
                $keys = @()
                foreach ($tok in ($line -split ',')) {
                    $t = $tok.Trim()
                    if ($t.StartsWith('pad:')) {
                        $n = $t.Substring(4).Trim()
                        if ($canpad) { if ($n -eq 'default') { $pad = $padDef } else { $pad = $n } }
                    } elseif ($t.StartsWith('key:')) {
                        $n = $t.Substring(4).Trim()
                        if ($n -eq 'default') { $keys = @($keysDef) } elseif ($n -ne '') { $keys += $n }
                    }
                }
            }
        }
        $script:model += @{ id = $id; label = $label; pad = $pad; keys = $keys; canpad = $canpad }
    }
}
Load-Model

function Bind-Line($m) {
    $parts = @()
    if ($m.canpad -and $m.pad) { $parts += ('pad:' + $m.pad) }
    foreach ($k in $m.keys) { if ($k) { $parts += ('key:' + $k) } }
    if ($parts.Count -eq 0) { return 'none' }
    return ($parts -join ', ')
}
function Save-Row($m) {
    Set-GameSetting ('bind_' + $m.id) (Bind-Line $m)
}

# ---------------------------------------------------------------- key capture
function KeyNameOf($e) {
    $s = [string]$e.KeyCode
    switch -CaseSensitive ($s) {
        'Space' { return 'space' }
        'Tab' { return 'tab' }
        'Return' { return 'enter' }
        'Back' { return 'backspace' }
        'Capital' { return 'capslock' }
        'Insert' { return 'insert' }
        'Delete' { return 'delete' }
        'Home' { return 'home' }
        'End' { return 'end' }
        'PageUp' { return 'pageup' }
        'PageDown' { return 'pagedown' }
        'Up' { return 'up' }
        'Down' { return 'down' }
        'Left' { return 'left' }
        'Right' { return 'right' }
        'OemMinus' { return 'minus' }
        'Oemplus' { return 'equals' }
        'OemOpenBrackets' { return 'lbracket' }
        'OemCloseBrackets' { return 'rbracket' }
        'OemSemicolon' { return 'semicolon' }
        'OemQuotes' { return 'apostrophe' }
        'Oemcomma' { return 'comma' }
        'OemPeriod' { return 'period' }
        'OemQuestion' { return 'slash' }
        'OemPipe' { return 'backslash' }
        'Oemtilde' { return 'grave' }
        'Add' { return 'num_add' }
        'Subtract' { return 'num_sub' }
        'Multiply' { return 'num_mul' }
        'Divide' { return 'num_div' }
        'Decimal' { return 'num_decimal' }
        'F2' { return 'f2' }
        'F3' { return 'f3' }
        'F4' { return 'f4' }
        'F5' { return 'f5' }
        'F6' { return 'f6' }
        'F7' { return 'f7' }
        'F9' { return 'f9' }
        'F12' { return 'f12' }
        'ShiftKey' { return 'lshift' }
        'LShiftKey' { return 'lshift' }
        'RShiftKey' { return 'rshift' }
        'ControlKey' { return 'lctrl' }
        'LControlKey' { return 'lctrl' }
        'RControlKey' { return 'rctrl' }
        'Menu' { return 'lalt' }
        'LMenu' { return 'lalt' }
    }
    if ($s -match '^[A-Z]$') { return $s.ToLower() }
    if ($s -match '^D([0-9])$') { return $Matches[1] }
    if ($s -match '^NumPad([0-9])$') { return ('num' + $Matches[1]) }
    return ''
}

function Get-KeyPress([string]$label) {
    $dlg = New-Object System.Windows.Forms.Form
    $dlg.Text = 'Press a key'
    $dlg.ClientSize = New-Object System.Drawing.Size(420, 110)
    $dlg.StartPosition = 'CenterParent'
    $dlg.FormBorderStyle = 'FixedDialog'
    $dlg.MaximizeBox = $false
    $dlg.MinimizeBox = $false
    $dlg.TopMost = $true
    $dlg.KeyPreview = $true
    $dlg.BackColor = $cardBg
    $lbl = New-Object System.Windows.Forms.Label
    $lbl.Text = 'Press the new key for: ' + $label + '   (Esc cancels)'
    $lbl.Font = New-Object System.Drawing.Font('Segoe UI', 10, [System.Drawing.FontStyle]::Bold)
    $lbl.Location = New-Object System.Drawing.Point(16, 24)
    $lbl.Size = New-Object System.Drawing.Size(390, 28)
    $dlg.Controls.Add($lbl)
    $sub = New-Object System.Windows.Forms.Label
    $sub.Text = 'Keys F1, F8, F10, F11 and Esc belong to the game window menu and cannot be bound.'
    $sub.Font = New-Object System.Drawing.Font('Segoe UI', 8.5)
    $sub.ForeColor = $dim
    $sub.Location = New-Object System.Drawing.Point(16, 56)
    $sub.Size = New-Object System.Drawing.Size(390, 40)
    $dlg.Controls.Add($sub)
    $script:keyResult = ''
    $dlg.Add_KeyDown({
        param($sender, $ke)
        if ($ke.KeyCode -eq [System.Windows.Forms.Keys]::Escape) { $script:keyResult = ''; $dlg.Close(); return }
        $n = KeyNameOf $ke
        if ($n -eq '') { $sub.Text = 'That key cannot be used here. Try a letter, number, Space, Shift, mouse-only keys stay as they are.'; return }
        $script:keyResult = $n
        $dlg.Close()
    })
    [void]$dlg.ShowDialog($form)
    $dlg.Dispose()
    return $script:keyResult
}

# ---------------------------------------------------------------- the window
$form = New-Object System.Windows.Forms.Form
$form.Text = 'Splatoon Raiders PC - Controls & devices'
$form.ClientSize = New-Object System.Drawing.Size(780, 710)
$form.StartPosition = 'CenterScreen'
$form.FormBorderStyle = 'FixedDialog'
$form.MaximizeBox = $false
$form.BackColor = [System.Drawing.Color]::FromArgb(246, 247, 250)
$form.Font = New-Object System.Drawing.Font('Segoe UI', 10)

# official key art (assets\hero.jpg) shipped beside this script; the window works without it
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
$banner.Size = New-Object System.Drawing.Size(780, 104)
$banner.BackColor = $navy
$form.Controls.Add($banner)

$heroImg = Load-Art 'hero.jpg'
if ($heroImg -ne $null) {
    $heroPic = New-Object System.Windows.Forms.PictureBox
    $heroPic.Image = $heroImg
    $heroPic.SizeMode = 'Zoom'
    $heroPic.BackColor = $navy
    $heroPic.Location = New-Object System.Drawing.Point(560, 0)
    $heroPic.Size = New-Object System.Drawing.Size(220, 104)
    $heroPic.TabStop = $false
    $banner.Controls.Add($heroPic)
}

$title = New-Object System.Windows.Forms.Label
$title.Text = 'Controls & devices'
$title.Font = New-Object System.Drawing.Font('Segoe UI', 20, [System.Drawing.FontStyle]::Bold)
$title.ForeColor = [System.Drawing.Color]::White
$title.BackColor = $navy
$title.Location = New-Object System.Drawing.Point(22, 14)
$title.Size = New-Object System.Drawing.Size(500, 38)
$banner.Controls.Add($title)

$subTitle = New-Object System.Windows.Forms.Label
$subTitle.Text = 'Pick what you play with, see every button, change any of them.'
$subTitle.Font = New-Object System.Drawing.Font('Segoe UI', 9.5)
$subTitle.ForeColor = [System.Drawing.Color]::FromArgb(190, 200, 220)
$subTitle.BackColor = $navy
$subTitle.Location = New-Object System.Drawing.Point(24, 58)
$subTitle.Size = New-Object System.Drawing.Size(520, 22)
$banner.Controls.Add($subTitle)

# device card
$devCard = New-Object System.Windows.Forms.Panel
$devCard.Location = New-Object System.Drawing.Point(24, 116)
$devCard.Size = New-Object System.Drawing.Size(732, 164)
$devCard.BackColor = $cardBg
$devCard.BorderStyle = 'FixedSingle'
$form.Controls.Add($devCard)

$devLbl = New-Object System.Windows.Forms.Label
$devLbl.Text = '1. What are you playing with?'
$devLbl.Font = New-Object System.Drawing.Font('Segoe UI', 11, [System.Drawing.FontStyle]::Bold)
$devLbl.ForeColor = $ink
$devLbl.Location = New-Object System.Drawing.Point(14, 10)
$devLbl.Size = New-Object System.Drawing.Size(400, 24)
$devCard.Controls.Add($devLbl)

$layouts = @(
    @('pc_prompts', 'Keyboard + mouse', 'The game shows keys and mouse buttons'),
    @('xbox_prompts', 'Xbox controller', 'Prompts with Xbox letters'),
    @('ps_prompts', 'PlayStation controller', 'Prompts with cross, circle, L1, R2'),
    @('nintendo', 'Switch controller', 'The game''s own Switch prompts')
)
$devBtns = @()
for ($i = 0; $i -lt $layouts.Count; $i++) {
    $b = New-Object System.Windows.Forms.Button
    $b.Text = [string]$layouts[$i][1]
    $b.Font = New-Object System.Drawing.Font('Segoe UI', 10, [System.Drawing.FontStyle]::Bold)
    $b.FlatStyle = 'Flat'
    $b.FlatAppearance.BorderSize = 1
    $b.FlatAppearance.BorderColor = [System.Drawing.Color]::FromArgb(200, 204, 214)
    $b.Location = New-Object System.Drawing.Point(14 + $i * 176, 40)
    $b.Size = New-Object System.Drawing.Size(168, 46)
    $b.Tag = [string]$layouts[$i][0]
    $b.Add_Click({
        param($sender, $ev)
        $v = [string]$sender.Tag
        Set-GameSetting 'pad_layout' $v
        Refresh-DeviceButtons
    })
    $devCard.Controls.Add($b)
    $devBtns += $b
}

$devHint = New-Object System.Windows.Forms.Label
$devHint.Text = 'Prompts change at the next game start; the buttons work at once.'
$devHint.Font = New-Object System.Drawing.Font('Segoe UI', 8.5)
$devHint.ForeColor = $dim
$devHint.Location = New-Object System.Drawing.Point(14, 92)
$devHint.Size = New-Object System.Drawing.Size(700, 18)
$devCard.Controls.Add($devHint)

$chkMotion = New-Object System.Windows.Forms.CheckBox
$chkMotion.Text = 'Controller motion (gyro)'
$chkMotion.Location = New-Object System.Drawing.Point(14, 114)
$chkMotion.Size = New-Object System.Drawing.Size(190, 24)
$chkMotion.Add_Click({
    try { if ($chkMotion.Checked) { Set-GameSetting 'motion' '1' } else { Set-GameSetting 'motion' '0' } } catch { }
})
$devCard.Controls.Add($chkMotion)

$chkSwitch2 = New-Object System.Windows.Forms.CheckBox
$chkSwitch2.Text = 'Switch 2 pad over Bluetooth'
$chkSwitch2.Location = New-Object System.Drawing.Point(214, 114)
$chkSwitch2.Size = New-Object System.Drawing.Size(210, 24)
$chkSwitch2.Add_Click({
    try { if ($chkSwitch2.Checked) { Set-GameSetting 'switch2' '1' } else { Set-GameSetting 'switch2' '0' } } catch { }
})
$devCard.Controls.Add($chkSwitch2)

$btnPads = New-Object System.Windows.Forms.Button
$btnPads.Text = 'Look for controllers'
$btnPads.Location = New-Object System.Drawing.Point(438, 112)
$btnPads.Size = New-Object System.Drawing.Size(150, 28)
$devCard.Controls.Add($btnPads)

$padsLbl = New-Object System.Windows.Forms.Label
$padsLbl.Text = ''
$padsLbl.Font = New-Object System.Drawing.Font('Segoe UI', 8.5)
$padsLbl.ForeColor = $dim
$padsLbl.Location = New-Object System.Drawing.Point(596, 114)
$padsLbl.Size = New-Object System.Drawing.Size(126, 44)
$devCard.Controls.Add($padsLbl)

$gameHint = New-Object System.Windows.Forms.Label
$gameHint.Text = 'In the game itself: Options > Motion Controls > Off (then the mouse and sticks aim up and down).'
$gameHint.Font = New-Object System.Drawing.Font('Segoe UI', 8.5)
$gameHint.ForeColor = $dim
$gameHint.Location = New-Object System.Drawing.Point(14, 140)
$gameHint.Size = New-Object System.Drawing.Size(704, 18)
$devCard.Controls.Add($gameHint)

# bindings card
$bindsHead = New-Object System.Windows.Forms.Label
$bindsHead.Text = '2. Every button and what it does'
$bindsHead.Font = New-Object System.Drawing.Font('Segoe UI', 11, [System.Drawing.FontStyle]::Bold)
$bindsHead.ForeColor = $ink
$bindsHead.Location = New-Object System.Drawing.Point(26, 288)
$bindsHead.Size = New-Object System.Drawing.Size(500, 24)
$form.Controls.Add($bindsHead)

$panel = New-Object System.Windows.Forms.Panel
$panel.Location = New-Object System.Drawing.Point(24, 316)
$panel.Size = New-Object System.Drawing.Size(732, 316)
$panel.BackColor = $cardBg
$panel.BorderStyle = 'FixedSingle'
$panel.AutoScroll = $true
$form.Controls.Add($panel)

$colLbl = New-Object System.Windows.Forms.Label
$colLbl.Text = ('{0,-28}{1,-34}{2}' -f 'Button', 'On a controller', 'On keyboard / mouse')
$colLbl.Font = New-Object System.Drawing.Font('Consolas', 9, [System.Drawing.FontStyle]::Bold)
$colLbl.ForeColor = $dim
$colLbl.BackColor = [System.Drawing.Color]::FromArgb(244, 245, 249)
$colLbl.Location = New-Object System.Drawing.Point(1, 1)
$colLbl.Size = New-Object System.Drawing.Size(710, 22)
$panel.Controls.Add($colLbl)

$rowKeyLabels = @()
$rowCombos = @()
$rowButtons = @()
function Build-Rows {
    foreach ($c in @($panel.Controls)) {
        if ($c -ne $colLbl) { $panel.Controls.Remove($c) }
    }
    $rowKeyLabels = @()
    $rowCombos = @()
    $rowButtons = @()
    $y = 28
    $i = 0
    foreach ($m in $script:model) {
        $idx = $i
        $lbl = New-Object System.Windows.Forms.Label
        $lbl.Text = [string]$m.label
        $lbl.Location = New-Object System.Drawing.Point(10, $y + 4)
        $lbl.Size = New-Object System.Drawing.Size(200, 22)
        $panel.Controls.Add($lbl)

        if ($m.canpad) {
            $cb = New-Object System.Windows.Forms.ComboBox
            $cb.DropDownStyle = 'DropDownList'
            $cb.Location = New-Object System.Drawing.Point(236, $y + 1)
            $cb.Size = New-Object System.Drawing.Size(198, 24)
            $cb.Tag = -1
            for ($j = 0; $j -lt $padChoices.Count; $j++) { [void]$cb.Items.Add([string]$padChoices[$j][1]) }
            $sel = 0
            for ($j = 0; $j -lt $padChoices.Count; $j++) { if ([string]$padChoices[$j][0] -eq [string]$m.pad) { $sel = $j } }
            $cb.SelectedIndex = $sel
            $cb.Tag = $idx
            $cb.Add_SelectedIndexChanged({
                param($sender, $ev)
                $k = [int]$sender.Tag
                if ($k -lt 0 -or $k -ge $script:model.Count) { return }
                $row = $script:model[$k]
                if (-not $row.canpad) { return }
                $row.pad = [string]$padChoices[$sender.SelectedIndex][0]
                Save-Row $row
            })
            $panel.Controls.Add($cb)
            $rowCombos += $cb
        } else {
            $nl = New-Object System.Windows.Forms.Label
            $nl.Text = '(stick - keys only)'
            $nl.ForeColor = $dim
            $nl.Font = New-Object System.Drawing.Font('Segoe UI', 8.5)
            $nl.Location = New-Object System.Drawing.Point(236, $y + 5)
            $nl.Size = New-Object System.Drawing.Size(198, 20)
            $panel.Controls.Add($nl)
            $rowCombos += $null
        }

        $kl = New-Object System.Windows.Forms.Label
        $kl.Text = ($m.keys -join ' / ')
        $kl.Font = New-Object System.Drawing.Font('Consolas', 9.5)
        $kl.ForeColor = $ink
        $kl.Location = New-Object System.Drawing.Point(444, $y + 4)
        $kl.Size = New-Object System.Drawing.Size(170, 22)
        $panel.Controls.Add($kl)
        $rowKeyLabels += $kl

        $kb = New-Object System.Windows.Forms.Button
        $kb.Text = 'Change key'
        $kb.Location = New-Object System.Drawing.Point(618, $y)
        $kb.Size = New-Object System.Drawing.Size(86, 26)
        $kb.Tag = $idx
        $kb.Add_Click({
            param($sender, $ev)
            $k = [int]$sender.Tag
            if ($k -lt 0 -or $k -ge $script:model.Count) { return }
            $row = $script:model[$k]
            $n = Get-KeyPress ([string]$row.label)
            if ($n -eq '') { return }
            if ($row.keys.Count -ge 1) { $row.keys[0] = $n } else { $row.keys = @($n) }
            Save-Row $row
            Build-Rows
        })
        $panel.Controls.Add($kb)
        $rowButtons += $kb

        $sep = New-Object System.Windows.Forms.Label
        $sep.Text = ''
        $sep.BorderStyle = 'Fixed3D'
        $sep.Location = New-Object System.Drawing.Point(4, $y + 31)
        $sep.Size = New-Object System.Drawing.Size(696, 1)
        $panel.Controls.Add($sep)

        $y += 38
        $i++
    }
}

$btnReset = New-Object System.Windows.Forms.Button
$btnReset.Text = 'Reset all buttons'
$btnReset.Location = New-Object System.Drawing.Point(24, 648)
$btnReset.Size = New-Object System.Drawing.Size(140, 36)
$btnReset.Add_Click({
    try {
        foreach ($f in @($ini, $pending)) {
            if (Test-Path -LiteralPath $f) {
                $keep = @()
                foreach ($l in @(Get-Content -LiteralPath $f)) { if ($l -notmatch '^\s*bind_') { $keep += $l } }
                Write-Lines $f $keep
            }
        }
        Load-Model
        Build-Rows
    } catch { }
})
$form.Controls.Add($btnReset)

$saveNote = New-Object System.Windows.Forms.Label
$saveNote.Text = 'Every change saves at once (spr.ini; it waits for the first build if the game is not built yet) and applies the next time the game starts.'
$saveNote.Font = New-Object System.Drawing.Font('Segoe UI', 8.5)
$saveNote.ForeColor = $dim
$saveNote.Location = New-Object System.Drawing.Point(176, 650)
$saveNote.Size = New-Object System.Drawing.Size(480, 34)
$form.Controls.Add($saveNote)

$btnClose = New-Object System.Windows.Forms.Button
$btnClose.Text = 'Close'
$btnClose.Location = New-Object System.Drawing.Point(664, 646)
$btnClose.Size = New-Object System.Drawing.Size(90, 38)
$btnClose.Add_Click({ $form.Close() })
$form.Controls.Add($btnClose)

function Refresh-DeviceButtons {
    $cur = Get-Setting 'pad_layout' 'pc_prompts'
    foreach ($b in $devBtns) {
        if ([string]$b.Tag -eq $cur) {
            $b.BackColor = $green
            $b.ForeColor = [System.Drawing.Color]::White
        } else {
            $b.BackColor = $btnBg
            $b.ForeColor = $ink
        }
    }
}

function Refresh-Checkboxes {
    $chkMotion.Checked = ((Get-Setting 'motion' '0') -eq '1')
    $chkSwitch2.Checked = ((Get-Setting 'switch2' '0') -eq '1')
}

function Refresh-PadsSeen {
    $padsLbl.Text = 'Looking...'
    $form.Refresh()
    $names = @()
    try {
        $dev = Get-CimInstance -ClassName Win32_PnPEntity -ErrorAction SilentlyContinue |
            Where-Object { $_.Name -and ($_.Name -match 'Xbox|DualSense|DualShock|Wireless Controller|Pro Controller|Joy-Con|Gamepad') -and ($_.Name -notmatch '^HID-') }
        foreach ($d in $dev) {
            $n = [string]$d.Name
            if (($names -notcontains $n) -and ($n -notmatch 'Bluetooth LE')) { $names += $n }
        }
    } catch { }
    if ($names.Count -eq 0) { $padsLbl.Text = 'none seen - plug it in (USB or Bluetooth), then press the button' }
    elseif ($names.Count -eq 1) { $padsLbl.Text = 'seen: ' + $names[0] }
    else { $padsLbl.Text = ('seen: {0} and {1} more' -f $names[0], ($names.Count - 1)) }
}

$btnPads.Add_Click({ try { Refresh-PadsSeen } catch { } })

$form.Add_Shown({
    try {
        Refresh-DeviceButtons
        Refresh-Checkboxes
        Build-Rows
        Refresh-PadsSeen
    } catch { }
})

[void]$form.ShowDialog()
