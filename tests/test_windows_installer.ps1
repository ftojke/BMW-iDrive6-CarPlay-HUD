# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $root 'tools\windows_installer.ps1')
$temp = Join-Path ([IO.Path]::GetTempPath()) ('cphud-tests-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $temp | Out-Null
$originalProfile = $env:USERPROFILE

function Assert-Fails([scriptblock]$Run, [string]$Expected) {
    try { & $Run } catch {
        if ("$_" -notlike "*$Expected*") { throw "Unexpected error: $_" }
        return
    }
    throw "Expected error containing: $Expected"
}

try {
    $private = Join-Path $temp 'private'
    New-PrivateDirectory $private
    if (-not (Get-Acl -LiteralPath $private).AreAccessRulesProtected) { throw 'Private directory inherits permissions.' }
    foreach ($file in @('tools\windows_installer.ps1', 'tools\hu.ps1')) {
        $tokens = $null
        $parseErrors = $null
        $null = [Management.Automation.Language.Parser]::ParseFile(
            (Join-Path $root $file), [ref]$tokens, [ref]$parseErrors)
        if ($parseErrors) { throw ($parseErrors | Out-String) }
    }
    $cfg = Join-Path $temp 'config'
    [IO.File]::WriteAllText($cfg, "[wifi]`n")
    Assert-RouteConfig $cfg
    [IO.File]::WriteAllText($cfg, "[ident]`nsendmsgs=0x5200,0x5203`nrecvmsgs=0x5201,0x5202,0x5204`n")
    Assert-RouteConfig $cfg
    [IO.File]::WriteAllText($cfg, "[ident]`nsendmsgs=0x5200`nrecvmsgs=0x5201`n")
    Assert-Fails { Assert-RouteConfig $cfg } 'Manual merge required'
    [IO.File]::WriteAllText($cfg, "[ident]`n[ident]`n")
    Assert-Fails { Assert-RouteConfig $cfg } 'Duplicate'

    $script:securePrompts = 0
    $script:sessionPassword = $null
    function Read-Host([string]$Prompt, [switch]$AsSecureString) {
        if ($AsSecureString) {
            $script:securePrompts++
            return (ConvertTo-SecureString 'test-only-custom' -AsPlainText -Force)
        }
        return $script:passwordChoice
    }
    $entered = Get-InstallerCredential $private
    if ($securePrompts -ne 1 -or [IO.File]::ReadAllText($entered) -ne "test-only-custom`n") {
        throw 'Manual SSH password entry failed.'
    }
    $reused = Get-InstallerCredential $private
    if ($securePrompts -ne 1 -or [IO.File]::ReadAllText($reused) -ne "test-only-custom`n") {
        throw 'Session SSH password was not reused without re-prompting.'
    }
    $explicitFile = Join-Path $temp 'explicit.pw'
    [IO.File]::WriteAllText($explicitFile, "test-only-file`n")
    $script:PasswordFile = $explicitFile
    if ((Get-InstallerCredential $private) -ne $explicitFile) { throw 'Explicit password file was ignored.' }
    $script:PasswordFile = $null
    $script:sessionPassword = $null

    $listener = New-Object Net.Sockets.TcpListener ([Net.IPAddress]::Loopback), 0
    $listener.Start()
    $script:ComputerName = '127.0.0.1'
    $script:Port = $listener.LocalEndpoint.Port
    try {
        $messages = (& { Test-InstallerEndpoint } 6>&1 | Out-String)
        if ($messages -notlike '*ENET connection: NOT VERIFIED (local SSH tunnel)*' -or
            $messages -notlike '*SSH tunnel endpoint: OK*' -or $messages -like '*ENET connection: OK*') {
            throw 'Tunnel connectivity was not verified honestly.'
        }
    } finally { $listener.Stop() }
    Assert-Fails { Test-InstallerEndpoint } 'Cannot verify connection'

    # Fake only the SSH boundary. Any unexpected remote command fails the test.
    $fakeFiles = @{}
    function Invoke-HU([string]$Command, [string]$InFile, [string]$OutFile) {
        if ($Command -eq 'id -u') {
            if ($script:loginError) { throw 'Authentication refused' }
            return $script:fakeUid
        }
        if ($Command -eq 'uname -s && hostname') { return $script:fakeIdentity }
        if ($Command -eq "test -s '$stockPath' && test -s /opt/conn/lib/carplay/ipod-drvr-iap2.so && test -s '$configPath'") {
            if ($script:filesMissing) { throw 'Missing CarPlay files' }
            return ''
        }
        if ($OutFile -and $Command -match "^cat '(.+)'$") {
            if (-not $fakeFiles.ContainsKey($Matches[1])) { throw "Unexpected remote file: $Command" }
            [IO.File]::WriteAllBytes($OutFile, $fakeFiles[$Matches[1]])
            return ''
        }
        if ($Command.StartsWith('if test -f ')) { return $script:fakeFlags }
        if ($Command.StartsWith('test -s ')) { return '' }
        if ($Command -eq "cat '$installPath/VERSION'") { return $script:fakeVersion }
        if ($InFile -and $Command.StartsWith('umask 077; cat > ')) {
            $fakeFiles['/staged'] = [IO.File]::ReadAllBytes($InFile)
            if ($script:corruptTransfer) { $fakeFiles['/staged'] = [byte[]]@(1, 2, 3) }
            return ''
        }
        throw "Unexpected SSH command: $Command"
    }
    function Test-InstallerEndpoint {
        if ($script:endpointError) { throw 'Endpoint unreachable' }
        Write-Host 'ENET connection: OK'
    }
    $script:fakeUid = '0'
    $script:fakeIdentity = "QNX`nhu-omap"
    $messages = (& { Confirm-HeadUnitConnection } 6>&1 | Out-String)
    foreach ($expected in @('ENET connection: OK', 'SSH login: OK', 'Head unit: hu-omap / QNX', 'CarPlay files: OK')) {
        if (-not $messages.Contains($expected)) { throw "Missing preflight status: $expected" }
    }
    $script:endpointError = $true
    Assert-Fails { Confirm-HeadUnitConnection } 'Endpoint unreachable'
    $script:endpointError = $false
    $script:loginError = $true
    $script:failureText = ''
    Assert-Fails { & { Confirm-HeadUnitConnection } 6>&1 | ForEach-Object { $script:failureText += "$_`n" } } 'Authentication refused'
    if ($failureText -notlike '*SSH login: FAILED*' -or $failureText -like '*SSH login: OK*' -or
        $failureText -like '*CarPlay files: OK*') { throw 'Login failure reported a later check as OK.' }
    $script:loginError = $false
    $script:fakeUid = '1000'
    Assert-Fails { Confirm-HeadUnitConnection } 'Expected root'
    $script:fakeUid = '0'
    foreach ($identity in @("QNX`nhu-jacinto", "Linux`nhu-omap")) {
        $script:fakeIdentity = $identity
        Assert-Fails { Confirm-HeadUnitConnection } 'Expected hu-omap / QNX'
    }
    $script:fakeIdentity = "QNX`nhu-omap"
    $script:filesMissing = $true
    Assert-Fails { Confirm-HeadUnitConnection } 'Missing CarPlay files'
    $script:filesMissing = $false
    $stock = New-Object byte[] 24
    $stock[0] = 0x7F; $stock[1] = 0x45; $stock[2] = 0x4C; $stock[3] = 0x46; $stock[4] = 1; $stock[18] = 0x28
    $driver = [Text.Encoding]::ASCII.GetBytes('driver-iap2-baseline')
    $script:driverTestHash = [BitConverter]::ToString(
        [Security.Cryptography.SHA256]::Create().ComputeHash($driver)).Replace('-', '')
    function Get-Baseline([string]$Name) { return $script:driverTestHash }
    $fakeFiles[$stockPath] = $stock
    $script:fakeFlags = 'END'
    if ((Get-InstallationState $temp).Installed) { throw 'Stock was detected as installed.' }
    $wrapper = [IO.File]::ReadAllBytes((Join-Path $root 'hook\mm-ipod-wrapper.sh'))
    $fakeFiles[$stockPath] = $wrapper
    $fakeFiles["$stockPath.real"] = $stock
    $fakeFiles["$installPath/mm-ipod-wrapper.sh"] = $wrapper
    $script:fakeFlags = "REAL`nPAYLOAD`nEND"
    $state = Get-InstallationState $temp
    if (-not $state.Installed -or $state.Version -notlike '*version unknown*') { throw 'Legacy detection failed.' }
    $script:fakeFlags = "REAL`nPAYLOAD`nVERSION`nEND"
    $script:fakeVersion = 'v0.9.0-beta'
    if ((Get-InstallationState $temp).Version -ne 'v0.9.0-beta') { throw 'Version detection failed.' }
    $script:fakeVersion = 'not a version'
    Assert-Fails { Get-InstallationState $temp } 'VERSION file is invalid'
    $fakeFiles["$stockPath.real"] = [byte[]]@(1, 2, 3)
    Assert-Fails { Get-InstallationState $temp } 'not a valid ARM ELF binary'
    $fakeFiles["$stockPath.real"] = $stock
    $fakeFiles[$stockPath] = $stock
    Assert-Fails { Get-InstallationState $temp } 'differs from the installed wrapper'
    $script:corruptTransfer = $false
    Send-VerifiedFile $cfg '/staged' $temp
    $script:corruptTransfer = $true
    Assert-Fails { Send-VerifiedFile $cfg '/staged' $temp } 'Upload verification failed'

    function Initialize-Connection([string]$Work) { $script:connection = @{} }
    $fakeFiles[$stockPath] = $stock
    $fakeFiles['/opt/conn/lib/carplay/ipod-drvr-iap2.so'] = $driver
    $fakeFiles[$configPath] = [Text.Encoding]::ASCII.GetBytes("[wifi]`n")
    $script:fakeFlags = 'END'
    $script:passwordChoice = 'CANCEL'
    $messages = (& { Invoke-InstallerAction 'Install' } 6>&1 | Out-String)
    if ($messages -notlike '*Ready to install.*' -or
        $messages -notlike '*Cancelled. No head-unit files changed.*') {
        throw 'Installer did not print readiness after passing preflight, or ignored cancellation.'
    }
    $fakeFiles['/opt/conn/lib/carplay/ipod-drvr-iap2.so'] = [Text.Encoding]::ASCII.GetBytes('other-driver')
    Assert-Fails { Invoke-InstallerAction 'Install' } 'Unsupported ipod-drvr-iap2.so (SHA-256:'
    $fakeFiles['/opt/conn/lib/carplay/ipod-drvr-iap2.so'] = $driver
    $fakeFiles[$configPath] = [Text.Encoding]::ASCII.GetBytes("[ident]`nsendmsgs=0x5200`n")
    $script:failureText = ''
    Assert-Fails {
        & { Invoke-InstallerAction 'Install' } 6>&1 | ForEach-Object { $script:failureText += "$_`n" }
    } 'Manual merge required'
    if ($failureText -like '*Ready to install.*') { throw 'Readiness appeared despite failed configuration checks.' }

    # Automatic startup preflight tests: ready (stock), ready (installed), and multi-issue reporting.
    $script:fakePlink = Join-Path $temp 'plink.exe'
    [IO.File]::WriteAllText($script:fakePlink, 'fake')
    function Find-PlinkPath { return $script:fakePlink }
    $fakeFiles[$stockPath] = $stock
    $fakeFiles['/opt/conn/lib/carplay/ipod-drvr-iap2.so'] = $driver
    $fakeFiles[$configPath] = [Text.Encoding]::ASCII.GetBytes("[wifi]`n")
    $script:fakeFlags = 'END'
    $script:endpointError = $false
    $script:sessionPassword = $null
    $preResult = $null
    $preOutput = (& { $script:preResult = Invoke-StartupPreflight } 6>&1 | Out-String)
    if (-not $preResult.Ready -or $preResult.Issues.Count -ne 0 -or
        $preOutput -notlike '*SSH client (PuTTY plink): OK*' -or
        $preOutput -notlike '*Default / Stock (not installed)*' -or
        $preOutput -notlike '*Ready to install.*') {
        throw "Startup preflight (stock) failed: $preOutput"
    }
    $fakeFiles[$stockPath] = $wrapper
    $fakeFiles["$stockPath.real"] = $stock
    $fakeFiles["$installPath/mm-ipod-wrapper.sh"] = $wrapper
    $script:fakeFlags = "REAL`nPAYLOAD`nVERSION`nEND"
    $script:fakeVersion = 'v0.9.0-beta'
    $preOutput = (& { $script:preResult = Invoke-StartupPreflight } 6>&1 | Out-String)
    if (-not $preResult.Ready -or $preOutput -notlike '*Installed version: v0.9.0-beta*' -or
        $preOutput -notlike '*Ready to install (update) or uninstall.*') {
        throw "Startup preflight (installed) failed: $preOutput"
    }
    $script:fakePlink = $null
    $script:endpointError = $true
    $preOutput = (& { $script:preResult = Invoke-StartupPreflight } 6>&1 | Out-String)
    if ($preResult.Ready -or $preResult.Issues.Count -lt 2 -or
        $preOutput -notlike '*Issues found:*' -or
        $preOutput -notlike '*PuTTY plink.exe*' -or
        $preOutput -notlike '*Endpoint unreachable*') {
        throw "Startup preflight did not report all blocking issues: $preOutput"
    }
    Write-Host 'Windows installer tests passed.'
} finally {
    $env:USERPROFILE = $originalProfile
    Remove-Item -LiteralPath $temp -Recurse -Force
}
