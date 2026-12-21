<#
.SYNOPSIS
  Runs one command on the NBT Evo head unit over SSH (plink), without typing the password.

.DESCRIPTION
  Password is read from %USERPROFILE%\.bmw-hu\root.pw (ACL: current user only).
  Host keys are pinned in %USERPROFILE%\.bmw-hu\hostkey_<ip>.txt; the first
  connection to a board saves its fingerprint (trust on first use). Use
  -ConfirmHostKey to require explicit trust, as the Windows menu installer does.
  Project rule: read-only commands only unless the user explicitly approves a write.

.EXAMPLE
  .\tools\hu.ps1 'uname -a'
  .\tools\hu.ps1 -Board jacinto 'pidin info'
  .\tools\hu.ps1 'cat /fs/sda0/opt/mm/etc/pf_miracast_9873.conf'
  .\tools\hu.ps1 'cat /fs/sda0/opt/conn/lib/libmiracastservice.so' -OutFile .\hu_snapshot\mirror\libmiracastservice.so
  .\tools\hu.ps1 'cat > /tmp/nbt-aad' -InFile .\android_auto\install_v1.8.39\nbt-aad   # upload (a write: needs approval)
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true, Position = 0)][string]$Command,
    [ValidateSet('omap', 'jacinto')][string]$Board = 'omap',
    [string]$OutFile,
    [string]$InFile,
    [int]$TimeoutSec = 60,
    [switch]$DryRun,
    [string]$Target,
    [string]$PasswordFile,
    [ValidateRange(1, 65535)][int]$Port = 22,
    [string]$PlinkPath,
    [string]$HostKeyFile,
    [switch]$ConfirmHostKey,
    [switch]$QuietTransfer,
    [switch]$StreamOutput
)

$ErrorActionPreference = 'Stop'
$boards = @{ omap = '169.254.199.119'; jacinto = '169.254.199.99' }
$cfgDir = Join-Path $env:USERPROFILE '.bmw-hu'
$plink = Join-Path $env:LOCALAPPDATA 'Programs\PuTTY\plink.exe'
if ($PlinkPath) { $plink = $PlinkPath }
if (-not $Target) { $Target = 'root@' + $boards[$Board] }
if (-not $PasswordFile) { $PasswordFile = Join-Path $cfgDir 'root.pw' }
$hostPart = ($Target -split '@')[-1]
$keyFile = Join-Path $cfgDir ('hostkey_{0}.txt' -f ($hostPart -replace '[^A-Za-z0-9.\-]', '_'))
if ($Port -ne 22) {
    $keyFile = Join-Path $cfgDir ('hostkey_{0}_{1}.txt' -f ($hostPart -replace '[^A-Za-z0-9.\-]', '_'), $Port)
}
if ($HostKeyFile) { $keyFile = $HostKeyFile }

foreach ($p in @($plink, $PasswordFile)) {
    if (-not (Test-Path -LiteralPath $p)) { throw "Missing: $p" }
}
if ($InFile) {
    if (-not (Test-Path -LiteralPath $InFile -PathType Leaf)) { throw "Missing: $InFile" }
    $InFile = (Resolve-Path -LiteralPath $InFile).ProviderPath
}

function ConvertTo-WinArg([string]$a) {
    if ($a.Length -gt 0 -and $a -notmatch '[\s"]') { return $a }
    $sb = New-Object System.Text.StringBuilder
    [void]$sb.Append('"')
    $bs = 0
    foreach ($ch in $a.ToCharArray()) {
        if ($ch -eq [char]'\') { $bs++; continue }
        if ($ch -eq [char]'"') {
            [void]$sb.Append((New-Object string ([char]'\'), ($bs * 2 + 1))).Append('"')
        } else {
            if ($bs) { [void]$sb.Append((New-Object string ([char]'\'), $bs)) }
            [void]$sb.Append($ch)
        }
        $bs = 0
    }
    if ($bs) { [void]$sb.Append((New-Object string ([char]'\'), ($bs * 2))) }
    [void]$sb.Append('"')
    return $sb.ToString()
}

function Invoke-Plink([string[]]$argv, [string]$outPath, [int]$timeoutMs, [string]$inPath) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $plink
    $psi.Arguments = (($argv | ForEach-Object { ConvertTo-WinArg $_ }) -join ' ')
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardInput = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $utf8 = New-Object System.Text.UTF8Encoding $false
    $psi.StandardOutputEncoding = $utf8
    $psi.StandardErrorEncoding = $utf8
    $proc = [System.Diagnostics.Process]::Start($psi)
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $errTask = $proc.StandardError.ReadToEndAsync()
    $fs = $null
    if ($outPath) {
        $fs = [System.IO.File]::Create($outPath)
        $outTask = $proc.StandardOutput.BaseStream.CopyToAsync($fs)
    } elseif ($StreamOutput) {
        $outTask = $proc.StandardOutput.ReadLineAsync()
    } else {
        $outTask = $proc.StandardOutput.ReadToEndAsync()
    }
    $inError = $null
    if ($inPath) {
        # Raw bytes to plink's stdin (binary-safe); the remote command reads them, e.g. 'cat > /tmp/file'.
        # A stdin encoding with a byte-order mark would already have written it into the stream.
        if ($proc.StandardInput.Encoding.GetPreamble().Length -gt 0) {
            $inError = 'stdin encoding adds a byte-order mark; upload aborted'
            try { $proc.Kill() } catch { }
        } else {
            $src = [System.IO.File]::OpenRead($inPath)
            try {
                $copyTask = $src.CopyToAsync($proc.StandardInput.BaseStream)
                if (-not $copyTask.Wait($timeoutMs)) {
                    $proc.Kill()
                    throw 'Upload timed out (plink stopped).'
                }
                $proc.StandardInput.BaseStream.Flush()
            } catch {
                $inError = $_.Exception.Message
            } finally {
                $src.Close()
            }
        }
    }
    try { $proc.StandardInput.Close() } catch { }
    if ($StreamOutput -and -not $outPath) {
        while ($timer.ElapsedMilliseconds -lt $timeoutMs) {
            if ($outTask.Wait(100)) {
                if ($null -eq $outTask.Result) { break }
                Write-Host $outTask.Result
                $outTask = $proc.StandardOutput.ReadLineAsync()
            }
        }
    }
    $timedOut = $false
    $remainingMs = [Math]::Max(1, $timeoutMs - [int]$timer.ElapsedMilliseconds)
    if (-not $proc.WaitForExit($remainingMs)) {
        $timedOut = $true
        try { $proc.Kill() } catch { }
    }
    $proc.WaitForExit()
    $outTask.Wait()
    $stdout = $null
    if ($fs) { $fs.Close() } elseif (-not $StreamOutput) { $stdout = $outTask.Result }
    return [pscustomobject]@{
        ExitCode = $proc.ExitCode
        Out      = $stdout
        Err      = $errTask.Result
        TimedOut = $timedOut
        InError  = $inError
    }
}

$baseArgs = @('-ssh', '-batch', '-noagent', '-pwfile', $PasswordFile, '-P', "$Port")

$hostKey = $null
$keyAlreadyCached = $false
if (Test-Path -LiteralPath $keyFile) {
    $savedKey = ([IO.File]::ReadAllText($keyFile)).Trim()
    if ($savedKey -eq 'CACHED') { $keyAlreadyCached = $true }
    elseif ($savedKey) { $hostKey = $savedKey }
}

$connectTarget = $Target
$relay = $null
if (-not $DryRun -and $hostPart -match '^169\.254\.') {
    $upEthIdx = @(Get-NetAdapter -ErrorAction SilentlyContinue |
        Where-Object { $_.Status -eq 'Up' -and $_.InterfaceType -eq 6 -and $_.HardwareInterface } |
        ForEach-Object { $_.ifIndex })
    $ipCandidates = @(Get-NetIPAddress -AddressFamily IPv4 -ErrorAction SilentlyContinue |
        Where-Object { $_.IPAddress -like '169.254.*' -and $_.AddressState -eq 'Preferred' })
    $ethIp = ($ipCandidates | Where-Object { $upEthIdx -contains $_.InterfaceIndex } | Select-Object -First 1).IPAddress
    if (-not $ethIp) { $ethIp = ($ipCandidates | Select-Object -First 1).IPAddress }
    if ($ethIp) {
        if (-not ('CpHudBindRelay' -as [type])) {
            Add-Type -TypeDefinition @"
using System;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Threading.Tasks;
public sealed class CpHudBindRelay : IDisposable {
    private readonly TcpListener _listener;
    public int Port { get; private set; }
    public CpHudBindRelay(string localIp, string remoteIp, int remotePort) {
        _listener = new TcpListener(IPAddress.Loopback, 0);
        _listener.Start();
        Port = ((IPEndPoint)_listener.LocalEndpoint).Port;
        Task.Run(async () => {
            try {
                using (var client = await _listener.AcceptTcpClientAsync().ConfigureAwait(false))
                using (var upstream = new TcpClient(new IPEndPoint(IPAddress.Parse(localIp), 0))) {
                    client.NoDelay = true;
                    upstream.NoDelay = true;
                    await upstream.ConnectAsync(IPAddress.Parse(remoteIp), remotePort).ConfigureAwait(false);
                    var s1 = client.GetStream();
                    var s2 = upstream.GetStream();
                    var t1 = s1.CopyToAsync(s2);
                    var t2 = s2.CopyToAsync(s1);
                    await Task.WhenAny(t1, t2).ConfigureAwait(false);
                }
            } catch { }
            finally { try { _listener.Stop(); } catch { } }
        });
    }
    public void Dispose() { try { _listener.Stop(); } catch { } }
}
"@
        }
        $userPrefix = if ($Target -match '^([^@]+)@') { $Matches[1] + '@' } else { '' }
        $relay = New-Object CpHudBindRelay($ethIp, $hostPart, $Port)
        $baseArgs = @('-ssh', '-batch', '-noagent', '-pwfile', $PasswordFile)
        $baseArgs += @('-P', "$($relay.Port)")
        $connectTarget = "${userPrefix}127.0.0.1"
    }
}

if ($DryRun) {
    $argv = $baseArgs
    if ($hostKey) { $argv += @('-hostkey', $hostKey) }
    $argv += @($Target, $Command)
    Write-Output ('"{0}" {1}' -f $plink, (($argv | ForEach-Object { ConvertTo-WinArg $_ }) -join ' '))
    if ($InFile) { Write-Output ('stdin <- {0} ({1} bytes)' -f $InFile, (Get-Item -LiteralPath $InFile).Length) }
    return
}

if (-not $hostKey -and -not $keyAlreadyCached) {
    # First contact: in -batch mode plink prints the fingerprint and stops before logging in.
    $probe = Invoke-Plink ($baseArgs + @($connectTarget, 'exit')) $null 30000
    $m = [regex]::Match($probe.Err, '(SHA256:[A-Za-z0-9+/=]+|(?:[0-9a-fA-F]{2}:){15}[0-9a-fA-F]{2})')
    $keyParent = Split-Path -Parent $keyFile
    if ($m.Success) {
        $hostKey = $m.Value
        if ($ConfirmHostKey) {
            Write-Host "First connection to ${hostPart}:${Port}. SSH host key: $hostKey"
            Write-Host 'Verify this fingerprint using a trusted source before accepting.'
            if ((Read-Host 'Type TRUST to save this key') -ine 'TRUST') {
                if ($relay) { $relay.Dispose() }
                throw 'SSH host key not accepted. No head-unit files were changed.'
            }
        }
        if ($keyParent) { New-Item -ItemType Directory -Force -Path $keyParent | Out-Null }
        [IO.File]::WriteAllText($keyFile, $hostKey, (New-Object System.Text.UTF8Encoding $false))
        if (-not $QuietTransfer) {
            [Console]::Error.WriteLine("First connection to ${hostPart}: pinned host key $hostKey")
        }
    } elseif ($probe.ExitCode -eq 0) {
        if ($keyParent) { New-Item -ItemType Directory -Force -Path $keyParent | Out-Null }
        [IO.File]::WriteAllText($keyFile, 'CACHED', (New-Object System.Text.UTF8Encoding $false))
    } else {
        if ($relay) { $relay.Dispose() }
        throw ("Could not connect / get host key for {0}:`n{1}" -f $hostPart, $probe.Err.Trim())
    }
    if ($relay) {
        $relay.Dispose()
        $relay = New-Object CpHudBindRelay($ethIp, $hostPart, $Port)
        $baseArgs = @('-ssh', '-batch', '-noagent', '-pwfile', $PasswordFile, '-P', "$($relay.Port)")
    }
}

$argv = $baseArgs
if ($hostKey) { $argv += @('-hostkey', $hostKey) }
$argv += @($connectTarget, $Command)
try {
    $res = Invoke-Plink $argv $OutFile ($TimeoutSec * 1000) $InFile
} finally {
    if ($relay) { $relay.Dispose() }
}

if ($res.Out) { Write-Output $res.Out.TrimEnd("`r", "`n") }
if ($res.Err -and $res.Err.Trim()) {
    [Console]::Error.WriteLine($res.Err.TrimEnd())
    if ($res.Err -match 'Host key does not match') {
        [Console]::Error.WriteLine("Hint: If you connected to a different head unit, delete $keyFile and retry.")
    }
}
if ($OutFile -and -not $QuietTransfer) { [Console]::Error.WriteLine(('Saved {0} bytes to {1}' -f (Get-Item -LiteralPath $OutFile).Length, $OutFile)) }
if ($InFile) {
    if ($res.InError) { [Console]::Error.WriteLine("Upload of $InFile failed: $($res.InError)") }
    elseif (-not $QuietTransfer) { [Console]::Error.WriteLine(('Sent {0} bytes from {1}' -f (Get-Item -LiteralPath $InFile).Length, $InFile)) }
}
if ($res.TimedOut) { [Console]::Error.WriteLine("Timed out after $TimeoutSec s (plink stopped).") }
if ($res.TimedOut -and $res.ExitCode -eq 0) { exit 1 }
if ($res.InError -and $res.ExitCode -eq 0) { exit 1 }
exit $res.ExitCode
