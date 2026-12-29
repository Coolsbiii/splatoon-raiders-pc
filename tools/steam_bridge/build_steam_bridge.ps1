# SPDX-License-Identifier: MIT
<#
.SYNOPSIS
  Builds spr-steam-bridge.exe against a local Steamworks SDK, verifies static C++ runtime imports,
  installs net/steam/ beside a local spr-recomp.exe, and optionally creates a portable zip kit for another PC.

.DESCRIPTION
  Does NOT download Steamworks SDK or touch any Git-tracked files. Provide the path to your locally
  extracted Steamworks SDK (the folder containing public\steam\steam_api.h and redistributable_bin\win64\).

.EXAMPLE
  .\tools\steam_bridge\build_steam_bridge.ps1 -SdkPath C:\sdk\steamworks_sdk -InstallTo .\build\raiders -OutZip ..\..\releases\SPR-Steam-Bridge-Kit.zip
#>
param(
    [Parameter(Mandatory = $true)]
    [string]$SdkPath,

    [string]$AppId = '480',

    [string]$InstallTo = '',

    [string]$OutZip = '',

    # Optional folder containing objdump.exe / llvm-objdump.exe for the DLL import check (the helper is built with MSVC).
    [string]$ObjdumpDir = 'C:\msys64\ucrt64\bin'
)

$ErrorActionPreference = 'Stop'

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot = (Resolve-Path (Join-Path $ScriptDir '..\..')).Path
$ProtoDir = Join-Path $RepoRoot 'runtime\platform'
$SourceCpp = Join-Path $ScriptDir 'spr_steam_bridge.cpp'

$SdkRoot = (Resolve-Path -LiteralPath $SdkPath).Path
if (Test-Path -LiteralPath (Join-Path $SdkRoot 'sdk\public\steam\steam_api.h')) {
    $SdkRoot = Join-Path $SdkRoot 'sdk'
}
$SdkPublic = Join-Path $SdkRoot 'public'
$SdkWin64 = Join-Path $SdkRoot 'redistributable_bin\win64'
$SdkDll = Join-Path $SdkWin64 'steam_api64.dll'
$SdkLib = Join-Path $SdkWin64 'steam_api64.lib'

foreach ($req in @(
    @{ Path = (Join-Path $SdkPublic 'steam\steam_api.h'); Label = 'Steamworks SDK header (public\steam\steam_api.h)' },
    @{ Path = $SdkDll; Label = 'Steamworks redistributable (redistributable_bin\win64\steam_api64.dll)' },
    @{ Path = $SdkLib; Label = 'Steamworks import library (redistributable_bin\win64\steam_api64.lib)' }
)) {
    if (-not (Test-Path -LiteralPath $req.Path)) {
        throw "Missing $($req.Label) at: $($req.Path)"
    }
}

if ($AppId -notmatch '^\d+$') {
    throw "AppId must be numeric (got '$AppId')."
}

$StageRoot = Join-Path $env:TEMP ("spr-steam-bridge-" + [guid]::NewGuid().ToString('N'))
$NetSteamDir = Join-Path $StageRoot 'net\steam'
New-Item -ItemType Directory -Force -Path $NetSteamDir | Out-Null

try {
    # Valve's steam_api64.dll uses the MSVC x64 C++ ABI (e.g. CSteamID sret returns on virtual methods), so
    # Windows builds MUST compile with MSVC cl.exe (/MT for zero runtime DLL dependencies) rather than MinGW.
    $VsWhere = (Get-Command vswhere.exe -ErrorAction SilentlyContinue).Source
    if (-not $VsWhere) {
        $VsWhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    }
    if (-not (Test-Path -LiteralPath $VsWhere)) {
        throw "vswhere.exe not found; install Visual Studio Build Tools (MSVC C++ x64) to match steam_api64.dll's ABI."
    }
    $VsInstall = & $VsWhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $VsInstall) {
        # -latest leaves out previews and installs that Visual Studio marks incomplete; their compiler may be whole.
        $VsInstall = & $VsWhere -all -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath |
            Where-Object { Test-Path -LiteralPath (Join-Path $_ 'VC\Auxiliary\Build\vcvars64.bat') } | Select-Object -First 1
    }
    if (-not $VsInstall) {
        throw "Visual Studio C++ x64 Build Tools not found via vswhere."
    }
    $VcVars = Join-Path $VsInstall 'VC\Auxiliary\Build\vcvars64.bat'
    if (-not (Test-Path -LiteralPath $VcVars)) {
        throw "vcvars64.bat not found at: $VcVars"
    }

    $OutExe = Join-Path $NetSteamDir 'spr-steam-bridge.exe'
    $OutObj = Join-Path $StageRoot 'spr_steam_bridge.obj'

    Write-Host "Building spr-steam-bridge.exe with MSVC (/MT)..."
    cmd /c "`"$VcVars`" >nul && cl /nologo /std:c++17 /O2 /MT /GS /guard:cf /EHsc /W3 /D_CRT_SECURE_NO_WARNINGS /I`"$ProtoDir`" /I`"$SdkPublic`" /Fo`"$OutObj`" /Fe`"$OutExe`" `"$SourceCpp`" `"$SdkLib`" winmm.lib /link /guard:cf"
    if ($LASTEXITCODE -ne 0) {
        throw "MSVC cl.exe failed with exit code $LASTEXITCODE"
    }

    # Verify no non-system C++ / MSVC runtime DLLs leaked into imports (so the binary works on another Windows PC).
    $Objdump = Join-Path $ObjdumpDir 'objdump.exe'
    if (-not (Test-Path -LiteralPath $Objdump)) {
        $Objdump = Join-Path $ObjdumpDir 'llvm-objdump.exe'
    }
    if (Test-Path -LiteralPath $Objdump) {
        $imports = & $Objdump -p $OutExe | Select-String 'DLL Name:'
        Write-Host "Imported DLLs:"
        $imports | ForEach-Object { Write-Host "  $($_.Line.Trim())" }
        $forbidden = $imports | Where-Object { $_.Line -match 'libstdc\+\+|libgcc_s|libwinpthread|libc\+\+|vcruntime|msvcp' }
        if ($forbidden) {
            throw "spr-steam-bridge.exe dynamically imports non-system runtime DLL(s): $($forbidden -join ', ')"
        }
    } else {
        Write-Warning "objdump not found in $ObjdumpDir; skipping DLL import check."
    }

    $sig = Get-AuthenticodeSignature -LiteralPath $SdkDll
    if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Subject -notmatch 'CN=Valve\b') {
        throw "steam_api64.dll does not have a valid Valve Authenticode signature (status: $($sig.Status), signer: $($sig.SignerCertificate.Subject))"
    }
    Write-Host "Steamworks DLL signature verified: $($sig.SignerCertificate.Subject)"

    Copy-Item -LiteralPath $SdkDll -Destination (Join-Path $NetSteamDir 'steam_api64.dll') -Force
    [IO.File]::WriteAllText((Join-Path $NetSteamDir 'steam_appid.txt'), "$AppId`n", [Text.UTF8Encoding]::new($false))

    # What the program was built from: tools/make_release.py refuses one that is older than the source beside it.
    $BuiltFrom = "$((Get-FileHash -LiteralPath $SourceCpp).Hash) $((Get-FileHash -LiteralPath (Join-Path $ProtoDir 'steam_bridge_proto.h')).Hash) $((Get-FileHash -LiteralPath $OutExe).Hash)".ToLower()
    [IO.File]::WriteAllText((Join-Path $NetSteamDir 'built_from.txt'), "$BuiltFrom`n", [Text.UTF8Encoding]::new($false))

    if ($InstallTo) {
        $TargetRoot = (Resolve-Path -LiteralPath $InstallTo).Path
        $TargetNet = Join-Path $TargetRoot 'net\steam'
        New-Item -ItemType Directory -Force -Path $TargetNet | Out-Null
        foreach ($name in @('spr-steam-bridge.exe', 'steam_api64.dll', 'steam_appid.txt', 'built_from.txt')) {
            Copy-Item -LiteralPath (Join-Path $NetSteamDir $name) -Destination (Join-Path $TargetNet $name) -Force
        }
        Write-Host "Installed Steam bridge files into: $TargetNet"
    }

    if ($OutZip) {
        $InstallScript = @'
<#
.SYNOPSIS
  Installs the Steam Networking bridge files into net\steam\ beside spr-recomp.exe.
.EXAMPLE
  .\Install-Steam-Bridge.ps1 -GameDir "C:\Games\SPR Recomp"
#>
param(
    [string]$GameDir = ''
)
$ErrorActionPreference = 'Stop'
$Here = Split-Path -Parent $MyInvocation.MyCommand.Path
$Src = Join-Path $Here 'net\steam'

if (-not $GameDir) {
    if (Test-Path -LiteralPath (Join-Path $Here 'spr-recomp.exe')) {
        $GameDir = $Here
    } else {
        $GameDir = Read-Host 'Enter the folder containing spr-recomp.exe (must be on a fixed internal drive)'
    }
}
$GameDir = $GameDir.Trim().Trim('"')
if (-not (Test-Path -LiteralPath (Join-Path $GameDir 'spr-recomp.exe'))) {
    throw "spr-recomp.exe was not found in: $GameDir"
}

$Dst = Join-Path $GameDir 'net\steam'
New-Item -ItemType Directory -Force -Path $Dst | Out-Null
foreach ($name in 'spr-steam-bridge.exe', 'steam_api64.dll', 'steam_appid.txt') {
    $f = Join-Path $Src $name
    if (-not (Test-Path -LiteralPath $f)) { throw "Kit is missing $name" }
    Copy-Item -LiteralPath $f -Destination (Join-Path $Dst $name) -Force
}

Write-Host ""
Write-Host "Installed Steam Networking bridge to: $Dst"
Write-Host "Next steps:"
Write-Host "  1. Sign into Steam on a direct friend account."
Write-Host "  2. Launch spr-recomp.exe directly (not through Steam)."
Write-Host "  3. Press F1 -> Network -> verify Steam SDK file says Installed."
Write-Host "  4. Choose Online Play at the radio in camp (with Steam room = Ask each time, the host chooses Host for friends first and friends choose Join a friend)."
'@
        [IO.File]::WriteAllText((Join-Path $StageRoot 'Install-Steam-Bridge.ps1'), $InstallScript, [Text.UTF8Encoding]::new($false))
        $ZipParent = Split-Path -Parent ([IO.Path]::GetFullPath($OutZip))
        if ($ZipParent) { New-Item -ItemType Directory -Force -Path $ZipParent | Out-Null }
        if (Test-Path -LiteralPath $OutZip) { Remove-Item -LiteralPath $OutZip -Force }
        Compress-Archive -Path (Join-Path $StageRoot '*') -DestinationPath $OutZip -Force
        Write-Host "Created portable Steam bridge kit: $OutZip"
    }

    if (-not $InstallTo -and -not $OutZip) {
        Write-Host "Built successfully (pass -InstallTo <game-dir> and/or -OutZip <kit.zip> to keep the output)."
    }
}
finally {
    Remove-Item -LiteralPath $StageRoot -Recurse -Force -ErrorAction SilentlyContinue
}
