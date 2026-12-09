<#
.SYNOPSIS
  Fast redeploy of the hook .so (and optionally cphud-waze + mm-ipod-wrapper.sh when present). CarPlay must
  be OFF (a running mm-ipod holds the .so busy). Does not touch mm-ipod.real/cfg, so the stock backup and
  rollback stay valid. Keeps the rw window minimal and verifies size + QNX-loadability before returning.

.EXAMPLE
  .\tools\redeploy_so.ps1            # push build\libnbt_carplay_hud_real.so + build\cphud-waze to /opt/aa-cp
  .\tools\redeploy_so.ps1 -WithWrapper  # also update /opt/conn/bin/carplay/mm-ipod wrapper (requires mm-ipod.real)
#>
[CmdletBinding()]
param(
    [ValidateSet('omap', 'jacinto')][string]$Board = 'omap',
    [string]$So,
    [string]$WazeBin,
    [string]$HgBin,
    [switch]$WithWrapper
)
$ErrorActionPreference = 'Stop'
$proj = Split-Path -Parent $PSScriptRoot
if (-not $So)      { $So      = Join-Path $proj 'build\libnbt_carplay_hud_real.so' }
if (-not $WazeBin) { $WazeBin = Join-Path $proj 'build\cphud-waze' }
if (-not $HgBin)   { $HgBin   = Join-Path $proj 'build\cphud-hg' }
$wrapper = Join-Path $proj 'hook\mm-ipod-wrapper.sh'
if (-not (Test-Path $So)) { throw "hook .so not found: $So" }
$hasWaze = Test-Path $WazeBin
$hasHg   = Test-Path $HgBin
$hu = Join-Path (Split-Path -Parent $proj) 'tools\hu.ps1'
if (-not (Test-Path $hu)) { $hu = Join-Path $proj 'tools\hu.ps1' }
$len = (Get-Item $So).Length
function HU([string]$cmd, [string]$inFile, [switch]$AllowFail) {
    $a = @('-ExecutionPolicy', 'Bypass', '-File', $hu, '-Command', $cmd, '-Board', $Board)
    if ($inFile) { $a += @('-InFile', $inFile) }
    for ($attempt = 1; $attempt -le 3; $attempt++) {
        $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
        $raw = $null
        try {
            $raw = & powershell @a 2>&1
            $rc = $LASTEXITCODE
        } finally {
            $ErrorActionPreference = $old
        }
        $filtered = $raw | Where-Object { "$_" -notmatch '(Saved|Sent) \d+ bytes|bytes (from|to)' }
        if ($rc -eq 0) { return $filtered }
        if ($attempt -lt 3) {
            Write-Host "SSH attempt $attempt failed (exit $rc) - retrying in 2s..." -ForegroundColor Yellow
            Start-Sleep -Seconds 2
        } else {
            if ($AllowFail) { return $filtered }
            $msg = ($raw | Out-String).Trim()
            throw "HU command failed (exit $rc): $cmd`n$msg"
        }
    }
}

Write-Host "=== redeploy .so ($len bytes) -> /opt/aa-cp/libnbt_carplay_hud.so  (board=$Board)"
if ($hasWaze) { Write-Host "=== redeploy cphud-waze ($((Get-Item $WazeBin).Length) bytes) -> /opt/aa-cp/cphud-waze" }
if ($hasHg)   { Write-Host "=== redeploy cphud-hg ($((Get-Item $HgBin).Length) bytes) -> /opt/aa-cp/cphud-hg" }

# Guard: CarPlay must be off, else the running mm-ipod keeps the .so busy ("Resource busy").
$procs = (HU 'pidin | grep mm-ipod | grep -v grep || true') -join "`n"
if ($procs.Trim()) {
    Write-Host "mm-ipod is RUNNING -> turn CarPlay OFF first, then re-run:" -ForegroundColor Red
    Write-Host $procs
    exit 2
}

if ($hasWaze) {
    HU 'slay -Q cphud-waze 2>/dev/null || true; rm -f /dev/shmem/cphud_waze.pid /dev/shmem/cphud_waze.state.tmp' | Out-Null
}
if ($hasHg) {
    HU 'slay -s TERM -Q cphud-hg 2>/dev/null || true; sleep 1; slay -Q cphud-hg 2>/dev/null || true; rm -f /dev/shmem/cphud_hg.pid /dev/shmem/cphud_hg.ready' | Out-Null
}

# Minimal rw window: remount, write, chmod, remount ro (guaranteed via finally).
HU 'mount -uw /fs/sda0' | Out-Null
try {
    HU 'cat > /fs/sda0/opt/aa-cp/libnbt_carplay_hud.so' $So | Out-Null
    HU 'chmod 755 /fs/sda0/opt/aa-cp/libnbt_carplay_hud.so' | Out-Null
    if ($hasWaze) {
        HU 'cat > /fs/sda0/opt/aa-cp/cphud-waze' $WazeBin | Out-Null
        HU 'chmod 755 /fs/sda0/opt/aa-cp/cphud-waze' | Out-Null
    }
    if ($hasHg) {
        HU 'cat > /fs/sda0/opt/aa-cp/cphud-hg' $HgBin | Out-Null
        HU 'chmod 755 /fs/sda0/opt/aa-cp/cphud-hg' | Out-Null
    }
    if ($WithWrapper -and (Test-Path $wrapper)) {
        HU 'cat > /fs/sda0/opt/aa-cp/mm-ipod-wrapper.sh' $wrapper | Out-Null
        HU 'chmod 755 /fs/sda0/opt/aa-cp/mm-ipod-wrapper.sh' | Out-Null
        HU 'test -f /fs/sda0/opt/conn/bin/carplay/mm-ipod.real && cp /fs/sda0/opt/aa-cp/mm-ipod-wrapper.sh /fs/sda0/opt/conn/bin/carplay/mm-ipod && chmod 755 /fs/sda0/opt/conn/bin/carplay/mm-ipod' | Out-Null
    }
} finally {
    HU 'mount -ur /fs/sda0' -AllowFail | Out-Null
}

# Verify size + that the QNX loader can actually map/relocate it (self-test via the wrapper's gate).
$ls = (HU 'ls -l /opt/aa-cp/libnbt_carplay_hud.so') -join "`n"
Write-Host $ls
$onlen = ([regex]::Match($ls, '\s(\d+)\s+\w+\s+\d+')).Groups[1].Value
if ("$onlen" -ne "$len") { Write-Host "SIZE MISMATCH: on-unit=$onlen expected=$len" -ForegroundColor Red; exit 3 }

$self = (HU 'LD_PRELOAD=/opt/aa-cp/libnbt_carplay_hud.so NBT_CARPLAY_SELFTEST=1 /bin/uname; echo rc=$?') -join "`n"
Write-Host $self
if ($self -notmatch 'rc=0') {
    Write-Host "SELF-TEST FAILED: the loader rejected the .so. The wrapper will fall back to stock (safe), but the hook won't run." -ForegroundColor Red
    exit 4
}
if ($hasWaze) {
    $wself = (HU '/opt/aa-cp/cphud-waze --selftest; echo rc=$?') -join "`n"
    Write-Host $wself
    if ($wself -notmatch 'rc=0') {
        Write-Host "WAZE SELF-TEST FAILED: cphud-waze did not run cleanly." -ForegroundColor Red
        exit 5
    }
}
if ($hasHg) {
    $hself = (HU '/opt/aa-cp/cphud-hg --selftest; echo rc=$?') -join "`n"
    Write-Host $hself
    if ($hself -notmatch 'rc=0') {
        Write-Host "HG SELF-TEST FAILED: cphud-hg did not run cleanly." -ForegroundColor Red
        exit 6
    }
}
Write-Host "OK: redeployed and verified on QNX. Turn CarPlay ON to reload (no HU reboot needed)." -ForegroundColor Green
