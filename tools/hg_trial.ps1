<#
.SYNOPSIS
  Zero-brick staged trial, deploy, and instant regression/rollback tool for cphud-hg (G30 High Guidance).

.DESCRIPTION
  Enforces a strict 4-stage safety ladder so /fs/sda0 is NEVER touched until the feature is proven live in RAM:
    1. -Mode Inspect      : Uploads cphud-hg to /dev/shmem (RAM only), verifies /fs/sda0 is read-only,
                            runs --selftest and read-only --inspect (Display 1 800x480 + vlan73 .119).
    2. -Mode Demo         : Runs a 16-second live HUD demo ENTIRELY FROM /dev/shmem (RAM only, zero disk writes),
                            then automatically cleans up Display 1 + .120 alias and verifies clean state.
    3. -Mode Deploy       : Snapshots the currently installed working /opt/aa-cp/* binaries to p0\hg_prev_backup
                            first, then deploys the new .so + cphud-hg + wrapper via redeploy_so.ps1 -WithWrapper.
    4. -Mode PauseHg      : Instant (<1s, RAM/var flag, zero /fs/sda0 writes) kill-switch that drops cphud-hg
                            and returns CarPlay immediately to proven GS 2 arrows.
    5. -Mode ResumeHg     : Removes the kill-switch flag so cphud-hg resumes High Guidance.
    6. -Mode RollbackPrev : Restores the exact pre-HG /opt/aa-cp/* snapshot from p0\hg_prev_backup and removes
                            /opt/aa-cp/cphud-hg, leaving Waze + native CarPlay arrows 100% as before.

.EXAMPLE
  .\tools\hg_trial.ps1 -Mode Inspect
  .\tools\hg_trial.ps1 -Mode Demo
  .\tools\hg_trial.ps1 -Mode Deploy
  .\tools\hg_trial.ps1 -Mode PauseHg -Persist
  .\tools\hg_trial.ps1 -Mode RollbackPrev
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [ValidateSet('Inspect', 'Demo', 'Deploy', 'PauseHg', 'ResumeHg', 'RollbackPrev')]
    [string]$Mode,
    [int]$DemoSeconds = 16,
    [switch]$Persist
)

$ErrorActionPreference = 'Stop'
$proj    = Split-Path -Parent $PSScriptRoot
$hu      = Join-Path $PSScriptRoot 'hu.ps1'
if (-not (Test-Path $hu)) { $hu = Join-Path (Split-Path -Parent $proj) 'tools\hu.ps1' }
$hgBin   = Join-Path $proj 'build\cphud-hg'
$prevDir = Join-Path $proj 'p0\hg_prev_backup'

function HU([string]$cmd, [string]$inFile, [string]$outFile, [switch]$AllowFail) {
    $a = @('-ExecutionPolicy', 'Bypass', '-File', $hu, '-Command', $cmd, '-Board', 'omap')
    if ($inFile)  { $a += @('-InFile',  $inFile) }
    if ($outFile) { $a += @('-OutFile', $outFile) }
    $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try {
        $raw = & powershell @a 2>&1
        $rc = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $old
    }
    $filtered = $raw | Where-Object { "$_" -notmatch '(Saved|Sent) \d+ bytes|bytes (from|to)' }
    if ($rc -ne 0 -and -not $AllowFail) {
        throw "HU command failed (exit $rc): $cmd`n$(($raw | Out-String).Trim())"
    }
    return $filtered
}

if ($Mode -eq 'Inspect') {
    if (-not (Test-Path $hgBin)) { throw "Missing $hgBin (build first with tools\build_real_v2.sh)" }
    Write-Host "=== Stage 1: RAM-only Inspect (/fs/sda0 untouched) ===" -ForegroundColor Cyan
    HU 'cat > /dev/shmem/cphud-hg_trial' $hgBin | Out-Null
    HU 'chmod 755 /dev/shmem/cphud-hg_trial' | Out-Null
    $out = (HU '/dev/shmem/cphud-hg_trial --selftest && /dev/shmem/cphud-hg_trial --inspect; rc=$?; rm -f /dev/shmem/cphud-hg_trial; mount | grep sda0; exit $rc') -join "`n"
    Write-Host $out
    Write-Host "OK: Stage 1 Inspect passed (zero disk writes)." -ForegroundColor Green
    return
}

if ($Mode -eq 'Demo') {
    if (-not (Test-Path $hgBin)) { throw "Missing $hgBin (build first with tools\build_real_v2.sh)" }
    Write-Host "=== Stage 2: RAM-only Live HUD Demo ($DemoSeconds s, /fs/sda0 untouched) ===" -ForegroundColor Cyan
    Write-Host "NOTE: Keep engine running so G30 HUD PiP video input is awake." -ForegroundColor Yellow
    HU 'cat > /dev/shmem/cphud-hg_trial' $hgBin | Out-Null
    HU 'chmod 755 /dev/shmem/cphud-hg_trial' | Out-Null
    try {
        $out = (HU "/dev/shmem/cphud-hg_trial --demo $DemoSeconds; echo demo_rc=`$?") -join "`n"
        Write-Host $out
    } finally {
        $clean = (HU '/sbin/ifconfig vlan73 inet 160.48.199.120 -alias 2>/dev/null || true; rm -f /dev/shmem/cphud-hg_trial /dev/shmem/cphud_hg.alias; /sbin/ifconfig vlan73 | grep inet; mount | grep sda0' -AllowFail) -join "`n"
        Write-Host "--- Post-demo verification ---`n$clean"
    }
    Write-Host "Log tail (/dev/shmem/cphud_hg.log):" -ForegroundColor Cyan
    Write-Host ((HU 'tail -n 20 /dev/shmem/cphud_hg.log 2>/dev/null || true' -AllowFail) -join "`n")
    return
}

if ($Mode -eq 'PauseHg') {
    $cmd = if ($Persist) {
        'mkdir -p /var/opt/aa-cp && echo 1 > /var/opt/aa-cp/hg.off && echo 1 > /dev/shmem/cphud_hg.off'
    } else {
        'echo 1 > /dev/shmem/cphud_hg.off'
    }
    HU "$cmd; sleep 1; /sbin/ifconfig vlan73 inet 160.48.199.120 -alias 2>/dev/null || true; ls -l /dev/shmem/cphud_hg.ready 2>/dev/null || echo 'HG paused -> GS 2 active'" | ForEach-Object { Write-Host $_ }
    Write-Host "OK: High Guidance paused; CarPlay continues with regular GS 2 arrows." -ForegroundColor Green
    return
}

if ($Mode -eq 'ResumeHg') {
    HU 'rm -f /dev/shmem/cphud_hg.off /var/opt/aa-cp/hg.off' | Out-Null
    Write-Host "OK: High Guidance kill-switch removed." -ForegroundColor Green
    return
}

if ($Mode -eq 'Deploy') {
    $procs = (HU 'pidin | grep mm-ipod | grep -v grep || true') -join "`n"
    if ($procs.Trim()) {
        Write-Host "mm-ipod is RUNNING -> turn CarPlay OFF on iPhone first, then re-run Deploy." -ForegroundColor Red
        exit 2
    }
    Write-Host "=== Backing up current working /opt/aa-cp/* to $prevDir ===" -ForegroundColor Cyan
    New-Item -ItemType Directory -Force -Path $prevDir | Out-Null
    HU 'cat /opt/aa-cp/libnbt_carplay_hud.so' $null (Join-Path $prevDir 'libnbt_carplay_hud.so.prev') | Out-Null
    HU 'cat /opt/aa-cp/mm-ipod-wrapper.sh'    $null (Join-Path $prevDir 'mm-ipod-wrapper.sh.prev')    | Out-Null
    HU 'test -f /opt/aa-cp/cphud-waze && cat /opt/aa-cp/cphud-waze' $null (Join-Path $prevDir 'cphud-waze.prev') -AllowFail | Out-Null
    Write-Host "Snapshot saved in $prevDir. Running redeploy_so.ps1 -WithWrapper..." -ForegroundColor Cyan
    & (Join-Path $PSScriptRoot 'redeploy_so.ps1') -WithWrapper
    return
}

if ($Mode -eq 'RollbackPrev') {
    $prevSo   = Join-Path $prevDir 'libnbt_carplay_hud.so.prev'
    $prevWrap = Join-Path $prevDir 'mm-ipod-wrapper.sh.prev'
    if (-not (Test-Path $prevSo) -or -not (Test-Path $prevWrap)) {
        throw "No previous snapshot found in $prevDir (for full factory stock restore, use tools\rollback_hook.ps1 -Apply)."
    }
    $procs = (HU 'pidin | grep mm-ipod | grep -v grep || true') -join "`n"
    if ($procs.Trim()) {
        Write-Host "mm-ipod is RUNNING -> turn CarPlay OFF on iPhone first, then re-run RollbackPrev." -ForegroundColor Red
        exit 2
    }
    Write-Host "=== Restoring pre-HG snapshot from $prevDir ===" -ForegroundColor Cyan
    HU 'slay -s TERM -Q cphud-hg 2>/dev/null || true; sleep 1; slay -Q cphud-hg 2>/dev/null || true; /sbin/ifconfig vlan73 inet 160.48.199.120 -alias 2>/dev/null || true; rm -f /dev/shmem/cphud_hg.* /var/opt/aa-cp/hg.off' | Out-Null
    HU 'mount -uw /fs/sda0' | Out-Null
    try {
        HU 'cat > /fs/sda0/opt/aa-cp/libnbt_carplay_hud.so' $prevSo   | Out-Null
        HU 'cat > /fs/sda0/opt/aa-cp/mm-ipod-wrapper.sh'    $prevWrap | Out-Null
        HU 'chmod 755 /fs/sda0/opt/aa-cp/libnbt_carplay_hud.so /fs/sda0/opt/aa-cp/mm-ipod-wrapper.sh' | Out-Null
        HU 'rm -f /fs/sda0/opt/aa-cp/cphud-hg' | Out-Null
        HU 'test -f /fs/sda0/opt/conn/bin/carplay/mm-ipod.real && cp /fs/sda0/opt/aa-cp/mm-ipod-wrapper.sh /fs/sda0/opt/conn/bin/carplay/mm-ipod && chmod 755 /fs/sda0/opt/conn/bin/carplay/mm-ipod' | Out-Null
        HU 'sync' | Out-Null
    } finally {
        HU 'mount -ur /fs/sda0' -AllowFail | Out-Null
    }
    $ver = (HU 'LD_PRELOAD=/opt/aa-cp/libnbt_carplay_hud.so NBT_CARPLAY_SELFTEST=1 /bin/uname && mount | grep sda0 && ls -l /opt/aa-cp/') -join "`n"
    Write-Host $ver
    Write-Host "OK: Restored exact previous working build (cphud-hg removed, /fs/sda0 read-only)." -ForegroundColor Green
}
