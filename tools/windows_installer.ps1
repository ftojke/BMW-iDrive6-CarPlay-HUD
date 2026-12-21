# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
[CmdletBinding()]
param(
    [ValidateSet('Menu', 'Install', 'Uninstall', 'Check', 'Logs')][string]$Action = 'Menu',
    [string]$ComputerName,
    [ValidateRange(1, 65535)][int]$Port = 22,
    [string]$PasswordFile,
    [string]$PlinkPath
)

$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
$transport = Join-Path $PSScriptRoot 'hu.ps1'
$connection = @{}
$AutoConnectionReady = $false
$sessionPassword = $null
$sessionHostKey = $null
$stockPath = '/fs/sda0/opt/conn/bin/carplay/mm-ipod'
$configPath = '/var/opt/conn/carplay/iap2_Wifi.cfg'
$installPath = '/fs/sda0/opt/aa-cp'
$stageFiles = @(
    '/dev/shmem/cphud_stage.so',
    '/dev/shmem/cphud_stage_waze',
    '/dev/shmem/cphud_stage_hg',
    '/dev/shmem/cphud_stage_wrapper.sh',
    '/dev/shmem/cphud_stage_version',
    '/dev/shmem/cphud_stage_cfg'
)
$payload = [ordered]@{
    'libnbt_carplay_hud.so' = 'build\libnbt_carplay_hud_real.so'
    'cphud-waze' = 'build\cphud-waze'
    'cphud-hg' = 'build\cphud-hg'
    'mm-ipod-wrapper.sh' = 'hook\mm-ipod-wrapper.sh'
    'iap2_ident.cfgfrag' = 'hook\iap2_ident.cfgfrag'
    'VERSION' = 'VERSION'
}

function New-PrivateDirectory([string]$Path) {
    $directory = New-Item -ItemType Directory -Path $Path
    $acl = New-Object Security.AccessControl.DirectorySecurity
    $acl.SetAccessRuleProtection($true, $false)
    $sid = [Security.Principal.WindowsIdentity]::GetCurrent().User
    $rule = New-Object Security.AccessControl.FileSystemAccessRule(
        $sid, 'FullControl', 'ContainerInherit,ObjectInherit', 'None', 'Allow')
    $acl.AddAccessRule($rule)
    Set-Acl -LiteralPath $directory.FullName -AclObject $acl
}

function Find-PlinkPath {
    if ($script:PlinkPath -and (Test-Path -LiteralPath $script:PlinkPath -PathType Leaf)) {
        return $script:PlinkPath
    }
    $candidates = @(
        (Join-Path $PSScriptRoot 'plink.exe'),
        (Join-Path $env:LOCALAPPDATA 'Programs\PuTTY\plink.exe'),
        (Join-Path $env:ProgramFiles 'PuTTY\plink.exe')
    )
    if (${env:ProgramFiles(x86)}) {
        $candidates += (Join-Path ${env:ProgramFiles(x86)} 'PuTTY\plink.exe')
    }
    $found = Get-Command plink.exe -ErrorAction SilentlyContinue
    if ($found) { $candidates += $found.Source }
    return ($candidates | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1)
}

function Test-PlinkSupportsPwFile([string]$Path) {
    $old = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $help = (& $Path --help 2>&1 | Out-String)
        return ($help -match '-pwfile')
    } catch {
        return $false
    } finally {
        $ErrorActionPreference = $old
    }
}

function Write-SecurePasswordFile([Security.SecureString]$Secret, [string]$Path) {
    $ptr = [Runtime.InteropServices.Marshal]::SecureStringToBSTR($Secret)
    try {
        $plain = [Runtime.InteropServices.Marshal]::PtrToStringBSTR($ptr)
        if ($plain -match "[`r`n]") { throw 'Password must be a single line.' }
        [IO.File]::WriteAllText($Path, $plain + "`n", (New-Object Text.UTF8Encoding $false))
    } finally {
        [Runtime.InteropServices.Marshal]::ZeroFreeBSTR($ptr)
        $plain = $null
    }
}

function Get-InstallerCredential([string]$Work) {
    if ($PasswordFile) {
        if (-not (Test-Path -LiteralPath $PasswordFile -PathType Leaf)) {
            throw "Password file not found: $PasswordFile"
        }
        return $PasswordFile
    }
    $credential = Join-Path $Work 'root.pw'
    if ($script:sessionPassword) {
        Write-SecurePasswordFile $script:sessionPassword $credential
        return $credential
    }
    $secret = Read-Host 'Enter SSH password' -AsSecureString
    Write-SecurePasswordFile $secret $credential
    $script:sessionPassword = $secret
    return $credential
}

function Initialize-Connection([string]$Work) {
    $script:PlinkPath = Find-PlinkPath
    if (-not $script:PlinkPath) {
        throw 'PuTTY plink.exe is required. Install current PuTTY from https://www.putty.org/ or put plink.exe in tools\.'
    }
    if (-not (Test-PlinkSupportsPwFile $script:PlinkPath)) {
        throw "Installed PuTTY plink.exe ($($script:PlinkPath)) is outdated (missing -pwfile). Install PuTTY 0.77+ from https://www.putty.org/."
    }
    if (-not $script:ComputerName) {
        $address = Read-Host 'Head unit address [169.254.199.119] (use 127.0.0.1 for a local SSH tunnel)'
        if (-not $address) { $address = '169.254.199.119' }
        $script:ComputerName = $address
        $portText = Read-Host "SSH port [$Port]"
        if ($portText) {
            $number = 0
            if (-not [int]::TryParse($portText, [ref]$number) -or $number -lt 1 -or $number -gt 65535) {
                throw 'SSH port must be between 1 and 65535.'
            }
            $script:Port = $number
        }
    }
    $parsedIp = $null
    if (-not [Net.IPAddress]::TryParse($ComputerName, [ref]$parsedIp) -or
        $parsedIp.AddressFamily -ne [Net.Sockets.AddressFamily]::InterNetwork) {
        throw 'Enter an IPv4 address, not a username, hostname or command.'
    }
    $credential = Get-InstallerCredential $Work
    $keyFile = Join-Path $Work 'session_hostkey.txt'
    if ($script:sessionHostKey) {
        [IO.File]::WriteAllText($keyFile, $script:sessionHostKey, (New-Object Text.UTF8Encoding $false))
    }
    $script:connection = @{
        Target = "root@$ComputerName"
        Port = $script:Port
        PasswordFile = $credential
        PlinkPath = $script:PlinkPath
        HostKeyFile = $keyFile
        QuietTransfer = $true
    }
}

function Test-InstallerEndpoint {
    $client = New-Object Net.Sockets.TcpClient
    try {
        # Match hu.ps1's source binding, preferring an active hardware Ethernet interface.
        if ($ComputerName -like '169.254.*') {
            $upEthIdx = @(Get-NetAdapter -ErrorAction SilentlyContinue |
                Where-Object { $_.Status -eq 'Up' -and $_.InterfaceType -eq 6 -and $_.HardwareInterface } |
                ForEach-Object { $_.ifIndex })
            $ipCandidates = @(Get-NetIPAddress -AddressFamily IPv4 -ErrorAction SilentlyContinue |
                Where-Object { $_.IPAddress -like '169.254.*' -and $_.AddressState -eq 'Preferred' })
            $localIp = ($ipCandidates | Where-Object { $upEthIdx -contains $_.InterfaceIndex } | Select-Object -First 1).IPAddress
            if (-not $localIp) { $localIp = ($ipCandidates | Select-Object -First 1).IPAddress }
            if ($localIp) {
                $client.Client.Bind((New-Object Net.IPEndPoint ([Net.IPAddress]::Parse($localIp)), 0))
            }
        }
        $task = $client.ConnectAsync($ComputerName, $Port)
        if (-not $task.Wait(3000)) { throw 'Connection timed out after 3 seconds.' }
        $localAddress = $client.Client.LocalEndPoint.Address
        if ([Net.IPAddress]::IsLoopback([Net.IPAddress]::Parse($ComputerName))) {
            Write-Host 'ENET connection: NOT VERIFIED (local SSH tunnel)'
            Write-Host "SSH tunnel endpoint: OK (${ComputerName}:${Port})"
        } else {
            $ip = Get-NetIPAddress -AddressFamily IPv4 -IPAddress $localAddress.IPAddressToString -ErrorAction SilentlyContinue |
                Select-Object -First 1
            $adapter = if ($ip) {
                Get-NetAdapter -ErrorAction SilentlyContinue | Where-Object { $_.ifIndex -eq $ip.InterfaceIndex } |
                    Select-Object -First 1
            } else { $null }
            if ($adapter -and $adapter.InterfaceType -eq 6 -and $adapter.HardwareInterface -and $adapter.Status -eq 'Up') {
                Write-Host "ENET connection: OK ($($adapter.Name), ${ComputerName}:${Port})"
            } else {
                Write-Host 'ENET connection: NOT VERIFIED (connection is not through a physical Ethernet adapter)'
                Write-Host "SSH endpoint: OK (${ComputerName}:${Port})"
            }
        }
    } catch {
        $detail = $_.Exception
        while ($detail.InnerException) { $detail = $detail.InnerException }
        Write-Host 'ENET / SSH endpoint connection: FAILED' -ForegroundColor Red
        throw "Cannot verify connection to ${ComputerName}:${Port}. Check ENET, ignition, adapter settings and any SSH tunnel. ($($detail.Message))"
    } finally {
        $client.Close()
    }
}

function Invoke-StartupPreflight {
    $issues = New-Object 'System.Collections.Generic.List[string]'
    $work = Join-Path ([IO.Path]::GetTempPath()) ('cphud-pre-' + [guid]::NewGuid().ToString('N'))
    $state = $null
    $connected = $false
    $savedComputerName = $script:ComputerName
    if (-not $script:ComputerName) { $script:ComputerName = '169.254.199.119' }
    Write-Host "`nRunning automatic pre-installation checks...`n"
    try {
        New-PrivateDirectory $work

        # 1. SSH client (PuTTY plink.exe + -pwfile support)
        $plink = Find-PlinkPath
        $plinkOk = $false
        if ($plink) {
            if (Test-PlinkSupportsPwFile $plink) {
                $script:PlinkPath = $plink
                $plinkOk = $true
                Write-Host "SSH client (PuTTY plink): OK ($plink)"
            } else {
                Write-Host "SSH client (PuTTY plink): OUTDATED ($plink)" -ForegroundColor Red
                $issues.Add("Installed PuTTY plink.exe ($plink) is too old (missing -pwfile). Install PuTTY 0.77+ from https://www.putty.org/.")
            }
        } else {
            Write-Host 'SSH client (PuTTY plink): MISSING' -ForegroundColor Red
            $issues.Add('PuTTY plink.exe is not installed. Install PuTTY from https://www.putty.org/ or place plink.exe in tools\.')
        }

        # 2. Local package files
        $missingFiles = @()
        foreach ($path in $payload.Values) {
            if (-not (Test-Path -LiteralPath (Join-Path $project $path) -PathType Leaf)) {
                $missingFiles += $path
            }
        }
        $pkgVersion = $null
        if ($missingFiles.Count -eq 0) {
            $pkgVersion = [IO.File]::ReadAllText((Join-Path $project 'VERSION')).Trim()
            if ($pkgVersion -notmatch '^v[0-9]+\.[0-9]+\.[0-9]+(?:-[A-Za-z0-9.-]+)?$') {
                Write-Host 'Package files: FAILED (invalid VERSION)' -ForegroundColor Red
                $issues.Add('Package VERSION file is invalid.')
            } else {
                Write-Host "Package files: OK ($pkgVersion)"
            }
        } else {
            Write-Host 'Package files: MISSING' -ForegroundColor Red
            $issues.Add('Missing installer files: ' + ($missingFiles -join ', ') + '. Extract ALL files from the ZIP archive.')
        }

        # 3. ENET / SSH endpoint reachability
        $endpointOk = $false
        try {
            Test-InstallerEndpoint
            $endpointOk = $true
        } catch {
            $issues.Add($_.Exception.Message)
        }

        # 4. Remote SSH checks (uses ONLY ksh builtins + /bin/uname + /bin/cat)
        if ($plinkOk -and $endpointOk) {
            $credential = $null
            try {
                $credential = Get-InstallerCredential $work
            } catch {
                $issues.Add($_.Exception.Message)
            }
            if ($credential) {
                $keyFile = Join-Path $work 'session_hostkey.txt'
                if ($script:sessionHostKey) {
                    [IO.File]::WriteAllText($keyFile, $script:sessionHostKey, (New-Object Text.UTF8Encoding $false))
                }
                $script:connection = @{
                    Target = "root@$($script:ComputerName)"
                    Port = $script:Port
                    PasswordFile = $credential
                    PlinkPath = $plink
                    HostKeyFile = $keyFile
                    QuietTransfer = $true
                }
                $loginOk = $false
                try {
                    $login = Invoke-HU 'echo CPHUD_SSH_OK'
                    if ($login -notmatch '(?m)^CPHUD_SSH_OK$') { throw 'Unexpected SSH login response.' }
                    Write-Host 'SSH login: OK'
                    $loginOk = $true
                    $connected = $true
                } catch {
                    Write-Host 'SSH login: FAILED' -ForegroundColor Red
                    $script:sessionPassword = $null
                    $script:sessionHostKey = $null
                    $issues.Add("SSH login failed: $($_.Exception.Message)")
                }

                if ($loginOk) {
                    $headUnitOk = $false
                    try {
                        $identity = Invoke-HU '/bin/uname -a'
                        if ($identity -match 'hu-jacinto') {
                            throw 'Connected to hu-jacinto (169.254.199.99) instead of hu-omap. Connect to 169.254.199.119 (hu-omap).'
                        }
                        if ($identity -notmatch '(?m)^QNX\s+hu-omap\b') {
                            throw 'Expected hu-omap / QNX. The SSH endpoint may reach another board or system.'
                        }
                        Write-Host 'Head unit: hu-omap / QNX'
                        $headUnitOk = $true
                    } catch {
                        Write-Host 'Head unit: FAILED (expected hu-omap / QNX)' -ForegroundColor Red
                        $issues.Add($_.Exception.Message)
                    }

                    $carplayOk = $false
                    if ($headUnitOk) {
                        try {
                            $probe = Invoke-HU "test -f '$stockPath' && test -f /opt/conn/lib/carplay/ipod-drvr-iap2.so && test -f '$configPath' && echo CPHUD_FILES_OK"
                            if ($probe -notmatch '(?m)^CPHUD_FILES_OK$') { throw 'Missing CarPlay files' }
                            Write-Host 'CarPlay files: OK'
                            $carplayOk = $true
                        } catch {
                            Write-Host 'CarPlay files: FAILED' -ForegroundColor Red
                            $issues.Add('Required CarPlay files (mm-ipod, ipod-drvr-iap2.so, iap2_Wifi.cfg) were not found on the head unit.')
                        }
                    }

                    if ($carplayOk) {
                        try {
                            Receive-HUFile '/opt/conn/lib/carplay/ipod-drvr-iap2.so' (Join-Path $work 'driver')
                            $driverHash = (Get-FileHash -LiteralPath (Join-Path $work 'driver') -Algorithm SHA256).Hash
                            if ($driverHash -ne (Get-Baseline 'ipod-drvr-iap2.so')) {
                                throw "Unsupported ipod-drvr-iap2.so (SHA-256: $driverHash). The hook requires a matching ipod-drvr-iap2.so binary."
                            }
                            Write-Host 'iAP2 driver (ipod-drvr-iap2.so): OK'
                        } catch {
                            Write-Host 'iAP2 driver (ipod-drvr-iap2.so): FAILED' -ForegroundColor Red
                            $issues.Add($_.Exception.Message)
                        }

                        try {
                            $state = Get-InstallationState $work
                            if ($state.Installed) {
                                Write-Host ("Installed version: " + $state.Version)
                            } else {
                                Write-Host 'Installed version: Default / Stock (not installed)'
                            }
                        } catch {
                            Write-Host 'Installed version: ERROR' -ForegroundColor Red
                            $issues.Add($_.Exception.Message)
                        }

                        try {
                            Receive-HUFile $configPath (Join-Path $work 'iap2_Wifi.cfg')
                            Assert-RouteConfig (Join-Path $work 'iap2_Wifi.cfg')
                        } catch {
                            $issues.Add($_.Exception.Message)
                        }
                    }
                }
            }
        }

        Write-Host ''
        if ($issues.Count -eq 0) {
            $script:AutoConnectionReady = $true
            if ($state -and $state.Installed) {
                Write-Host 'Ready to install (update) or uninstall.' -ForegroundColor Green
            } else {
                Write-Host 'Ready to install.' -ForegroundColor Green
            }
        } else {
            $script:AutoConnectionReady = $false
            if (-not $connected -and -not $savedComputerName) {
                $script:ComputerName = $null
            }
            Write-Host 'Issues found:' -ForegroundColor Red
            foreach ($issue in $issues) {
                Write-Host "  - $issue" -ForegroundColor Red
            }
        }
        return [pscustomobject]@{
            Ready = ($issues.Count -eq 0)
            Issues = @($issues)
            State = $state
            Connected = $connected
        }
    } finally {
        if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
        $script:connection = @{}
    }
}

function Confirm-HeadUnitConnection {
    Test-InstallerEndpoint
    try {
        $login = Invoke-HU 'echo CPHUD_SSH_OK'
        if ($login -notmatch '(?m)^CPHUD_SSH_OK$') { throw 'Unexpected SSH login response.' }
        Write-Host 'SSH login: OK'
    } catch {
        Write-Host 'SSH login: FAILED' -ForegroundColor Red
        throw
    }
    try {
        $identity = Invoke-HU '/bin/uname -a'
        if ($identity -match 'hu-jacinto') {
            throw 'Connected to hu-jacinto (169.254.199.99) instead of hu-omap. Connect to 169.254.199.119 (hu-omap).'
        }
        if ($identity -notmatch '(?m)^QNX\s+hu-omap\b') {
            throw 'Expected hu-omap / QNX. The selected SSH endpoint may reach another board or system.'
        }
        Write-Host 'Head unit: hu-omap / QNX'
    } catch {
        Write-Host 'Head unit: FAILED (expected hu-omap / QNX)' -ForegroundColor Red
        throw
    }
    try {
        $probe = Invoke-HU "test -f '$stockPath' && test -f /opt/conn/lib/carplay/ipod-drvr-iap2.so && test -f '$configPath' && echo CPHUD_FILES_OK"
        if ($probe -notmatch '(?m)^CPHUD_FILES_OK$') { throw 'Missing CarPlay files' }
        Write-Host 'CarPlay files: OK'
    } catch {
        Write-Host 'CarPlay files: FAILED' -ForegroundColor Red
        throw
    }
}

function Invoke-HU([string]$Command, [string]$InFile, [string]$OutFile) {
    $options = $script:connection.Clone()
    if ($InFile) { $options.InFile = $InFile }
    if ($OutFile) { $options.OutFile = $OutFile }
    $output = & $transport -Command $Command @options
    if ($LASTEXITCODE -ne 0) {
        throw "SSH command failed (exit $LASTEXITCODE). Check the connection, credentials and error above. Installation was not confirmed."
    }
    if ($options.HostKeyFile -and (Test-Path -LiteralPath $options.HostKeyFile -PathType Leaf)) {
        $script:sessionHostKey = ([IO.File]::ReadAllText($options.HostKeyFile)).Trim()
    }
    return (($output -join "`n") -replace "`r", '')
}

function Receive-HUFile([string]$Remote, [string]$Local) {
    $null = Invoke-HU "cat '$Remote'" -OutFile $Local
}

function Get-Baseline([string]$Name) {
    $lines = Get-Content -LiteralPath (Join-Path $project 'p0\baseline_hashes.txt')
    foreach ($line in $lines) {
        if ($line -match ('^([0-9A-Fa-f]{64})\s+' + [regex]::Escape($Name) + '$')) {
            return $Matches[1]
        }
    }
    throw "Missing supported firmware hash for $Name."
}

function Test-ArmElf32([string]$Path) {
    $bytes = [IO.File]::ReadAllBytes($Path)
    return ($bytes.Length -ge 20 -and
        $bytes[0] -eq 0x7F -and $bytes[1] -eq 0x45 -and $bytes[2] -eq 0x4C -and $bytes[3] -eq 0x46 -and
        $bytes[4] -eq 1 -and $bytes[18] -eq 0x28)
}

function Get-InstallationState([string]$Work) {
    $activeFile = Join-Path $Work 'active-mm-ipod'
    Receive-HUFile $stockPath $activeFile
    $flags = Invoke-HU "if test -f '$stockPath.real'; then echo REAL; fi; if test -d '$installPath'; then echo PAYLOAD; fi; if test -f '$installPath/VERSION'; then echo VERSION; fi; if test -f '$configPath.orig'; then echo CFGORIG; fi; echo END"
    $hasReal = $flags -match '(?m)^REAL$'
    $hasCfgOrig = $flags -match '(?m)^CFGORIG$'
    if ($hasReal) {
        $stockFile = Join-Path $Work 'stock-mm-ipod'
        Receive-HUFile "$stockPath.real" $stockFile
        if (-not (Test-ArmElf32 $stockFile)) {
            throw 'Stock mm-ipod.real backup is not a valid ARM ELF binary. Refusing to modify this unit.'
        }
    }
    if (Test-ArmElf32 $activeFile) {
        return [pscustomobject]@{ Installed = $false; Version = 'Not installed'; HasCfgOrig = $hasCfgOrig }
    }
    if (-not $hasReal) {
        throw 'mm-ipod is not stock and mm-ipod.real backup is missing. Refusing to modify this unit.'
    }
    $activeText = [IO.File]::ReadAllText($activeFile)
    if (-not $activeText.Contains('libnbt_carplay_hud.so') -or
        -not $activeText.Contains('mm-ipod.real')) {
        throw 'Unrecognized mm-ipod wrapper. No changes will be made.'
    }
    $version = 'Installed, version unknown (legacy installation)'
    if ($flags -match '(?m)^VERSION$') {
        $verFile = Join-Path $Work 'installed-version'
        Receive-HUFile "$installPath/VERSION" $verFile
        $text = [IO.File]::ReadAllText($verFile).Trim()
        if ($text -notmatch '^v[0-9]+\.[0-9]+\.[0-9]+(?:-[A-Za-z0-9.-]+)?$') {
            throw 'Installed VERSION file is invalid. Manual inspection is required.'
        }
        $version = $text
    }
    return [pscustomobject]@{ Installed = $true; Version = $version; HasCfgOrig = $hasCfgOrig }
}

function Assert-RouteConfig([string]$Path) {
    $text = [IO.File]::ReadAllText($Path)
    $ident = [regex]::Matches($text, '(?m)^\[ident\][ \t]*\r?$')
    if ($ident.Count -eq 0) { return }
    if ($ident.Count -ne 1) { throw 'Duplicate [ident] sections in CarPlay configuration. Manual inspection required.' }
    $section = [regex]::Match($text, '(?ms)^\[ident\][ \t]*\r?\n(.*?)(?=^\[|\z)').Groups[1].Value
    foreach ($entry in @(
        @{ Key = 'sendmsgs'; Ids = @('0x5200', '0x5203') },
        @{ Key = 'recvmsgs'; Ids = @('0x5201', '0x5202', '0x5204') }
    )) {
        $matchesForKey = [regex]::Matches($section, ('(?m)^' + $entry.Key + '\s*=\s*([^\r\n]+)'))
        if ($matchesForKey.Count -ne 1) { throw "Existing [ident] has missing/duplicate $($entry.Key). Manual merge required." }
        $ids = $matchesForKey[0].Groups[1].Value -split '[,\s]+'
        foreach ($id in $entry.Ids) {
            if ($ids -notcontains $id) { throw "Existing [ident] is missing $id. Manual merge required." }
        }
    }
}

function Write-LfFile([string]$Source, [string]$Dest) {
    $bytes = [System.Collections.Generic.List[byte]]::new()
    foreach ($b in [IO.File]::ReadAllBytes($Source)) {
        if ($b -ne 13) { $bytes.Add($b) }
    }
    if ($bytes.Count -eq 0 -or $bytes[$bytes.Count - 1] -ne 10) { $bytes.Add(10) }
    [IO.File]::WriteAllBytes($Dest, $bytes.ToArray())
}

function Build-RouteConfig([string]$CurrentCfgPath, [string]$FragPath, [string]$DestPath) {
    Assert-RouteConfig $CurrentCfgPath
    $text = [IO.File]::ReadAllText($CurrentCfgPath)
    if ($text -match '(?m)^\[ident\][ \t]*\r?$') { return $false }
    $out = [System.Collections.Generic.List[byte]]::new()
    foreach ($b in [IO.File]::ReadAllBytes($CurrentCfgPath)) { $out.Add($b) }
    if ($out.Count -gt 0 -and $out[$out.Count - 1] -ne 10) { $out.Add(10) }
    foreach ($b in [IO.File]::ReadAllBytes($FragPath)) {
        if ($b -ne 13) { $out.Add($b) }
    }
    if ($out[$out.Count - 1] -ne 10) { $out.Add(10) }
    [IO.File]::WriteAllBytes($DestPath, $out.ToArray())
    Assert-RouteConfig $DestPath
    return $true
}

function Send-VerifiedFile([string]$Local, [string]$Remote, [string]$Work) {
    $null = Invoke-HU "cat > '$Remote'" -InFile $Local
    $roundtrip = Join-Path $Work 'transfer-check'
    Receive-HUFile $Remote $roundtrip
    if ((Get-FileHash -LiteralPath $Local -Algorithm SHA256).Hash -ne (Get-FileHash -LiteralPath $roundtrip -Algorithm SHA256).Hash) {
        throw "Upload verification failed for $Remote. No installation will be activated."
    }
}

function Get-RemoteSelfTestCommand([string]$Dir = '/dev/shmem', [switch]$Staged) {
    if ($Staged) {
        return 'chmod 755 /dev/shmem/cphud_stage.so /dev/shmem/cphud_stage_waze /dev/shmem/cphud_stage_hg /dev/shmem/cphud_stage_wrapper.sh && LD_PRELOAD=/dev/shmem/cphud_stage.so NBT_CARPLAY_SELFTEST=1 /bin/uname && /dev/shmem/cphud_stage_waze --selftest && /dev/shmem/cphud_stage_hg --selftest'
    }
    return "LD_PRELOAD='$Dir/libnbt_carplay_hud.so' NBT_CARPLAY_SELFTEST=1 /bin/uname && '$Dir/cphud-waze' --selftest && '$Dir/cphud-hg' --selftest"
}

function Get-MountReport {
    $lines = (Invoke-HU 'mount') -split "\n"
    $entry = @($lines | Where-Object { $_ -match '\son\s+/fs/sda0/?(?:\s|$)' })
    $mode = 'unknown'
    if ($entry.Count -eq 1) {
        $flags = ($entry[0] -split '\son\s+/fs/sda0/?', 2)[1]
        if ($flags -match '\b(rw|read-write)\b') { $mode = 'read-write' }
        elseif ($flags -match '\b(ro|read-only)\b') { $mode = 'read-only' }
    }
    return [pscustomobject]@{ Mode = $mode; Entry = ($entry -join [Environment]::NewLine) }
}

function Confirm-Remount {
    # The remote command already checked mount -ur. Some QNX builds omit flags in mount output.
    try { $mode = (Get-MountReport).Mode } catch { $mode = 'unknown' }
    if ($mode -eq 'read-write') { throw '/fs/sda0 still reports read-write. Check the head unit.' }
    if ($mode -eq 'unknown') {
        Write-Warning 'Read-only remount command succeeded. Could not independently confirm /fs/sda0 mode.'
    } else { Write-Host 'Verified /fs/sda0: read-only.' }
}

function Save-DiagnosticLogs([string]$Work) {
    $folder = Join-Path $Work 'diagnostics'
    New-Item -ItemType Directory -Path $folder | Out-Null
    $report = @('Collected at ' + (Get-Date -Format o))
    $count = 0
    foreach ($name in 'cphud.log', 'cphud_hg.log', 'cphud_waze.log') {
        $remote = "/dev/shmem/$name"
        $local = Join-Path $Work $name
        try {
            $result = Invoke-HU "if test -f '$remote'; then echo PRESENT; else echo MISSING; fi"
            if ($result -match '(?m)^PRESENT$') {
                Receive-HUFile $remote $local
                if ((Get-Item -LiteralPath $local).Length -gt 0) {
                    Move-Item -LiteralPath $local -Destination $folder
                    $count++
                    $status = 'downloaded'
                } else { $status = 'empty' }
            } elseif ($result -match '(?m)^MISSING$') { $status = 'missing' }
            else { $status = 'unexpected reply' }
        } catch { $status = 'transfer failed' }
        Write-Host "$name - $status"
        $report += "$name - $status"
    }
    $mount = $null
    try {
        $mount = Get-MountReport
        $report += "Mode of /fs/sda0: $($mount.Mode)"
        $report += $mount.Entry
        Write-Host "/fs/sda0 mode: $($mount.Mode)"
    } catch { $report += 'Mount query failed.' }
    if (!$count) {
        if (!$mount -or !$mount.Entry) { throw 'No logs or mount details available. Check the connection.' }
        Write-Warning 'Mount report only. Collect logs after navigation, before restart.'
    }
    [IO.File]::WriteAllLines((Join-Path $folder 'mount.txt'), [string[]]$report)
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = Join-Path $project ('CarPlay-HUD-Logs-' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '-' + [guid]::NewGuid().ToString('N').Substring(0,8) + '.zip')
    [IO.Compression.ZipFile]::CreateFromDirectory($folder, $zip)
    Write-Host "Downloaded $count of 3 logs. No head-unit files changed."
    Write-Host "Saved ZIP: $zip"
    Write-Warning 'Review the ZIP for street names and private information before sharing. Nothing was uploaded.'
}

function Get-WriteMountCommands {
    # ksh exit trap makes a best-effort remount if the session terminates early.
    @(
        'restore_ro() { mount -ur /fs/sda0 || { echo "Read-only remount failed" >&2; return 1; }; }'
        'trap ''restore_ro'' 0'
        'trap ''exit 1'' 1 2 15'
        'mount -uw /fs/sda0 || { trap - 0; exit 1; }'
    )
}

function Get-ReadOnlyMountCommands {
    @(
        'if command -v sync >/dev/null 2>&1; then sync || ok=0; fi'
        'restore_ro || exit 1'
        'trap - 0 1 2 15'
    )
}

function Get-RemoteInstallCommand {
    # Uses ONLY proven QNX /bin utilities and ksh builtins (zero /usr/bin or /tmp dependencies).
    $lines = @(
        'slay -s TERM -Q cphud-hg 2>/dev/null || true'
        'sleep 1 2>/dev/null || true'
        'slay -Q cphud-waze 2>/dev/null || true'
        'slay -Q cphud-hg 2>/dev/null || true'
        'slay -Q mm-ipod 2>/dev/null || true'
        'rm -f /dev/shmem/cphud_hg.pid /dev/shmem/cphud_hg.ready /dev/shmem/cphud_waze.pid /dev/shmem/cphud_waze.state.tmp'
        Get-WriteMountCommands
        'ok=0'
        'if mkdir -p /fs/sda0/opt/aa-cp &&'
        '   cp /dev/shmem/cphud_stage.so /fs/sda0/opt/aa-cp/libnbt_carplay_hud.so &&'
        '   cp /dev/shmem/cphud_stage_waze /fs/sda0/opt/aa-cp/cphud-waze &&'
        '   cp /dev/shmem/cphud_stage_hg /fs/sda0/opt/aa-cp/cphud-hg &&'
        '   cp /dev/shmem/cphud_stage_wrapper.sh /fs/sda0/opt/aa-cp/mm-ipod-wrapper.sh &&'
        '   cp /dev/shmem/cphud_stage_version /fs/sda0/opt/aa-cp/VERSION &&'
        '   chmod 755 /fs/sda0/opt/aa-cp/libnbt_carplay_hud.so /fs/sda0/opt/aa-cp/cphud-waze /fs/sda0/opt/aa-cp/cphud-hg /fs/sda0/opt/aa-cp/mm-ipod-wrapper.sh; then'
        '    if test -f /fs/sda0/opt/conn/bin/carplay/mm-ipod.real || mv /fs/sda0/opt/conn/bin/carplay/mm-ipod /fs/sda0/opt/conn/bin/carplay/mm-ipod.real; then'
        '        if cp /fs/sda0/opt/aa-cp/mm-ipod-wrapper.sh /fs/sda0/opt/conn/bin/carplay/mm-ipod &&'
        '           chmod 755 /fs/sda0/opt/conn/bin/carplay/mm-ipod; then'
        '            if test -f /var/opt/conn/carplay/iap2_Wifi.cfg.orig || cp /var/opt/conn/carplay/iap2_Wifi.cfg /var/opt/conn/carplay/iap2_Wifi.cfg.orig; then'
        '                if test -f /dev/shmem/cphud_stage_cfg; then'
        '                    if cp /dev/shmem/cphud_stage_cfg /var/opt/conn/carplay/iap2_Wifi.cfg; then ok=1; fi'
        '                else'
        '                    ok=1'
        '                fi'
        '            fi'
        '        fi'
        '    fi'
        'fi'
        Get-ReadOnlyMountCommands
        'rm -f /dev/shmem/cphud_stage.so /dev/shmem/cphud_stage_waze /dev/shmem/cphud_stage_hg /dev/shmem/cphud_stage_wrapper.sh /dev/shmem/cphud_stage_version /dev/shmem/cphud_stage_cfg'
        'test "$ok" = 1'
    )
    return ($lines -join "`n")
}

function Get-RemoteUninstallCommand {
    # Matches install.md / rollback_hook.ps1 using ONLY proven QNX /bin utilities and ksh builtins.
    $lines = @(
        'slay -s TERM -Q cphud-hg 2>/dev/null || true'
        'sleep 1 2>/dev/null || true'
        'slay -Q cphud-waze 2>/dev/null || true'
        'slay -Q cphud-hg 2>/dev/null || true'
        'slay -Q mm-ipod 2>/dev/null || true'
        'rm -f /dev/shmem/cphud_hg.* /dev/shmem/cphud_waze.*'
        Get-WriteMountCommands
        'ok=0'
        'if test -f /fs/sda0/opt/conn/bin/carplay/mm-ipod.real &&'
        '   mv -f /fs/sda0/opt/conn/bin/carplay/mm-ipod.real /fs/sda0/opt/conn/bin/carplay/mm-ipod &&'
        '   chmod 755 /fs/sda0/opt/conn/bin/carplay/mm-ipod; then'
        '    rm -rf /fs/sda0/opt/aa-cp /var/opt/aa-cp'
        '    if test -f /var/opt/conn/carplay/iap2_Wifi.cfg.orig; then'
        '        if cp /var/opt/conn/carplay/iap2_Wifi.cfg.orig /var/opt/conn/carplay/iap2_Wifi.cfg; then'
        '            rm -f /var/opt/conn/carplay/iap2_Wifi.cfg.orig'
        '            ok=1'
        '        fi'
        '    else'
        '        ok=1'
        '    fi'
        'fi'
        Get-ReadOnlyMountCommands
        'test "$ok" = 1'
    )
    return ($lines -join "`n")
}

function Invoke-InstallerAction([string]$Selected) {
    $work = Join-Path ([IO.Path]::GetTempPath()) ('cphud-' + [guid]::NewGuid().ToString('N'))
    $staged = $false
    $steps = if ($Selected -eq 'Logs') { 2 } elseif ($Selected -eq 'Check') { 3 } else { 7 }
    try {
        New-PrivateDirectory $work
        Initialize-Connection $work
        Write-Host "`n[1/$steps] Connecting to head unit..."
        Confirm-HeadUnitConnection
        Write-Host "[1/$steps] Connecting to head unit... OK"
        if ($Selected -eq 'Logs') {
            Write-Host '[2/2] Downloading diagnostic logs...'
            Save-DiagnosticLogs $work
            return
        }
        Write-Host "[2/$steps] Checking system compatibility..."
        if ($Selected -eq 'Install') {
            foreach ($path in $payload.Values) {
                if (-not (Test-Path -LiteralPath (Join-Path $project $path) -PathType Leaf)) {
                    throw "Installer package incomplete: $path is missing. Extract ALL files from the ZIP archive."
                }
            }
            $version = [IO.File]::ReadAllText((Join-Path $project 'VERSION')).Trim()
            if ($version -notmatch '^v[0-9]+\.[0-9]+\.[0-9]+(?:-[A-Za-z0-9.-]+)?$') { throw 'Invalid package VERSION.' }
        }
        Receive-HUFile '/opt/conn/lib/carplay/ipod-drvr-iap2.so' (Join-Path $work 'driver')
        $driverHash = (Get-FileHash -LiteralPath (Join-Path $work 'driver') -Algorithm SHA256).Hash
        if ($driverHash -ne (Get-Baseline 'ipod-drvr-iap2.so')) {
            throw "Unsupported ipod-drvr-iap2.so (SHA-256: $driverHash). The hook requires a matching ipod-drvr-iap2.so binary."
        }
        Write-Host "[2/$steps] Checking system compatibility... OK"
        Write-Host "[3/$steps] Checking installed version..."
        $state = Get-InstallationState $work
        Write-Host ("[3/$steps] Installed version: " + $state.Version)
        if ($Selected -eq 'Check') {
            Write-Host 'Version check complete. No head-unit files changed.'
            return
        }
        if ($Selected -eq 'Uninstall' -and -not $state.Installed) {
            Write-Host 'Nothing to uninstall.'
            return
        }
        Receive-HUFile $configPath (Join-Path $work 'iap2_Wifi.cfg')
        $needsCfgUpdate = $false
        if ($Selected -eq 'Install') {
            $needsCfgUpdate = Build-RouteConfig (Join-Path $work 'iap2_Wifi.cfg') (Join-Path $project 'hook\iap2_ident.cfgfrag') (Join-Path $work 'merged-iap2_Wifi.cfg')
        }
        if ($Selected -eq 'Install') { Write-Host "`nReady to install." -ForegroundColor Green }
        else { Write-Host "`nReady to uninstall." -ForegroundColor Green }
        Write-Host "`nUSE AT YOUR OWN RISK. Keep the car awake with a stable power supply."
        Write-Host 'Disconnect/disable CarPlay on your iPhone before continuing.'
        Write-Host 'A head-unit restart is required afterwards. This tool does not open SSH or reboot the car.'
        if ((Read-Host "Type $($Selected.ToUpper()) to confirm") -ine $Selected.ToUpper()) {
            Write-Host 'Cancelled. No head-unit files changed.'
            return
        }
        Write-Host '[4/7] Backing up original files...'
        $backup = Join-Path $project ('p0\installer_backup_' + (Get-Date -Format 'yyyyMMdd_HHmmss') + '_' + [guid]::NewGuid().ToString('N').Substring(0, 8))
        New-PrivateDirectory $backup
        Copy-Item -LiteralPath (Join-Path $work 'active-mm-ipod') -Destination (Join-Path $backup 'mm-ipod.before')
        Copy-Item -LiteralPath (Join-Path $work 'iap2_Wifi.cfg') -Destination (Join-Path $backup 'iap2_Wifi.cfg.before')
        if ($state.Installed) {
            Copy-Item -LiteralPath (Join-Path $work 'stock-mm-ipod') -Destination (Join-Path $backup 'mm-ipod.stock')
            if ($state.HasCfgOrig) {
                Receive-HUFile "$configPath.orig" (Join-Path $backup 'iap2_Wifi.cfg.stock')
            }
        } else {
            Copy-Item -LiteralPath (Join-Path $work 'active-mm-ipod') -Destination (Join-Path $work 'stock-mm-ipod')
        }
        Write-Host "[4/7] Backing up original files... OK ($backup)"

        if ($Selected -eq 'Install') {
            Write-Host '[5/7] Uploading and verifying files...'
            Write-LfFile (Join-Path $project 'hook\mm-ipod-wrapper.sh') (Join-Path $work 'wrapper-lf.sh')
            Write-LfFile (Join-Path $project 'VERSION') (Join-Path $work 'version-lf')
            $null = Invoke-HU ('rm -f ' + ($stageFiles -join ' '))
            $staged = $true
            Send-VerifiedFile (Join-Path $project 'build\libnbt_carplay_hud_real.so') '/dev/shmem/cphud_stage.so' $work
            Send-VerifiedFile (Join-Path $project 'build\cphud-waze') '/dev/shmem/cphud_stage_waze' $work
            Send-VerifiedFile (Join-Path $project 'build\cphud-hg') '/dev/shmem/cphud_stage_hg' $work
            Send-VerifiedFile (Join-Path $work 'wrapper-lf.sh') '/dev/shmem/cphud_stage_wrapper.sh' $work
            Send-VerifiedFile (Join-Path $work 'version-lf') '/dev/shmem/cphud_stage_version' $work
            if ($needsCfgUpdate) {
                Send-VerifiedFile (Join-Path $work 'merged-iap2_Wifi.cfg') '/dev/shmem/cphud_stage_cfg' $work
            }
            Write-Host '[5/7] Uploading and verifying files... OK'

            Write-Host '[6/7] Running self-tests...'
            $null = Invoke-HU (Get-RemoteSelfTestCommand -Staged)
            Write-Host '[6/7] Running self-tests... OK'

            Write-Host '[7/7] Applying and verifying files...'
            $null = Invoke-HU (Get-RemoteInstallCommand)
            Confirm-Remount
            $staged = $false
            $null = Invoke-HU (Get-RemoteSelfTestCommand -Dir '/opt/aa-cp')
            $after = Get-InstallationState $work
            if (-not $after.Installed -or $after.Version -ne $version) {
                throw 'Final installed-version verification failed.'
            }
            Receive-HUFile $configPath (Join-Path $work 'after-cfg')
            Assert-RouteConfig (Join-Path $work 'after-cfg')
            if ([IO.File]::ReadAllText((Join-Path $work 'after-cfg')) -notmatch '(?m)^\[ident\][ \t]*\r?$') {
                throw 'Final CarPlay configuration verification failed ([ident] missing).'
            }
            Write-Host '[7/7] Applying and verifying files... OK'
            Write-Host "`nInstallation successful. Installed version: $version" -ForegroundColor Green
        } else {
            Write-Host '[5/7] Preparing stock restore... OK'
            Write-Host '[6/7] Original stock backup verified... OK'
            Write-Host '[7/7] Restoring stock files...'
            $null = Invoke-HU (Get-RemoteUninstallCommand)
            Confirm-Remount
            $after = Get-InstallationState $work
            if ($after.Installed) { throw 'Final stock-state verification failed.' }
            Write-Host '[7/7] Restoring stock files... OK'
            Write-Host "`nUninstall successful. Original CarPlay files restored." -ForegroundColor Green
        }
        Write-Host 'Restart the head unit: hold the volume knob for approximately 30 seconds.'
    } finally {
        if ($staged) {
            try { $null = Invoke-HU ('rm -f ' + ($stageFiles -join ' ')) } catch { }
        }
        if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
        $script:connection = @{}
    }
}

if ($MyInvocation.InvocationName -eq '.') { return }

if ($Action -ne 'Menu') {
    try { Invoke-InstallerAction $Action }
    catch { Write-Host "`nFAILED: $_" -ForegroundColor Red; exit 1 }
    exit 0
}
Write-Host "`nBMW CarPlay HUD Installer"
$null = Invoke-StartupPreflight
while ($true) {
    Write-Host "`n1. Install / Update`n2. Uninstall`n3. Check installed version`n4. Download logs (read-only)`n0. Exit`n"
    $choice = Read-Host 'Select an option'
    if ($choice -eq '0') { break }
    $selected = switch ($choice) { '1' { 'Install' } '2' { 'Uninstall' } '3' { 'Check' } '4' { 'Logs' } }
    if (-not $selected) { Write-Host 'Choose 1, 2, 3 or 0.'; continue }
    try { Invoke-InstallerAction $selected }
    catch {
        Write-Host "`nFAILED: $_" -ForegroundColor Red
        $script:AutoConnectionReady = $false
        $script:sessionPassword = $null
        $script:sessionHostKey = $null
        $script:ComputerName = $null
        $script:Port = 22
    }
    Write-Host "`nPress any key to return to menu..."
    try { $null = $Host.UI.RawUI.ReadKey('NoEcho,IncludeKeyDown') } catch { $null = Read-Host }
}
