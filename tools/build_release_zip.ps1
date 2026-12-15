# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Builds a standalone Windows installer ZIP containing only the files needed by installer.bat.
param(
    [string]$OutFile = (Join-Path ([IO.Path]::GetTempPath()) 'BMW-CarPlay-HUD-Installer.zip')
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$files = @(
    'installer.bat',
    'VERSION',
    'LICENSE',
    'install.md',
    'build\libnbt_carplay_hud_real.so',
    'build\cphud-waze',
    'build\cphud-hg',
    'hook\mm-ipod-wrapper.sh',
    'hook\iap2_ident.cfgfrag',
    'p0\baseline_hashes.txt',
    'tools\hu.ps1',
    'tools\windows_installer.ps1'
)
$lfFiles = @('VERSION', 'hook\mm-ipod-wrapper.sh', 'hook\iap2_ident.cfgfrag')
$stage = Join-Path ([IO.Path]::GetTempPath()) ('cphud-zip-' + [guid]::NewGuid().ToString('N'))
try {
    New-Item -ItemType Directory -Path $stage | Out-Null
    foreach ($rel in $files) {
        $src = Join-Path $root $rel
        if (-not (Test-Path -LiteralPath $src -PathType Leaf)) { throw "Missing required file: $rel" }
        $dst = Join-Path $stage $rel
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dst) | Out-Null
        if ($lfFiles -contains $rel) {
            $bytes = [IO.File]::ReadAllBytes($src) | Where-Object { $_ -ne 13 }
            [IO.File]::WriteAllBytes($dst, [byte[]]$bytes)
        } else {
            Copy-Item -LiteralPath $src -Destination $dst
        }
    }
    if (Test-Path -LiteralPath $OutFile) { Remove-Item -LiteralPath $OutFile -Force }
    Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $OutFile -CompressionLevel Optimal
    Write-Output $OutFile
} finally {
    if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
}
