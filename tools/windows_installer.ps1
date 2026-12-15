# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
[CmdletBinding()]
param(
    [ValidateSet('Menu', 'Install', 'Uninstall', 'Check')][string]$Action = 'Menu',
    [string]$ComputerName,
    [ValidateRange(1, 65535)][int]$Port = 22,
    [string]$PasswordFile,
    [string]$PlinkPath
)

$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
$transport = Join-Path $PSScriptRoot 'hu.ps1'
$remoteScript = Join-Path $PSScriptRoot 'installer_remote.sh'
$connection = @{}
$AutoConnectionReady = $false
$sessionPassword = $null
$stockPath = '/fs/sda0/opt/conn/bin/carplay/mm-ipod'
$configPath = '/var/opt/conn/carplay/iap2_Wifi.cfg'
$installPath = '/fs/sda0/opt/aa-cp'
$payload = [ordered]@{
    'libnbt_carplay_hud.so' = 'build\libnbt_carplay_hud_real.so'
    'cphud-waze' = 'build\cphud-waze'
    'cphud-hg' = 'build\cphud-hg'
    'mm-ipod-wrapper.sh' = 'hook\mm-ipod-wrapper.sh'
    'iap2_ident.cfgfrag' = 'hook\iap2_ident.cfgfrag'
    'VERSION' = 'VERSION'
    'installer_remote.sh' = 'tools\installer_remote.sh'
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
    $found = Get-Command plink.exe -ErrorAction SilentlyContinue
    if ($found) { $candidates += $found.Source }
    return ($candidates | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1)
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
        throw 'PuTTY plink.exe is required (with -pwfile support). Install current PuTTY from https://www.putty.org/ or put plink.exe in tools.'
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
    $script:connection = @{
        Target = "root@$ComputerName"
        Port = $script:Port
        PasswordFile = $credential
        PlinkPath = $script:PlinkPath
        ConfirmHostKey = $true
        QuietTransfer = $true
    }
}

function Test-InstallerEndpoint {
    $client = New-Object Net.Sockets.TcpClient
    try {
        # Match hu.ps1's source binding when Windows has multiple network adapters.
        if ($ComputerName -like '169.254.*') {
            $localIp = (Get-NetIPAddress -AddressFamily IPv4 |
                Where-Object { $_.IPAddress -like '169.254.*' -and $_.AddressState -eq 'Preferred' } |
                Select-Object -First 1).IPAddress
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
            $ip = Get-NetIPAddress -AddressFamily IPv4 -IPAddress $localAddress.IPAddressToString
            $adapter = Get-NetAdapter | Where-Object { $_.ifIndex -eq $ip.InterfaceIndex } |
                Select-Object -First 1
            if ($adapter.InterfaceType -eq 6 -and $adapter.HardwareInterface -and $adapter.Status -eq 'Up') {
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

        # 1. SSH client (PuTTY plink.exe)
        $plink = Find-PlinkPath
        if ($plink) {
            $script:PlinkPath = $plink
            Write-Host "SSH client (PuTTY plink): OK ($plink)"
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
            $issues.Add('Missing installer files: ' + ($missingFiles -join ', ') + '. Extract the complete repository ZIP.')
        }

        # 3. ENET / SSH endpoint reachability
        $endpointOk = $false
        try {
            Test-InstallerEndpoint
            $endpointOk = $true
        } catch {
            $issues.Add($_.Exception.Message)
        }

        # 4. Remote SSH checks (login, hu-omap/QNX, CarPlay files, firmware, installed version, config)
        if ($plink -and $endpointOk) {
            $credential = $null
            try {
                $credential = Get-InstallerCredential $work
            } catch {
                $issues.Add($_.Exception.Message)
            }
            if ($credential) {
                $script:connection = @{
                    Target = "root@$($script:ComputerName)"
                    Port = $script:Port
                    PasswordFile = $credential
                    PlinkPath = $plink
                    ConfirmHostKey = $true
                    QuietTransfer = $true
                }
                $loginOk = $false
                try {
                    $login = Invoke-HU 'id -u'
                    if ($login.Trim() -ne '0') { throw 'Expected root user (uid 0).' }
                    Write-Host 'SSH login: OK'
                    $loginOk = $true
                    $connected = $true
                } catch {
                    Write-Host 'SSH login: FAILED' -ForegroundColor Red
                    $script:sessionPassword = $null
                    $issues.Add("SSH login failed: $($_.Exception.Message)")
                }

                if ($loginOk) {
                    $headUnitOk = $false
                    try {
                        $identity = Invoke-HU 'uname -s && hostname'
                        if ($identity.Trim() -notmatch '\AQNX\nhu-omap(?:\.[A-Za-z0-9.-]+)?\z') {
                            throw 'Expected hu-omap / QNX. The SSH endpoint may reach hu-jacinto or another system.'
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
                            $null = Invoke-HU "test -s '$stockPath' && test -s /opt/conn/lib/carplay/ipod-drvr-iap2.so && test -s '$configPath'"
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
        $login = Invoke-HU 'id -u'
        if ($login.Trim() -ne '0') { throw 'Expected root user (uid 0).' }
        Write-Host 'SSH login: OK'
    } catch {
        Write-Host 'SSH login: FAILED' -ForegroundColor Red
        throw
    }
    try {
        $identity = Invoke-HU 'uname -s && hostname'
        if ($identity.Trim() -notmatch '\AQNX\nhu-omap(?:\.[A-Za-z0-9.-]+)?\z') {
            throw 'Expected hu-omap / QNX. The selected SSH endpoint may reach hu-jacinto or another system.'
        }
        Write-Host 'Head unit: hu-omap / QNX'
    } catch {
        Write-Host 'Head unit: FAILED (expected hu-omap / QNX)' -ForegroundColor Red
        throw
    }
    try {
        $null = Invoke-HU "test -s '$stockPath' && test -s /opt/conn/lib/carplay/ipod-drvr-iap2.so && test -s '$configPath'"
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
    $activeHash = (Get-FileHash -LiteralPath $activeFile -Algorithm SHA256).Hash
    $flags = Invoke-HU "if test -f '$stockPath.real'; then echo REAL; fi; if test -d '$installPath'; then echo PAYLOAD; fi; if test -f '$installPath/VERSION'; then echo VERSION; fi; echo END"
    $hasReal = $flags -match '(?m)^REAL$'
    $hasPayload = $flags -match '(?m)^PAYLOAD$'
    if ($hasReal) {
        $stockFile = Join-Path $Work 'stock-mm-ipod'
        Receive-HUFile "$stockPath.real" $stockFile
        if (-not (Test-ArmElf32 $stockFile)) {
            throw 'Stock mm-ipod.real backup is not a valid ARM ELF binary. Refusing to modify this unit.'
        }
    }
    if ((Test-ArmElf32 $activeFile) -and -not $hasPayload) {
        return [pscustomobject]@{ Installed = $false; Version = 'Not installed' }
    }
    if (-not $hasReal -or -not $hasPayload) {
        throw 'Unknown or incomplete installation. Expected stock files or a CarPlay HUD wrapper with its original backup.'
    }
    Receive-HUFile "$installPath/mm-ipod-wrapper.sh" (Join-Path $Work 'installed-wrapper')
    if ((Get-FileHash -LiteralPath (Join-Path $Work 'installed-wrapper')).Hash -ne $activeHash) {
        throw 'Active mm-ipod differs from the installed wrapper. Manual inspection is required.'
    }
    $wrapper = [IO.File]::ReadAllText((Join-Path $Work 'installed-wrapper'))
    if (-not $wrapper.Contains('HOOK=/opt/aa-cp/libnbt_carplay_hud.so') -or
        -not $wrapper.Contains('exec /opt/conn/bin/carplay/mm-ipod.real "$@"')) {
        throw 'Unrecognized mm-ipod wrapper. No changes will be made.'
    }
    $null = Invoke-HU "test -s '$installPath/libnbt_carplay_hud.so'"
    $version = 'Installed, version unknown (legacy installation)'
    if ($flags -match '(?m)^VERSION$') {
        $text = (Invoke-HU "cat '$installPath/VERSION'").Trim()
        if ($text -notmatch '^v[0-9]+\.[0-9]+\.[0-9]+(?:-[A-Za-z0-9.-]+)?$') {
            throw 'Installed VERSION file is invalid. Manual inspection is required.'
        }
        $version = $text
    }
    return [pscustomobject]@{ Installed = $true; Version = $version }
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

function Send-VerifiedFile([string]$Local, [string]$Remote, [string]$Work) {
    $null = Invoke-HU "umask 077; cat > '$Remote'" -InFile $Local
    $roundtrip = Join-Path $Work 'transfer-check'
    Receive-HUFile $Remote $roundtrip
    if ((Get-FileHash -LiteralPath $Local).Hash -ne (Get-FileHash -LiteralPath $roundtrip).Hash) {
        throw "Upload verification failed for $Remote. No installation will be activated."
    }
}

function Invoke-InstallerAction([string]$Selected) {
    $work = Join-Path ([IO.Path]::GetTempPath()) ('cphud-' + [guid]::NewGuid().ToString('N'))
    $stage = $null
    $remoteStarted = $false
    $remoteFinished = $false
    $steps = if ($Selected -eq 'Check') { 3 } else { 7 }
    try {
        New-PrivateDirectory $work
        Initialize-Connection $work
        Write-Host "`n[1/$steps] Connecting to head unit..."
        Confirm-HeadUnitConnection
        Write-Host "[1/$steps] Connecting to head unit... OK"
        Write-Host "[2/$steps] Checking system compatibility..."
        if ($Selected -eq 'Install') {
            foreach ($path in $payload.Values) {
                if (-not (Test-Path -LiteralPath (Join-Path $project $path) -PathType Leaf)) {
                    throw "Installer package incomplete: $path is missing. Extract the entire repository ZIP."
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
        if ($Selected -eq 'Install') { Assert-RouteConfig (Join-Path $work 'iap2_Wifi.cfg') }
        if ($Selected -eq 'Uninstall') {
            $null = Invoke-HU "test -f '$configPath.orig'"
        }
        if ($Selected -eq 'Install') { Write-Host "`nReady to install." -ForegroundColor Green }
        else { Write-Host "`nReady to uninstall." -ForegroundColor Green }
        Write-Host "`nUSE AT YOUR OWN RISK. Keep the car awake with a stable power supply."
        Write-Host 'Disconnect/disable CarPlay. For updates/removal, reboot first with CarPlay disabled.'
        Write-Host 'A head-unit restart is required afterwards. This tool does not open SSH or reboot the car.'
        if ((Read-Host "Type $($Selected.ToUpper()) to confirm") -cne $Selected.ToUpper()) {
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
            Receive-HUFile "$configPath.orig" (Join-Path $backup 'iap2_Wifi.cfg.stock')
        } else {
            Copy-Item -LiteralPath (Join-Path $work 'active-mm-ipod') -Destination (Join-Path $work 'stock-mm-ipod')
        }
        Write-Host "[4/7] Backing up original files... OK ($backup)"
        Write-Host '[5/7] Uploading and verifying files...'
        $stage = '/tmp/cphud-installer-' + [guid]::NewGuid().ToString('N')
        $null = Invoke-HU "umask 077; mkdir '$stage'"
        Send-VerifiedFile (Join-Path $work 'stock-mm-ipod') "$stage/stock-mm-ipod" $work
        Send-VerifiedFile (Join-Path $work 'active-mm-ipod') "$stage/expected-mm-ipod" $work
        Send-VerifiedFile (Join-Path $work 'iap2_Wifi.cfg') "$stage/expected-config" $work
        if ($Selected -eq 'Install') {
            foreach ($name in $payload.Keys) {
                Send-VerifiedFile (Join-Path $project $payload[$name]) "$stage/$name" $work
            }
        } else {
            Send-VerifiedFile $remoteScript "$stage/installer_remote.sh" $work
        }
        Write-Host '[5/7] Uploading and verifying files... OK'
        if ($Selected -eq 'Uninstall') { Write-Host '[6/7] Original stock backup verified... OK' }
        $remoteStarted = $true
        # Stream remote progress instead of capturing it until process exit.
        & $transport -Command "/bin/sh '$stage/installer_remote.sh' '$($Selected.ToLower())' '$stage'" -StreamOutput @connection
        if ($LASTEXITCODE -ne 0) { throw 'Head-unit operation failed. Review the error above. Recovery files have been retained.' }
        $remoteFinished = $true
        $after = Get-InstallationState $work
        if ($Selected -eq 'Install') {
            if (-not $after.Installed -or $after.Version -ne $version) { throw 'Final installed-version verification failed.' }
            Write-Host "`nInstallation successful. Installed version: $version" -ForegroundColor Green
        } else {
            if ($after.Installed) { throw 'Final stock-state verification failed.' }
            Write-Host "`nUninstall successful. Original CarPlay files restored." -ForegroundColor Green
        }
        Write-Host 'Restart the head unit: hold the volume knob for approximately 30 seconds.'
    } finally {
        if ($stage -and (-not $remoteStarted -or $remoteFinished)) {
            try { $null = Invoke-HU "rm -rf '$stage'" }
            catch { Write-Warning "Could not remove temporary head-unit files in ${stage}: $_" }
        } elseif ($stage) {
            Write-Warning "Inspect recovery files in $stage before retrying. Do not remove an installer lock without checking for an active operation."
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
    Write-Host "`n1. Install / Update`n2. Uninstall`n3. Check installed version`n0. Exit`n"
    $choice = Read-Host 'Select an option'
    if ($choice -eq '0') { break }
    $selected = switch ($choice) { '1' { 'Install' } '2' { 'Uninstall' } '3' { 'Check' } }
    if (-not $selected) { Write-Host 'Choose 1, 2, 3 or 0.'; continue }
    try { Invoke-InstallerAction $selected }
    catch {
        Write-Host "`nFAILED: $_" -ForegroundColor Red
        $script:AutoConnectionReady = $false
        $script:sessionPassword = $null
        $script:ComputerName = $null
        $script:Port = 22
    }
    Write-Host "`nPress any key to return to menu..."
    $null = $Host.UI.RawUI.ReadKey('NoEcho,IncludeKeyDown')
}
