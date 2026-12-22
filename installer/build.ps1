# Run from a Windows x64 machine with Go 1.27.5+, MinGW windres, and guard/check.arm built.
param([switch]$TestsOnly, [switch]$BuildOnly)
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
$env:CGO_ENABLED='0'
$env:GOARCH='amd64'
$dest=Join-Path (Split-Path -Parent $PSScriptRoot) 'build/windows-installer'
New-Item -ItemType Directory -Force $dest,payload | Out-Null
function Copy-Payload([string]$Source,[string]$Name,[switch]$LF) {
    $b=[IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $Source))
    if ($LF) {
        $b=[byte[]]($b | Where-Object {$_ -ne 13})
        if ($b[-1] -ne 10) { $b=[byte[]]($b + 10) }
    }
    [IO.File]::WriteAllBytes((Join-Path "$PSScriptRoot/payload" $Name), $b)
}
Copy-Payload '../build/libnbt_carplay_hud_real.so' 'libnbt_carplay_hud.so'
Copy-Payload '../build/cphud-hg' 'cphud-hg'
Copy-Payload '../build/cphud-most' 'cphud-most'
Copy-Payload '../build/cphud-waze' 'cphud-waze'
Copy-Payload '../hook/mm-ipod-wrapper.sh' 'mm-ipod-wrapper.sh' -LF
Copy-Payload '../hook/iap2_ident.cfgfrag' 'iap2_ident.cfgfrag' -LF
Copy-Payload '../VERSION' 'VERSION' -LF
Copy-Payload 'guard/check.arm' 'check'
$line = Get-Content ../p0/baseline_hashes.txt | Where-Object {$_ -match '^([A-F0-9]{64}) +ipod-drvr-iap2\.so$'}
if (!$line) {throw "Driver baseline missing"}
Set-Content -LiteralPath payload/driver.sha256 -Value $line.Substring(0,64) -Encoding ascii
$licenseText = (Get-Content ../LICENSE -Raw) + [Environment]::NewLine + (Get-Content "$(go env GOROOT)/LICENSE" -Raw)
foreach($name in 'golang.org/x/crypto','golang.org/x/sys') {
    $mod = go list -m -f "{{.Dir}}" $name
    $licenseText += [Environment]::NewLine + $name + [Environment]::NewLine + (Get-Content "$mod/LICENSE" -Raw)
}
$licenseText += [Environment]::NewLine + (Get-Content ../src/most/NOTICE -Raw)
[IO.File]::WriteAllText("$PSScriptRoot/payload/LICENSE.txt",$licenseText)
if (-not (Get-Command windres -ErrorAction SilentlyContinue)) {
    $env:PATH=(Resolve-Path ../../_toolchain/w64devkit/bin).Path+';'+$env:PATH
}
windres -i app.rc -o app_windows_amd64.syso -O coff
if($LASTEXITCODE){throw "Resource compilation failed"}
go mod verify
if($LASTEXITCODE){throw 'Go module verification failed'}
if (!$BuildOnly -or $TestsOnly) {
    go test -timeout 60s -count=1 -v ./...
    if($LASTEXITCODE){throw 'Windows tests failed'}
}
if ($TestsOnly) {return}
$version = (Get-Content payload/VERSION -Raw).Trim()
$exe=Join-Path $dest "BMW-CarPlay-HUD-Installer-$version.exe"
go build -buildvcs=false -trimpath -ldflags "-H=windowsgui" -o $exe .
if ($LASTEXITCODE) {throw 'Build failed'}
Get-FileHash $exe
