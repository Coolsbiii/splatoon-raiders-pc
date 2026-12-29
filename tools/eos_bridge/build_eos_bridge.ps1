# SPDX-License-Identifier: MIT
<#
.SYNOPSIS
  Builds spr-eos-bridge.exe against a local Epic Online Services (EOS) C SDK, verifies static C++ runtime imports,
  installs net/eos/ beside a local spr-recomp.exe, and optionally creates a credential-free portable zip kit.

.DESCRIPTION
  Does NOT download the EOS SDK or touch any Git-tracked files. Provide the path to your locally extracted EOS C SDK.
  User credentials (eos_config.ini) are NEVER copied into the portable zip kit; the zip carries eos_config.example.ini
  and Install-EOS-Bridge.ps1 instead.

.EXAMPLE
  .\tools\eos_bridge\build_eos_bridge.ps1 -SdkPath C:\sdk\EOS-SDK -ConfigPath C:\secure\eos_config.ini -InstallTo .\build\raiders -OutZip ..\..\releases\SPR-EOS-Bridge-Kit.zip
#>
param(
    [Parameter(Mandatory = $true)]
    [string]$SdkPath,

    [string]$ConfigPath = '',

    [string]$InstallTo = '',

    [string]$OutZip = '',

    [string]$Compiler = 'C:\msys64\ucrt64\bin\clang++.exe'
)

$ErrorActionPreference = 'Stop'

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot = (Resolve-Path (Join-Path $ScriptDir '..\..')).Path
$ProtoDir = Join-Path $RepoRoot 'runtime\platform'
$SourceCpp = Join-Path $ScriptDir 'spr_eos_bridge.cpp'
$ExampleCfg = Join-Path $ScriptDir 'eos_config.example.ini'

$SdkRoot = (Resolve-Path -LiteralPath $SdkPath).Path
if (Test-Path -LiteralPath (Join-Path $SdkRoot 'SDK\Include\eos_sdk.h')) {
    $SdkRoot = Join-Path $SdkRoot 'SDK'
}
$SdkInclude = Join-Path $SdkRoot 'Include'
$SdkBin = Join-Path $SdkRoot 'Bin'
$SdkLibDir = Join-Path $SdkRoot 'Lib'
$SdkDll = Join-Path $SdkBin 'EOSSDK-Win64-Shipping.dll'
$SdkLib = Join-Path $SdkLibDir 'EOSSDK-Win64-Shipping.lib'
if (-not (Test-Path -LiteralPath $SdkLib)) {
    $SdkLib = Join-Path $SdkBin 'EOSSDK-Win64-Shipping.lib'
}

foreach ($req in @(
    @{ Path = (Join-Path $SdkInclude 'eos_sdk.h'); Label = 'EOS SDK header (Include\eos_sdk.h)' },
    @{ Path = $SdkDll; Label = 'EOS runtime DLL (Bin\EOSSDK-Win64-Shipping.dll)' },
    @{ Path = $SdkLib; Label = 'EOS import library (EOSSDK-Win64-Shipping.lib)' },
    @{ Path = $Compiler; Label = 'C++ compiler (clang++.exe)' }
)) {
    if (-not (Test-Path -LiteralPath $req.Path)) {
        throw "Missing $($req.Label) at: $($req.Path)"
    }
}

$StageRoot = Join-Path $env:TEMP ("spr-eos-bridge-" + [guid]::NewGuid().ToString('N'))
$NetEosDir = Join-Path $StageRoot 'net\eos'
New-Item -ItemType Directory -Force -Path $NetEosDir | Out-Null

try {
    $OutExe = Join-Path $NetEosDir 'spr-eos-bridge.exe'
    $CompilerDir = Split-Path -Parent $Compiler
    $env:Path = "$CompilerDir;$env:Path"

    Write-Host "Building spr-eos-bridge.exe..."
    & $Compiler `
        -std=c++17 -O2 -fstack-protector-strong -Wall -Wextra `
        -I $ProtoDir `
        -I $SdkInclude `
        $SourceCpp `
        $SdkLib `
        -lbcrypt -lwinmm `
        -static-libstdc++ -static-libgcc '-Wl,-Bstatic' -lwinpthread '-Wl,-Bdynamic' `
        -o $OutExe
    if ($LASTEXITCODE -ne 0) {
        throw "clang++ failed with exit code $LASTEXITCODE"
    }

    $Objdump = Join-Path $CompilerDir 'objdump.exe'
    if (-not (Test-Path -LiteralPath $Objdump)) {
        $Objdump = Join-Path $CompilerDir 'llvm-objdump.exe'
    }
    if (-not (Test-Path -LiteralPath $Objdump)) {
        throw "objdump/llvm-objdump not found next to $Compiler; cannot verify static C++ runtime imports."
    }
    $imports = & $Objdump -p $OutExe | Select-String 'DLL Name:'
    if ($LASTEXITCODE -ne 0) {
        throw "objdump failed with exit code $LASTEXITCODE"
    }
    Write-Host "Imported DLLs:"
    $imports | ForEach-Object { Write-Host "  $($_.Line.Trim())" }
    $forbidden = $imports | Where-Object { $_.Line -match 'libstdc\+\+|libgcc_s|libwinpthread|libc\+\+' }
    if ($forbidden) {
        throw "spr-eos-bridge.exe dynamically imports non-system runtime DLL(s): $($forbidden -join ', ')"
    }

    $sig = Get-AuthenticodeSignature -LiteralPath $SdkDll
    if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Subject -notmatch 'CN=Epic Games\b') {
        throw "EOSSDK-Win64-Shipping.dll does not have a valid Epic Games Authenticode signature (status: $($sig.Status), signer: $($sig.SignerCertificate.Subject))"
    }
    Write-Host "EOSSDK signature verified: $($sig.SignerCertificate.Subject)"

    Copy-Item -LiteralPath $SdkDll -Destination (Join-Path $NetEosDir 'EOSSDK-Win64-Shipping.dll') -Force

    # What the program was built from: tools/make_release.py refuses one that is older than the source beside it.
    $BuiltFrom = "$((Get-FileHash -LiteralPath $SourceCpp).Hash) $((Get-FileHash -LiteralPath (Join-Path $ProtoDir 'steam_bridge_proto.h')).Hash) $((Get-FileHash -LiteralPath $OutExe).Hash)".ToLower()

    if ($InstallTo) {
        $TargetRoot = (Resolve-Path -LiteralPath $InstallTo).Path
        $TargetNet = Join-Path $TargetRoot 'net\eos'
        New-Item -ItemType Directory -Force -Path $TargetNet | Out-Null
        Copy-Item -LiteralPath $OutExe -Destination (Join-Path $TargetNet 'spr-eos-bridge.exe') -Force
        Copy-Item -LiteralPath $SdkDll -Destination (Join-Path $TargetNet 'EOSSDK-Win64-Shipping.dll') -Force
        [IO.File]::WriteAllText((Join-Path $TargetNet 'built_from.txt'), "$BuiltFrom`n", [Text.UTF8Encoding]::new($false))
        $TargetCfg = Join-Path $TargetNet 'eos_config.ini'
        if ($ConfigPath) {
            if (-not (Test-Path -LiteralPath $ConfigPath)) { throw "ConfigPath not found: $ConfigPath" }
            Copy-Item -LiteralPath $ConfigPath -Destination $TargetCfg -Force
        } elseif (-not (Test-Path -LiteralPath $TargetCfg)) {
            Copy-Item -LiteralPath $ExampleCfg -Destination (Join-Path $TargetNet 'eos_config.example.ini') -Force
            Write-Host "Note: place your populated eos_config.ini in $TargetNet"
        }
        Write-Host "Installed EOS bridge files into: $TargetNet"
    }

    if ($OutZip) {
        # Portable kit NEVER carries user credentials; verify the template has empty credential fields before copying.
        $exampleText = [IO.File]::ReadAllText($ExampleCfg, [Text.UTF8Encoding]::new($false))
        if ($exampleText -match '(?im)^[ \t]*(product_id|sandbox_id|deployment_id|client_id|client_secret|encryption_key)[ \t]*=[ \t]*\S+') {
            throw "Refusing to package ${ExampleCfg}: credential fields must remain empty in the portable kit."
        }
        Copy-Item -LiteralPath $ExampleCfg -Destination (Join-Path $NetEosDir 'eos_config.example.ini') -Force
        $LicMit = Join-Path $RepoRoot 'LICENSE-MIT'
        if (Test-Path -LiteralPath $LicMit) {
            Copy-Item -LiteralPath $LicMit -Destination (Join-Path $StageRoot 'LICENSE-MIT.txt') -Force
        }
        $InstallScript = @'
<#
.SYNOPSIS
  Installs the EOS Networking bridge binaries into net\eos\ beside spr-recomp.exe.
.EXAMPLE
  .\Install-EOS-Bridge.ps1 -GameDir "C:\Games\SPR Recomp" -ConfigPath "C:\secure\eos_config.ini"
#>
param(
    [string]$GameDir = '',
    [string]$ConfigPath = ''
)
$ErrorActionPreference = 'Stop'
$Here = Split-Path -Parent $MyInvocation.MyCommand.Path
$Src = Join-Path $Here 'net\eos'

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

$Dst = Join-Path $GameDir 'net\eos'
New-Item -ItemType Directory -Force -Path $Dst | Out-Null
Copy-Item -LiteralPath (Join-Path $Src 'spr-eos-bridge.exe') -Destination (Join-Path $Dst 'spr-eos-bridge.exe') -Force
Copy-Item -LiteralPath (Join-Path $Src 'EOSSDK-Win64-Shipping.dll') -Destination (Join-Path $Dst 'EOSSDK-Win64-Shipping.dll') -Force

$TargetCfg = Join-Path $Dst 'eos_config.ini'
if ($ConfigPath) {
    Copy-Item -LiteralPath $ConfigPath -Destination $TargetCfg -Force
} elseif (-not (Test-Path -LiteralPath $TargetCfg)) {
    Copy-Item -LiteralPath (Join-Path $Src 'eos_config.example.ini') -Destination (Join-Path $Dst 'eos_config.example.ini') -Force
}

Write-Host ""
Write-Host "Installed EOS bridge binaries to: $Dst"
if (-not (Test-Path -LiteralPath $TargetCfg)) {
    Write-Host "Next: copy your eos_config.ini into $Dst before selecting Epic Online Services in F1 -> Network."
} else {
    Write-Host "Ready! Launch spr-recomp.exe -> F1 -> Network -> Epic Online Services."
}
'@
        [IO.File]::WriteAllText((Join-Path $StageRoot 'Install-EOS-Bridge.ps1'), $InstallScript, [Text.UTF8Encoding]::new($false))
        $ZipParent = Split-Path -Parent ([IO.Path]::GetFullPath($OutZip))
        if ($ZipParent) { New-Item -ItemType Directory -Force -Path $ZipParent | Out-Null }
        if (Test-Path -LiteralPath $OutZip) { Remove-Item -LiteralPath $OutZip -Force }
        Compress-Archive -Path (Join-Path $StageRoot '*') -DestinationPath $OutZip -Force
        Write-Host "Created credential-free portable EOS bridge kit: $OutZip"
    }
}
finally {
    Remove-Item -LiteralPath $StageRoot -Recurse -Force -ErrorAction SilentlyContinue
}
