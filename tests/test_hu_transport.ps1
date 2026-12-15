# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# A local fake plink executable exercises byte streams, progress, ports and timeouts. No network.
$ErrorActionPreference = 'Stop'
$hu = Join-Path (Split-Path -Parent $PSScriptRoot) 'tools\hu.ps1'
$temp = Join-Path ([IO.Path]::GetTempPath()) ('cphud-transport-' + [guid]::NewGuid().ToString('N'))
$profileBefore = $env:USERPROFILE
New-Item -ItemType Directory -Path $temp | Out-Null
try {
    $env:USERPROFILE = $temp
    $keys = Join-Path $temp '.bmw-hu'
    New-Item -ItemType Directory -Path $keys | Out-Null
    $keyFile = Join-Path $keys 'hostkey_127.0.0.1_6969.txt'
    $fingerprint = 'SHA256:' + ('A' * 43)
    [IO.File]::WriteAllText($keyFile, $fingerprint)
    $pw = Join-Path $temp 'password'
    [IO.File]::WriteAllText($pw, "fake-password`n")
    $exe = Join-Path $temp 'fake-plink.exe'
    Add-Type -OutputAssembly $exe -OutputType ConsoleApplication -TypeDefinition @'
using System;
using System.IO;
using System.Security.Cryptography;
using System.Threading;
public static class FakePlink {
    public static int Main(string[] args) {
        string command = args[args.Length - 1];
        if (command == "exit") {
            Console.Error.WriteLine("SHA256:" + new string('A', 43));
            return 1;
        }
        int port = Array.IndexOf(args, "-P");
        int key = Array.IndexOf(args, "-hostkey");
        if (port < 0 || args[port + 1] != "6969" || key < 0)
            return 17;
        if (command == "download") {
            byte[] data = new byte[256];
            for (int i = 0; i < data.Length; i++) data[i] = (byte)i;
            Console.OpenStandardOutput().Write(data, 0, data.Length);
        } else if (command == "upload") {
            using (var sha = SHA256.Create())
                Console.WriteLine(BitConverter.ToString(sha.ComputeHash(Console.OpenStandardInput())).Replace("-", ""));
        } else if (command == "progress") {
            Console.WriteLine("[6/7] Self-test OK"); Console.Out.Flush();
            Thread.Sleep(1100);
            Console.WriteLine("[7/7] Verify OK"); Console.Out.Flush();
        } else if (command == "hang") {
            Thread.Sleep(10000);
        } else if (command == "changed-key") {
            Console.Error.WriteLine("Host key does not match pinned key"); return 1;
        } else {
            return 18;
        }
        return 0;
    }
}
'@
    $options = @{
        Target = 'root@127.0.0.1'; Port = 6969; PlinkPath = $exe
        PasswordFile = $pw; QuietTransfer = $true
    }
    $binary = Join-Path $temp 'binary'
    & $hu 'download' -OutFile $binary @options
    if ($LASTEXITCODE -ne 0) { throw 'Download failed.' }
    $bytes = [IO.File]::ReadAllBytes($binary)
    if ($bytes.Length -ne 256 -or $bytes[0] -ne 0 -or $bytes[255] -ne 255) { throw 'Binary download was corrupted.' }
    $actual = & $hu 'upload' -InFile $binary @options
    if ($LASTEXITCODE -ne 0 -or $actual -ne (Get-FileHash -LiteralPath $binary).Hash) { throw 'Binary upload was corrupted.' }
    $times = New-Object 'System.Collections.Generic.List[double]'
    $timer = [Diagnostics.Stopwatch]::StartNew()
    & $hu 'progress' -StreamOutput @options 6>&1 | ForEach-Object { $times.Add($timer.Elapsed.TotalMilliseconds) }
    if ($LASTEXITCODE -ne 0 -or $times.Count -ne 2 -or ($times[1] - $times[0]) -lt 700) {
        throw 'Remote progress was not streamed live.'
    }
    $timer.Restart()
    & $hu 'hang' -TimeoutSec 1 @options
    if ($LASTEXITCODE -eq 0 -or $timer.Elapsed.TotalSeconds -gt 5) { throw 'Command timeout was not enforced.' }
    [IO.File]::WriteAllBytes($binary, (New-Object byte[] (4 * 1024 * 1024)))
    $timer.Restart()
    & $hu 'hang' -InFile $binary -TimeoutSec 1 @options
    if ($LASTEXITCODE -eq 0 -or $timer.Elapsed.TotalSeconds -gt 5) { throw 'Upload timeout was not enforced.' }
    & $hu 'changed-key' @options
    if ($LASTEXITCODE -eq 0 -or [IO.File]::ReadAllText($keyFile) -ne $fingerprint) {
        throw 'Changed key was accepted or overwritten.'
    }
    Remove-Item -LiteralPath $keyFile
    function Read-Host { return 'DECLINE' }
    $rejected = $false
    try { & $hu 'download' -ConfirmHostKey @options }
    catch {
        if ("$_" -notlike '*host key not accepted*') { throw }
        $rejected = $true
    }
    if (-not $rejected -or (Test-Path -LiteralPath $keyFile)) { throw 'Unapproved host key was pinned.' }
    $sessionKey = Join-Path $temp 'fresh_session_key.txt'
    & $hu 'download' -OutFile $binary -HostKeyFile $sessionKey @options
    if ($LASTEXITCODE -ne 0 -or (Test-Path -LiteralPath $keyFile) -or
        ([IO.File]::ReadAllText($sessionKey)).Trim() -ne $fingerprint) {
        throw 'Fresh session HostKeyFile failed or wrote to persistent .bmw-hu.'
    }
    Write-Host 'SSH transport tests passed (expected timeout/key errors above).'
} finally {
    $env:USERPROFILE = $profileBefore
    Remove-Item -LiteralPath $temp -Recurse -Force
}
