<#
.SYNOPSIS
  Manage optional Waze banner-crop recording on the HU (no USB drive needed).
  Recording is OFF by default. When enabled, cphud-waze saves ~330 KB lossless banner crops (max 60 images,
  guarded by >= 32 MB free space) + index.csv into /var/opt/aa-cp/waze_rec (survives car sleep/reboot)
  or /dev/shmem/waze_rec (RAM-only, auto-cleared on reboot).

.EXAMPLE
  .\tools\waze_rec.ps1 -Status           # read-only: check free space & recorded files
  .\tools\waze_rec.ps1 -Start            # enable persistent recording (/var/opt/aa-cp/waze_rec)
  .\tools\waze_rec.ps1 -Start -Ram       # enable RAM-only recording (/dev/shmem/waze_rec)
  .\tools\waze_rec.ps1 -Pull             # download all captures + logs to p0\waze_rec_<ts>\
  .\tools\waze_rec.ps1 -Pull -Clear      # download and delete captures from HU (turns recording OFF)
  .\tools\waze_rec.ps1 -Clear            # turn recording OFF and delete any recorded files on HU
#>
[CmdletBinding()]
param(
    [switch]$Status,
    [switch]$Start,
    [switch]$Pull,
    [switch]$Clear,
    [switch]$Ram,
    [ValidateSet('omap', 'jacinto')][string]$Board = 'omap'
)
$ErrorActionPreference = 'Stop'
$proj = Split-Path -Parent $PSScriptRoot
$hu   = Join-Path $PSScriptRoot 'hu.ps1'
if (-not (Test-Path $hu)) { $hu = Join-Path (Split-Path -Parent $proj) 'tools\hu.ps1' }

function HU([string]$cmd, [string]$outFile, [switch]$AllowFail) {
    $a = @('-ExecutionPolicy', 'Bypass', '-File', $hu, '-Command', $cmd, '-Board', $Board)
    if ($outFile) { $a += @('-OutFile', $outFile) }
    for ($attempt = 1; $attempt -le 2; $attempt++) {
        $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
        $raw = $null
        try {
            $raw = & powershell @a 2>&1
            $rc = $LASTEXITCODE
        } finally {
            $ErrorActionPreference = $old
        }
        $filtered = $raw | Where-Object { "$_" -notmatch '(Saved|Sent) \d+ bytes|bytes (from|to)' }
        if ($rc -eq 0) {
            return $filtered
        }
        if ($attempt -eq 1) {
            Write-Host "SSH attempt 1 failed (exit $rc) - retrying in 2s..." -ForegroundColor Yellow
            Start-Sleep -Seconds 2
        } else {
            if ($AllowFail) { return $filtered }
            $msg = ($raw | Out-String).Trim()
            throw "HU command failed (exit $rc): $cmd`n$msg"
        }
    }
}

if (-not ($Status -or $Start -or $Pull -or $Clear)) { $Status = $true }
$dir = if ($Ram) { '/dev/shmem/waze_rec' } else { '/var/opt/aa-cp/waze_rec' }

if ($Status) {
    Write-Host "=== HU disk space & Waze recorder status ==="
    HU 'df -k /var /dev/shmem; ls -ld /var/opt/aa-cp/waze_rec /dev/shmem/waze_rec 2>/dev/null || echo "recorder: OFF"; for d in /var/opt/aa-cp/waze_rec /dev/shmem/waze_rec; do [ -d "$d" ] && echo "--- $d ($(ls "$d"/*.ppm 2>/dev/null | wc -l) ppm) ---" && tail -n 10 "$d/index.csv" 2>/dev/null; done'
    return
}

if ($Start) {
    Write-Host "=== Enabling Waze banner recorder in $dir ==="
    HU "df -k $(if ($Ram) { '/dev/shmem' } else { '/var' })"
    HU "mkdir -p $dir && ls -ld $dir"
    Write-Host "OK: Recorder armed ($dir). Go drive with Waze on CarPlay; cphud-waze will capture up to 60 distinct banner crops (~19 MB max, stops automatically if <32 MB free)." -ForegroundColor Green
    Write-Host "When back, run:  powershell -ExecutionPolicy Bypass -File tools\waze_rec.ps1 -Pull -Clear"
    return
}

if ($Pull) {
    $ts = Get-Date -Format 'yyyyMMdd_HHmmss'
    $out = Join-Path $proj ("p0\waze_rec_$ts")
    New-Item -ItemType Directory -Force -Path $out | Out-Null

    $foundDir = ''
    $remotePpmCount = 0
    foreach ($cand in @('/var/opt/aa-cp/waze_rec', '/dev/shmem/waze_rec')) {
        $chk = (HU "if [ -d $cand ]; then echo YES `$(ls $cand/*.ppm 2>/dev/null | wc -l); else echo NO; fi") -join "`n"
        if ($chk -match 'YES\s*(\d+)') {
            $foundDir = $cand
            $remotePpmCount = [int]$Matches[1]
            break
        } elseif ($chk -notmatch 'NO') {
            throw "Unexpected response while probing $cand on HU: $chk (refusing to continue or clear)"
        }
    }

    if ($foundDir) {
        Write-Host "=== Pulling $foundDir ($remotePpmCount ppm) -> $out ==="
        $files = @(HU "ls $foundDir" | ForEach-Object { "$_".Trim() } | Where-Object { $_ -match '^[A-Za-z0-9_.-]+\.(ppm|csv)$' })
        foreach ($fn in $files) {
            $dst = Join-Path $out $fn
            HU "cat $foundDir/$fn" $dst | Out-Null
            if (-not (Test-Path $dst) -or (Get-Item $dst).Length -eq 0) {
                throw "Failed pulling $foundDir/$fn (empty file); refusing to clear HU."
            }
        }
    } else {
        Write-Host "No active waze_rec directory found on HU (still pulling logs)." -ForegroundColor Yellow
    }

    # Always grab logs too (best-effort if log doesn't exist yet)
    HU 'cat /dev/shmem/cphud_waze.log 2>/dev/null || true' (Join-Path $out 'cphud_waze.log') -AllowFail | Out-Null
    HU 'cat /dev/shmem/cphud.log 2>/dev/null || true'      (Join-Path $out 'cphud.log')      -AllowFail | Out-Null

    $ppms = Get-ChildItem $out -Filter '*.ppm' -ErrorAction SilentlyContinue
    if ($foundDir -and $remotePpmCount -gt 0 -and $ppms.Count -lt $remotePpmCount) {
        throw ("Pulled only {0}/{1} banner crops from {2}; refusing to clear HU." -f $ppms.Count, $remotePpmCount, $foundDir)
    }
    Write-Host ("Pulled {0} banner crop(s) into {1}" -f $ppms.Count, $out) -ForegroundColor Green

    # Optional PNG conversion for easy viewing if Pillow is installed
    if ($ppms.Count -gt 0 -and (Get-Command python -ErrorAction SilentlyContinue)) {
        python -c "import glob; from PIL import Image; [Image.open(p).save(p[:-4]+'.png') for p in glob.glob(r'$out\*.ppm')]" 2>$null
    }
}

if ($Clear) {
    Write-Host "=== Stopping Waze recorder & clearing recorded files on HU ==="
    HU 'rm -rf /var/opt/aa-cp/waze_rec /dev/shmem/waze_rec && echo cleared'
    Write-Host "OK: Recorder OFF and cleaned." -ForegroundColor Green
}
