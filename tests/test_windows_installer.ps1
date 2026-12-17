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
    [IO.File]::WriteAllText($cfg, "[wifi]`r`n")
    Assert-RouteConfig $cfg
    $merged = Join-Path $temp 'merged'
    if (-not (Build-RouteConfig $cfg (Join-Path $root 'hook\iap2_ident.cfgfrag') $merged)) {
        throw 'Build-RouteConfig did not append [ident].'
    }
    if ([IO.File]::ReadAllText($merged) -notmatch '(?m)^\[ident\]$') { throw 'Merged config missing [ident].' }
    if (Build-RouteConfig $merged (Join-Path $root 'hook\iap2_ident.cfgfrag') (Join-Path $temp 'merged2')) {
        throw 'Build-RouteConfig duplicated existing [ident].'
    }
    $crlfSrc = Join-Path $temp 'crlf.txt'
    $lfDst = Join-Path $temp 'lf.txt'
    [IO.File]::WriteAllText($crlfSrc, "line1`r`nline2`r`n")
    Write-LfFile $crlfSrc $lfDst
    if ([IO.File]::ReadAllBytes($lfDst) -contains 13) { throw 'Write-LfFile left CR byte.' }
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
        if ($Command -match '\b(id|hostname|cmp|cksum|rmdir|awk)\b' -or $Command -match '/tmp/') {
            throw "Forbidden non-portable command or /tmp path: $Command"
        }
        if ($Command -eq 'mount') { return $script:mountReport }
        if ($Command -match "^if test -f '(/dev/shmem/cphud[^']+)'[;] then echo PRESENT") {
            if ($fakeFiles.ContainsKey($Matches[1])) { return 'PRESENT' }
            return 'MISSING'
        }
        if ($Command -eq 'echo CPHUD_SSH_OK') {
            if ($script:loginError) { throw 'Authentication refused' }
            return $script:fakeLogin
        }
        if ($Command -eq '/bin/uname -a') { return $script:fakeIdentity }
        if ($Command -eq "test -f '$stockPath' && test -f /opt/conn/lib/carplay/ipod-drvr-iap2.so && test -f '$configPath' && echo CPHUD_FILES_OK") {
            if ($script:filesMissing) { throw 'Missing CarPlay files' }
            return 'CPHUD_FILES_OK'
        }
        if ($OutFile -and $Command -match "^cat '(.+)'$") {
            if (-not $fakeFiles.ContainsKey($Matches[1])) { throw "Unexpected remote file: $Command" }
            [IO.File]::WriteAllBytes($OutFile, $fakeFiles[$Matches[1]])
            return ''
        }
        if ($Command.StartsWith('if test -f ')) { return $script:fakeFlags }
        if ($InFile -and $Command -match "^cat > '(.+)'$") {
            $fakeFiles[$Matches[1]] = [IO.File]::ReadAllBytes($InFile)
            if ($script:corruptTransfer) { $fakeFiles[$Matches[1]] = [byte[]]@(1, 2, 3) }
            return ''
        }
        if ($Command.StartsWith('rm -f /dev/shmem/cphud_stage')) { return '' }
        if ($Command -eq (Get-RemoteSelfTestCommand -Staged)) { return 'QNX' }
        if ($Command -eq (Get-RemoteSelfTestCommand -Dir '/opt/aa-cp')) { return 'QNX' }
        if ($Command -eq (Get-RemoteInstallCommand)) {
            $fakeFiles["$stockPath.real"] = $stock
            $fakeFiles["$configPath.orig"] = $fakeFiles[$configPath]
            $fakeFiles[$stockPath] = $fakeFiles['/dev/shmem/cphud_stage_wrapper.sh']
            $fakeFiles["$installPath/VERSION"] = $fakeFiles['/dev/shmem/cphud_stage_version']
            if ($fakeFiles.ContainsKey('/dev/shmem/cphud_stage_cfg')) {
                $fakeFiles[$configPath] = $fakeFiles['/dev/shmem/cphud_stage_cfg']
            }
            $script:fakeFlags = "REAL`nPAYLOAD`nVERSION`nCFGORIG`nEND"
            return ''
        }
        if ($Command -eq (Get-RemoteUninstallCommand)) {
            $fakeFiles[$stockPath] = $stock
            $script:fakeFlags = 'END'
            return ''
        }
        throw "Unexpected SSH command: $Command"
    }
    function Test-InstallerEndpoint {
        if ($script:endpointError) { throw 'Endpoint unreachable' }
        Write-Host 'ENET connection: OK'
    }
    $script:fakeLogin = "Welcome banner`nCPHUD_SSH_OK"
    $script:fakeIdentity = "Welcome banner`nQNX hu-omap 6.5.0 2012/06/20 OMAP5430 armle"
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
    $script:fakeLogin = 'unexpected'
    Assert-Fails { Confirm-HeadUnitConnection } 'Unexpected SSH login response'
    $script:fakeLogin = 'CPHUD_SSH_OK'
    $script:fakeIdentity = 'QNX hu-jacinto 6.5.0 armle'
    Assert-Fails { Confirm-HeadUnitConnection } 'Connected to hu-jacinto'
    $script:fakeIdentity = 'Linux something 5.15'
    Assert-Fails { Confirm-HeadUnitConnection } 'Expected hu-omap / QNX'
    $script:fakeIdentity = 'QNX hu-omap 6.5.0 armle'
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
    $script:fakeFlags = 'PAYLOAD`nEND'
    if ((Get-InstallationState $temp).Installed) { throw 'Stock with leftover folder was detected as installed.' }
    $wrapper = [IO.File]::ReadAllBytes((Join-Path $root 'hook\mm-ipod-wrapper.sh'))
    $fakeFiles[$stockPath] = $wrapper
    $fakeFiles["$stockPath.real"] = $stock
    $script:fakeFlags = "REAL`nPAYLOAD`nEND"
    $state = Get-InstallationState $temp
    if (-not $state.Installed -or $state.Version -notlike '*version unknown*') { throw 'Legacy detection failed.' }
    $script:fakeFlags = "REAL`nPAYLOAD`nVERSION`nEND"
    $fakeFiles["$installPath/VERSION"] = [Text.Encoding]::ASCII.GetBytes("v0.9.0-beta`n")
    if ((Get-InstallationState $temp).Version -ne 'v0.9.0-beta') { throw 'Version detection failed.' }
    $fakeFiles["$installPath/VERSION"] = [Text.Encoding]::ASCII.GetBytes("not a version`n")
    Assert-Fails { Get-InstallationState $temp } 'VERSION file is invalid'
    $fakeFiles["$stockPath.real"] = [byte[]]@(1, 2, 3)
    Assert-Fails { Get-InstallationState $temp } 'not a valid ARM ELF binary'
    $fakeFiles["$stockPath.real"] = $stock
    $fakeFiles[$stockPath] = [Text.Encoding]::ASCII.GetBytes("#!/bin/sh`necho foreign wrapper`n")
    Assert-Fails { Get-InstallationState $temp } 'Unrecognized mm-ipod wrapper'
    $script:corruptTransfer = $false
    Send-VerifiedFile $cfg '/dev/shmem/test_stage' $temp
    $script:corruptTransfer = $true
    Assert-Fails { Send-VerifiedFile $cfg '/dev/shmem/test_stage' $temp } 'Upload verification failed'
    $script:corruptTransfer = $false

    function Initialize-Connection([string]$Work) { $script:connection = @{} }
    $script:mountReport = '/dev/sda0t179 on /fs/sda0 type qnx6'
    if ((Get-MountReport).Mode -ne 'unknown') { throw 'Missing flags must not imply read-only.' }
    $script:mountReport += ' (rw)'
    Assert-Fails { Confirm-Remount } 'still reports read-write'
    $script:mountReport = "/dev/data on /fs/sda01 type qnx6 (rw)`n/dev/root on /fs/sda0 type qnx6 (ro)"
    if ((Get-MountReport).Mode -ne 'read-only') { throw 'Incorrect mount detection.' }
    $savedProject = $project
    $project = $temp
    $fakeFiles['/dev/shmem/cphud.log'] = [Text.Encoding]::ASCII.GetBytes("sample")
    $fakeFiles['/dev/shmem/cphud_hg.log'] = [byte[]]@()
    $fakeFiles['/dev/shmem/cphud_stage_version'] = [Text.Encoding]::ASCII.GetBytes("excluded")
    $text = (& { Invoke-InstallerAction 'Logs' } 6>&1 | Out-String)
    if (!$text.Contains('Downloaded 1 of 3') -or !$text.Contains('empty') -or !$text.Contains('missing')) { throw $text }
    $archive = Get-ChildItem -LiteralPath $temp -Filter 'CarPlay-HUD-Logs-*.zip'
    $zip = [IO.Compression.ZipFile]::OpenRead($archive.FullName)
    try {
        if ($zip.Entries.Count -ne 2 -or !$zip.GetEntry('mount.txt') -or $zip.GetEntry('cphud.log').Length -ne 6) {
            throw 'Unexpected diagnostic archive contents.'
        }
    } finally { $zip.Dispose() }
    foreach ($name in 'cphud_hg.log','cphud_waze.log') {
        $fakeFiles["/dev/shmem/$name"] = [Text.Encoding]::ASCII.GetBytes('sample')
    }
    $text = (& { Invoke-InstallerAction 'Logs' } 6>&1 | Out-String)
    if (!$text.Contains('Downloaded 3 of 3')) { throw $text }
    foreach ($name in 'cphud.log','cphud_hg.log','cphud_waze.log') { $fakeFiles.Remove("/dev/shmem/$name") }
    $text = (& { Invoke-InstallerAction 'Logs' } 6>&1 | Out-String)
    if (!$text.Contains('Downloaded 0 of 3')) { throw $text }
    $project = $savedProject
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
    # Lowercase confirmation works end-to-end for Install and Uninstall
    # Keep simulated backups out of the real project.
    $project = Join-Path $temp 'simulated'
    New-Item -ItemType Directory -Path $project | Out-Null
    foreach ($rel in @($payload.Values) + @('p0\baseline_hashes.txt','hook\iap2_ident.cfgfrag')) {
        $dst = Join-Path $project $rel
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dst) | Out-Null
        Copy-Item -LiteralPath (Join-Path $root $rel) -Destination $dst
    }
    $script:passwordChoice = 'install'
    $installOut = (& { Invoke-InstallerAction 'Install' } 6>&1 | Out-String)
    $expectedVersion = [IO.File]::ReadAllText((Join-Path $root 'VERSION')).Trim()
    if (-not $installOut.Contains("Installation successful. Installed version: $expectedVersion")) {
        throw "End-to-end simulated install failed: $installOut"
    }
    $script:passwordChoice = 'uninstall'
    $uninstallOut = (& { Invoke-InstallerAction 'Uninstall' } 6>&1 | Out-String)
    if ($uninstallOut -notlike '*Uninstall successful.*') {
        throw "End-to-end simulated uninstall failed: $uninstallOut"
    }
    $project = $savedProject
    $fakeFiles['/opt/conn/lib/carplay/ipod-drvr-iap2.so'] = [Text.Encoding]::ASCII.GetBytes('other-driver')
    Assert-Fails { Invoke-InstallerAction 'Install' } 'Unsupported ipod-drvr-iap2.so (SHA-256:'
    $fakeFiles['/opt/conn/lib/carplay/ipod-drvr-iap2.so'] = $driver
    $fakeFiles[$configPath] = [Text.Encoding]::ASCII.GetBytes("[ident]`nsendmsgs=0x5200`n")
    $script:failureText = ''
    Assert-Fails {
        & { Invoke-InstallerAction 'Install' } 6>&1 | ForEach-Object { $script:failureText += "$_`n" }
    } 'Manual merge required'
    if ($failureText -like '*Ready to install.*') { throw 'Readiness appeared despite failed configuration checks.' }

    # Automatic startup preflight tests: ready (stock), ready (installed), outdated plink, and multi-issue reporting.
    $script:fakePlink = Join-Path $temp 'plink.exe'
    [IO.File]::WriteAllText($script:fakePlink, 'fake')
    $script:plinkPwFileSupported = $true
    function Find-PlinkPath { return $script:fakePlink }
    function Test-PlinkSupportsPwFile([string]$Path) { return $script:plinkPwFileSupported }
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
    $fakeFiles["$installPath/VERSION"] = [Text.Encoding]::ASCII.GetBytes("v0.9.0-beta`n")
    $script:fakeFlags = "REAL`nPAYLOAD`nVERSION`nEND"
    $preOutput = (& { $script:preResult = Invoke-StartupPreflight } 6>&1 | Out-String)
    if (-not $preResult.Ready -or $preOutput -notlike '*Installed version: v0.9.0-beta*' -or
        $preOutput -notlike '*Ready to install (update) or uninstall.*') {
        throw "Startup preflight (installed) failed: $preOutput"
    }
    $script:plinkPwFileSupported = $false
    $preOutput = (& { $script:preResult = Invoke-StartupPreflight } 6>&1 | Out-String)
    if ($preResult.Ready -or $preOutput -notlike '*OUTDATED*') {
        throw "Outdated plink was not caught: $preOutput"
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
