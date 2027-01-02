<#
.SYNOPSIS
    TB375FC read-only preflight, backup double-copy verifier, and Windows Agent entry helper.
.DESCRIPTION
    Strictly READ-ONLY. Performs zero flashing, zero partitioning, zero downloads, zero deletion, and zero device writes.
    Compatible with Windows PowerShell 5.1+ and PowerShell 7+.
    Exit codes:
      0 = All checks passed (may include WARN or INFO)
      1 = One or more FAIL checks detected
      2 = Invalid arguments or missing target directory
.EXAMPLE
    .\TB375FC-Flash.cmd -CheckOnly
    .\TB375FC-Flash.cmd -CheckOnly -Json
    .\TB375FC-Flash.cmd -CheckOnly -VerifyRootHash
    .\TB375FC-Flash.cmd -Agent
    .\TB375FC-Flash.cmd -Agent -Json
    .\TB375FC-Flash.cmd -VerifyBackup C:\tb375fc\backup\copy1 D:\tb375fc-backup\copy2
    .\TB375FC-Flash.cmd -VerifyBackup -CopyA C:\tb375fc\backup\copy1 -CopyB D:\tb375fc-backup\copy2
#>

[CmdletBinding(PositionalBinding = $false)]
param(
    [switch]$CheckOnly,
    [switch]$Agent,
    [switch]$VerifyBackup,
    [string]$CopyA = '',
    [string]$CopyB = '',
    [string]$WorkDir = (Get-Location).Path,
    [switch]$Json,
    [switch]$VerifyRootHash,
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$RemainingArgs
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# Known 64 MiB boot_a image -> Data seed UUID pairing matrix (must never mix across generations)
$SeedMatrix = @(
    @{ File = 'unixnu-boot_a-gpuaddonsfw-2d185e7e-mali3.img';           Generation = 'R6-mali3';        Seed = '08449ACC'; Sha256Prefix = '48bb1542'; Size = 67108864 }
    @{ File = 'unixnu-boot_a-gpuaddonsfw-2d185e7e-mali4.img';           Generation = 'R6-mali4';        Seed = '08449ACC'; Sha256Prefix = 'd24b5a4f'; Size = 67108864 }
    @{ File = 'unixnu-boot_a-stage0-gpuaddonsfw-2d185e7e-mali3-f0.img'; Generation = 'R6-mali3-stage0'; Seed = '08449ACC'; Sha256Prefix = 'febc2172'; Size = 67108864 }
    @{ File = 'unixnu-boot_a-stage0-gpuaddonsfw-2d185e7e-mali4-f0.img'; Generation = 'R6-mali4-stage0'; Seed = '08449ACC'; Sha256Prefix = '8c378c84'; Size = 67108864 }
    @{ File = 'unixnu-boot_a-gpuaddon-9a6966a.img';                     Generation = 'R5';                       Seed = '5A18D14E'; Sha256Prefix = 'd0263918'; Size = 67108864 }
    @{ File = 'unixnu-boot_a-stage0-gpuaddon-9a6966a-f0.img';           Generation = 'R5-stage0';                Seed = '5A18D14E'; Sha256Prefix = 'd9d4b6a7'; Size = 67108864 }
    @{ File = 'unixnu-boot_a-macos27-eea7872.img';                      Generation = 'eea7872';                  Seed = '26F8DD16'; Sha256Prefix = 'abda673f'; Size = 67108864 }
    @{ File = 'unixnu-boot_a-stage0-eea7872-f0.img';                    Generation = 'eea7872-stage0';           Seed = '26F8DD16'; Sha256Prefix = '711ea130'; Size = 67108864 }
    @{ File = 'unixnu-boot_a-stage0-eea7872-f0-timeout15s.img';         Generation = 'eea7872-stage0-timeout15s'; Seed = '26F8DD16'; Sha256Prefix = 'eeb585c8'; Size = 67108864 }
    @{ File = 'unixnu-boot_a-macos27-4ca4836.img';                      Generation = '4ca4836';         Seed = '280F7198'; Sha256Prefix = '36737a93'; Size = 67108864 }
    @{ File = 'unixnu-boot_a-macos27-091.img';                          Generation = 'b3bc00f';         Seed = 'E808F424'; Sha256Prefix = '10a2961b'; Size = 67108864 }
)

$RootImages = @(
    @{ File = 'unixnu-userdata-root-v2.img'; Size = 17603493888; Sha256Prefix = '35b1c581'; Sidecar = 'unixnu-userdata-root-v2.img.json' }
    @{ File = 'unixnu-userdata-root.img';    Size = 17466130432; Sha256Prefix = '221d18c7'; Sidecar = '' }
)

$AgentGuardrails = @(
    'Read docs/windows-agent-flash-playbook.md before proposing any device command.'
    'NEVER run SPFT Format All, NEVER check preloader, NEVER fastboot flash userdata.'
    'Verify two independent backup copies via -VerifyBackup before unlock or downgrade.'
    'Always match boot_a generation with same-run data.dbr seed UUID.'
    'Require explicit owner confirmation before every write, wipe, unlock, or partition change.'
    'On first macOS login, verify touch + on-screen keyboard + lock-screen unlock BEFORE disabling Accessibility Keyboard.'
)

function New-ReportState {
    param([string]$Mode, [string]$TargetPath)
    return [pscustomobject]@{
        mode         = $Mode
        readOnly     = $true
        timestampUtc = [DateTime]::UtcNow.ToString('o')
        workDir      = $TargetPath
        host         = [pscustomobject]@{
            psVersion       = $PSVersionTable.PSVersion.ToString()
            psEdition       = if ($PSVersionTable.ContainsKey('PSEdition')) { [string]$PSVersionTable.PSEdition } else { 'Desktop' }
            is64BitOs       = [Environment]::Is64BitOperatingSystem
            is64BitProcess  = [Environment]::Is64BitProcess
            procArch        = [string]$env:PROCESSOR_ARCHITECTURE
            executionPolicy = (Get-ExecutionPolicy).ToString()
            isAdmin         = Test-IsAdministrator
        }
        pass         = 0
        warn         = 0
        fail         = 0
        exitCode     = 0
        checks       = New-Object System.Collections.ArrayList
        guardrails   = @()
    }
}

function Test-IsAdministrator {
    try {
        $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
        $principal = New-Object Security.Principal.WindowsPrincipal($identity)
        return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
    } catch {
        return $false
    }
}

function Add-Check {
    param(
        [pscustomobject]$State,
        [ValidateSet('PASS', 'WARN', 'FAIL', 'INFO')]
        [string]$Level,
        [string]$Code,
        [string]$Message
    )
    if ($Level -eq 'PASS') { $State.pass++ }
    elseif ($Level -eq 'WARN') { $State.warn++ }
    elseif ($Level -eq 'FAIL') { $State.fail++ }

    [void]$State.checks.Add([pscustomobject]@{
        level   = $Level
        code    = $Code
        message = $Message
    })

    if (-not $Json) {
        Write-Output ("[{0}] {1}" -f $Level, $Message)
    }
}

function Write-ReportOutput {
    param([pscustomobject]$State, [int]$ExitCode)
    $State.exitCode = $ExitCode
    if ($Json) {
        $payload = [pscustomobject]@{
            mode         = $State.mode
            readOnly     = $State.readOnly
            timestampUtc = $State.timestampUtc
            workDir      = $State.workDir
            host         = $State.host
            exitCode     = $State.exitCode
            summary      = [pscustomobject]@{
                pass = $State.pass
                warn = $State.warn
                fail = $State.fail
            }
            checks       = @($State.checks)
            guardrails   = @($State.guardrails)
        }
        Write-Output ($payload | ConvertTo-Json -Depth 6)
    }
}

function Invoke-NativeReadOnly {
    param([string]$ToolPath, [string[]]$Arguments)
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $global:LASTEXITCODE = 0
        $raw = @(& $ToolPath @Arguments 2>&1)
        $code = $global:LASTEXITCODE
        $lines = New-Object System.Collections.ArrayList
        foreach ($item in $raw) {
            if ($null -ne $item) {
                [void]$lines.Add($item.ToString())
            }
        }
        return [pscustomobject]@{
            exitCode = $code
            lines    = @($lines)
        }
    } catch {
        return [pscustomobject]@{
            exitCode = -1
            lines    = @($_.Exception.Message)
        }
    } finally {
        $ErrorActionPreference = $prevEap
    }
}

function Find-CandidateFile {
    param([string[]]$Directories, [string]$FileName)
    foreach ($dir in $Directories) {
        if ([string]::IsNullOrEmpty($dir)) { continue }
        $p = Join-Path $dir $FileName
        if (Test-Path -LiteralPath $p -PathType Leaf) {
            return $p
        }
    }
    return $null
}

function Test-HostEnvironment {
    param([pscustomobject]$State)

    # PowerShell version check (5.1+ recommended)
    $psVer = $PSVersionTable.PSVersion
    if ($psVer.Major -gt 5 -or ($psVer.Major -eq 5 -and $psVer.Minor -ge 1)) {
        Add-Check -State $State -Level 'PASS' -Code 'PS_VERSION' -Message ("PowerShell version supported: {0} ({1})" -f $State.host.psVersion, $State.host.psEdition)
    } else {
        Add-Check -State $State -Level 'WARN' -Code 'PS_VERSION' -Message ("PowerShell version {0} is older than 5.1; upgrade to Windows PowerShell 5.1+ or PowerShell 7+." -f $State.host.psVersion)
    }

    # 64-bit Windows architecture check
    if ($State.host.is64BitOs -and $State.host.is64BitProcess) {
        Add-Check -State $State -Level 'PASS' -Code 'OS_ARCH' -Message ("64-bit Windows PowerShell host verified (arch={0})." -f $State.host.procArch)
    } elseif ($State.host.is64BitOs) {
        Add-Check -State $State -Level 'WARN' -Code 'OS_ARCH' -Message 'Running inside 32-bit PowerShell on 64-bit Windows. Prefer 64-bit PowerShell.'
    } else {
        Add-Check -State $State -Level 'WARN' -Code 'OS_ARCH' -Message ("Non-64-bit host detected (arch={0}). SPFT/USB drivers typically require Windows x64." -f $State.host.procArch)
    }

    # TLS 1.2 availability (read-only check; no global state mutation)
    if ([Enum]::IsDefined([Net.SecurityProtocolType], 'Tls12')) {
        Add-Check -State $State -Level 'PASS' -Code 'TLS12_SUPPORT' -Message '.NET runtime supports TLS 1.2.'
    } else {
        Add-Check -State $State -Level 'WARN' -Code 'TLS12_SUPPORT' -Message '.NET runtime does not expose Tls12; HTTPS verification/downloads on PS 5.1 may fail.'
    }

    # Execution policy and elevation context (informational; read-only checks do not require Admin)
    Add-Check -State $State -Level 'INFO' -Code 'HOST_CONTEXT' -Message ("ExecutionPolicy={0}, IsAdministrator={1}" -f $State.host.executionPolicy, $State.host.isAdmin)
}

function Test-WorkDirSafety {
    param([pscustomobject]$State, [string]$BaseDir)

    if (-not (Test-Path -LiteralPath $BaseDir -PathType Container)) {
        Add-Check -State $State -Level 'FAIL' -Code 'WORKDIR_MISSING' -Message ("WorkDir does not exist or is not a directory: {0}" -f $BaseDir)
        return $false
    }

    if ($BaseDir -match '[^\x20-\x7E]' -or $BaseDir -match '\s') {
        Add-Check -State $State -Level 'WARN' -Code 'WORKDIR_ASCII' -Message 'WorkDir contains non-ASCII characters or spaces. Recommend short ASCII path like C:\tb375fc.'
    } else {
        Add-Check -State $State -Level 'PASS' -Code 'WORKDIR_ASCII' -Message 'WorkDir is a clean ASCII path without spaces.'
    }

    if ($BaseDir.Length -gt 120) {
        Add-Check -State $State -Level 'WARN' -Code 'WORKDIR_LONG' -Message ("WorkDir path length is {0} chars (>120). Nested backup/image paths may hit Windows 260-char MAX_PATH limits." -f $BaseDir.Length)
    } else {
        Add-Check -State $State -Level 'PASS' -Code 'WORKDIR_LONG' -Message ("WorkDir path length is safe ({0} chars)." -f $BaseDir.Length)
    }

    if ($BaseDir -match '(?i)(\\|/)(OneDrive|Desktop|Program Files|Program Files \(x86\)|Windows)(\\|/|$)') {
        Add-Check -State $State -Level 'WARN' -Code 'WORKDIR_SYNC_OR_PROTECTED' -Message 'WorkDir is under a cloud-synced or OS-protected folder (OneDrive/Desktop/Program Files/Windows). Move to a local root folder like C:\tb375fc to avoid AV or sync locks.'
    }

    return $true
}

function Test-ConnectedDevices {
    param([pscustomobject]$State, [string]$AdbPath, [string]$FastbootPath)

    if ($AdbPath -ne '') {
        $res = Invoke-NativeReadOnly -ToolPath $AdbPath -Arguments @('devices')
        if ($res.exitCode -ne 0) {
            Add-Check -State $State -Level 'WARN' -Code 'ADB_DEVICES_ERR' -Message ("adb devices returned exit code {0}." -f $res.exitCode)
        } else {
            $devices = New-Object System.Collections.ArrayList
            foreach ($line in $res.lines) {
                $trimmed = $line.Trim()
                if ($trimmed -eq '' -or $trimmed -like 'List of devices*' -or $trimmed.StartsWith('*')) { continue }
                if ($trimmed -match '^(\S+)\s+(device|unauthorized|offline|recovery|sideload|bootloader)$') {
                    [void]$devices.Add([pscustomobject]@{ Serial = $Matches[1]; State = $Matches[2] })
                }
            }
            if ($devices.Count -eq 0) {
                Add-Check -State $State -Level 'INFO' -Code 'ADB_DEVICE_COUNT' -Message 'No ADB device currently attached.'
            } elseif ($devices.Count -eq 1) {
                $d = $devices[0]
                if ($d.State -eq 'device') {
                    Add-Check -State $State -Level 'PASS' -Code 'ADB_DEVICE_COUNT' -Message ("Single ADB device detected: {0} (state={1})." -f $d.Serial, $d.State)
                } else {
                    Add-Check -State $State -Level 'WARN' -Code 'ADB_DEVICE_COUNT' -Message ("Single ADB device detected: {0} (state={1}). Check USB debugging authorization on tablet." -f $d.Serial, $d.State)
                }
            } else {
                $serials = ($devices | ForEach-Object { "{0}({1})" -f $_.Serial, $_.State }) -join ', '
                Add-Check -State $State -Level 'FAIL' -Code 'ADB_DEVICE_COUNT' -Message ("Multiple ADB devices attached ({0}): {1}. Disconnect all other devices before proceeding." -f $devices.Count, $serials)
            }
        }
    }

    if ($FastbootPath -ne '') {
        $res = Invoke-NativeReadOnly -ToolPath $FastbootPath -Arguments @('devices')
        if ($res.exitCode -ne 0) {
            Add-Check -State $State -Level 'WARN' -Code 'FASTBOOT_DEVICES_ERR' -Message ("fastboot devices returned exit code {0}." -f $res.exitCode)
        } else {
            $fbDevices = New-Object System.Collections.ArrayList
            foreach ($line in $res.lines) {
                $trimmed = $line.Trim()
                if ($trimmed -eq '') { continue }
                if ($trimmed -match '^(\S+)\s+(fastboot|fastbootd|recovery|sideload)$') {
                    [void]$fbDevices.Add([pscustomobject]@{ Serial = $Matches[1]; State = $Matches[2] })
                }
            }
            if ($fbDevices.Count -eq 0) {
                Add-Check -State $State -Level 'INFO' -Code 'FASTBOOT_DEVICE_COUNT' -Message 'No Fastboot device currently attached.'
            } elseif ($fbDevices.Count -eq 1) {
                $d = $fbDevices[0]
                Add-Check -State $State -Level 'PASS' -Code 'FASTBOOT_DEVICE_COUNT' -Message ("Single Fastboot device detected: {0} ({1})." -f $d.Serial, $d.State)
            } else {
                $serials = ($fbDevices | ForEach-Object { $_.Serial }) -join ', '
                Add-Check -State $State -Level 'FAIL' -Code 'FASTBOOT_DEVICE_COUNT' -Message ("Multiple Fastboot devices attached ({0}): {1}. Disconnect all other devices before proceeding." -f $fbDevices.Count, $serials)
            }
        }
    }
}

function Invoke-CheckOnly {
    param([string]$BaseDir, [string]$ModeName = 'CheckOnly')
    $state = New-ReportState -Mode $ModeName -TargetPath $BaseDir

    if (-not $Json) {
        Write-Output "=== TB375FC Read-Only Preflight Check ==="
        Write-Output ("WorkDir: {0}" -f $BaseDir)
    }

    Test-HostEnvironment -State $state
    if (-not (Test-WorkDirSafety -State $state -BaseDir $BaseDir)) {
        if (-not $Json) {
            Write-Output ("Summary: PASS={0} WARN={1} FAIL={2}" -f $state.pass, $state.warn, $state.fail)
        }
        Write-ReportOutput -State $state -ExitCode 2
        return $state
    }

    $imageDirs = @($BaseDir, (Join-Path $BaseDir 'images'))
    $stockDirs = @($BaseDir, (Join-Path $BaseDir 'backup\stock-091'))

    # Check stock 091 rollback boot_a (supports both flat WorkDir and WorkDir\backup\stock-091)
    $stockBoot = Find-CandidateFile -Directories $stockDirs -FileName 'boot_a_stock_16020091.bin'
    if ($null -ne $stockBoot) {
        $stockLen = (Get-Item -LiteralPath $stockBoot).Length
        if ($stockLen -ne 67108864) {
            Add-Check -State $state -Level 'FAIL' -Code 'STOCK_BOOT_091' -Message ("Stock 091 rollback boot_a size {0} != expected 64 MiB (67108864): {1}" -f $stockLen, $stockBoot)
        } else {
            $h = (Get-FileHash -LiteralPath $stockBoot -Algorithm SHA256).Hash.ToLowerInvariant()
            if ($h.StartsWith('d791c0d8')) {
                Add-Check -State $state -Level 'PASS' -Code 'STOCK_BOOT_091' -Message ("Stock 091 rollback boot_a verified ({0}...) at {1}" -f $h.Substring(0, 12), $stockBoot)
            } else {
                Add-Check -State $state -Level 'FAIL' -Code 'STOCK_BOOT_091' -Message ("Stock 091 rollback boot_a sha256 mismatch: {0} ({1})" -f $h, $stockBoot)
            }
        }
    } else {
        Add-Check -State $state -Level 'WARN' -Code 'STOCK_BOOT_091' -Message 'Stock 091 rollback boot_a (boot_a_stock_16020091.bin) not found in WorkDir or WorkDir\backup\stock-091.'
    }

    # Check boot_a images and print seed pairing (supports both flat WorkDir and WorkDir\images)
    $foundBoot = 0
    foreach ($item in $SeedMatrix) {
        $p = Find-CandidateFile -Directories $imageDirs -FileName $item.File
        if ($null -ne $p) {
            $foundBoot++
            $len = (Get-Item -LiteralPath $p).Length
            $h = (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash.ToLowerInvariant()
            if ($len -ne $item.Size) {
                Add-Check -State $state -Level 'FAIL' -Code 'BOOT_A_IMAGE' -Message ("{0}: size {1} != expected 64 MiB ({2})" -f $item.File, $len, $item.Size)
            } elseif (-not $h.StartsWith($item.Sha256Prefix)) {
                Add-Check -State $state -Level 'FAIL' -Code 'BOOT_A_IMAGE' -Message ("{0}: sha256 {1}... != expected {2}..." -f $item.File, $h.Substring(0, 8), $item.Sha256Prefix)
            } else {
                Add-Check -State $state -Level 'PASS' -Code 'BOOT_A_IMAGE' -Message ("{0} [{1}] 64MiB sha256={2}... | REQUIRED data.dbr seed={3}" -f $item.File, $item.Generation, $h.Substring(0, 8), $item.Seed)
            }
        }
    }
    if ($foundBoot -eq 0) {
        Add-Check -State $state -Level 'WARN' -Code 'BOOT_A_IMAGE' -Message 'No finalized 64 MiB boot_a images found in WorkDir or WorkDir\images.'
    }

    # Check root images (supports both flat WorkDir and WorkDir\images)
    foreach ($root in $RootImages) {
        $p = Find-CandidateFile -Directories $imageDirs -FileName $root.File
        if ($null -ne $p) {
            $len = (Get-Item -LiteralPath $p).Length
            if ($len -eq $root.Size) {
                Add-Check -State $state -Level 'PASS' -Code 'ROOT_IMAGE_SIZE' -Message ("{0}: size verified ({1} bytes)." -f $root.File, $len)
            } else {
                Add-Check -State $state -Level 'FAIL' -Code 'ROOT_IMAGE_SIZE' -Message ("{0}: size {1} != expected {2}." -f $root.File, $len, $root.Size)
            }

            if ($VerifyRootHash) {
                $rh = (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash.ToLowerInvariant()
                if ($rh.StartsWith($root.Sha256Prefix)) {
                    Add-Check -State $state -Level 'PASS' -Code 'ROOT_IMAGE_HASH' -Message ("{0}: sha256 verified ({1}...)." -f $root.File, $rh.Substring(0, 12))
                } else {
                    Add-Check -State $state -Level 'FAIL' -Code 'ROOT_IMAGE_HASH' -Message ("{0}: sha256 {1}... != expected {2}..." -f $root.File, $rh.Substring(0, 8), $root.Sha256Prefix)
                }
            }

            if ($root.Sidecar -ne '') {
                $rootParent = Split-Path -Path $p -Parent
                $sc = Join-Path $rootParent $root.Sidecar
                if (Test-Path -LiteralPath $sc -PathType Leaf) {
                    Add-Check -State $state -Level 'PASS' -Code 'ROOT_SIDECAR' -Message ("Sidecar report present: {0}" -f $sc)
                } else {
                    Add-Check -State $state -Level 'FAIL' -Code 'ROOT_SIDECAR' -Message ("Missing required sidecar report beside root image: {0}" -f $sc)
                }
            }
        }
    }

    # Check host CLI tools and single-device attachment guardrail
    $adbPath = ''
    $fastbootPath = ''
    foreach ($tool in @('adb', 'fastboot')) {
        $cmds = @(Get-Command $tool -CommandType Application -ErrorAction SilentlyContinue)
        if ($cmds.Count -gt 0 -and -not [string]::IsNullOrEmpty($cmds[0].Source)) {
            $toolSource = $cmds[0].Source
            Add-Check -State $state -Level 'PASS' -Code ('TOOL_' + $tool.ToUpperInvariant()) -Message ("Tool available: {0} ({1})" -f $tool, $toolSource)
            if ($tool -eq 'adb') { $adbPath = $toolSource }
            if ($tool -eq 'fastboot') { $fastbootPath = $toolSource }
        } else {
            Add-Check -State $state -Level 'WARN' -Code ('TOOL_' + $tool.ToUpperInvariant()) -Message ("Tool not in PATH: {0}" -f $tool)
        }
    }
    Test-ConnectedDevices -State $state -AdbPath $adbPath -FastbootPath $fastbootPath

    # Discover companion precheck script if present
    $existingPrecheck = Join-Path $PSScriptRoot 'precheck-tb375fc.ps1'
    if (Test-Path -LiteralPath $existingPrecheck -PathType Leaf) {
        Add-Check -State $state -Level 'INFO' -Code 'COMPANION_PRECHECK' -Message ("Found companion precheck script: {0}" -f $existingPrecheck)
    }

    $rc = if ($state.fail -gt 0) { 1 } else { 0 }
    if ($ModeName -eq 'Agent') {
        $state.guardrails = $AgentGuardrails
    }

    if (-not $Json) {
        Write-Output ("Summary: PASS={0} WARN={1} FAIL={2}" -f $state.pass, $state.warn, $state.fail)
        if ($ModeName -eq 'Agent') {
            Write-Output ""
            Write-Output "=== Agent Mode Guardrails (TB375FC) ==="
            for ($i = 0; $i -lt $AgentGuardrails.Count; $i++) {
                Write-Output ("{0}. {1}" -f ($i + 1), $AgentGuardrails[$i])
            }
        }
    }

    Write-ReportOutput -State $state -ExitCode $rc
    return $state
}

function Invoke-VerifyBackup {
    param([string]$DirA, [string]$DirB)
    $state = New-ReportState -Mode 'VerifyBackup' -TargetPath ("{0} <-> {1}" -f $DirA, $DirB)

    if (-not $Json) {
        Write-Output "=== TB375FC Double-Copy Backup SHA-256 Verification ==="
        Write-Output ("Copy A: {0}" -f $DirA)
        Write-Output ("Copy B: {0}" -f $DirB)
    }

    if (-not (Test-Path -LiteralPath $DirA -PathType Container)) {
        Add-Check -State $state -Level 'FAIL' -Code 'BACKUP_DIR_A_MISSING' -Message ("Copy A directory does not exist: {0}" -f $DirA)
        Write-ReportOutput -State $state -ExitCode 2
        return 2
    }
    if (-not (Test-Path -LiteralPath $DirB -PathType Container)) {
        Add-Check -State $state -Level 'FAIL' -Code 'BACKUP_DIR_B_MISSING' -Message ("Copy B directory does not exist: {0}" -f $DirB)
        Write-ReportOutput -State $state -ExitCode 2
        return 2
    }

    $rootA = (Get-Item -LiteralPath $DirA).FullName.TrimEnd('\')
    $rootB = (Get-Item -LiteralPath $DirB).FullName.TrimEnd('\')

    if ($rootA.Equals($rootB, [StringComparison]::OrdinalIgnoreCase)) {
        Add-Check -State $state -Level 'FAIL' -Code 'BACKUP_SAME_DIR' -Message 'Copy A and Copy B resolve to the same directory. Two independent backup copies are required.'
        Write-ReportOutput -State $state -ExitCode 1
        return 1
    }
    if ($rootA.StartsWith($rootB + '\', [StringComparison]::OrdinalIgnoreCase) -or $rootB.StartsWith($rootA + '\', [StringComparison]::OrdinalIgnoreCase)) {
        Add-Check -State $state -Level 'FAIL' -Code 'BACKUP_NESTED_DIR' -Message 'Copy A and Copy B are nested inside each other. Store two independent copies in separate directories or media.'
        Write-ReportOutput -State $state -ExitCode 1
        return 1
    }

    $filesA = @(Get-ChildItem -LiteralPath $DirA -File -Recurse | Sort-Object FullName)
    $filesB = @(Get-ChildItem -LiteralPath $DirB -File -Recurse | Sort-Object FullName)

    if ($filesA.Count -eq 0) {
        Add-Check -State $state -Level 'FAIL' -Code 'BACKUP_EMPTY' -Message 'Copy A is empty.'
        Write-ReportOutput -State $state -ExitCode 1
        return 1
    }

    $mapA = @{}
    foreach ($f in $filesA) {
        $rel = $f.FullName.Substring($rootA.Length).TrimStart('\')
        $mapA[$rel] = $f.FullName
    }
    $mapB = @{}
    foreach ($f in $filesB) {
        $rel = $f.FullName.Substring($rootB.Length).TrimStart('\')
        $mapB[$rel] = $f.FullName
    }

    $mismatch = 0
    $verified = 0

    foreach ($rel in ($mapA.Keys | Sort-Object)) {
        if (-not $mapB.ContainsKey($rel)) {
            Add-Check -State $state -Level 'FAIL' -Code 'BACKUP_MISSING_B' -Message ("Missing in Copy B: {0}" -f $rel)
            $mismatch++
            continue
        }
        $ha = (Get-FileHash -LiteralPath $mapA[$rel] -Algorithm SHA256).Hash
        $hb = (Get-FileHash -LiteralPath $mapB[$rel] -Algorithm SHA256).Hash
        if ($ha -ne $hb) {
            Add-Check -State $state -Level 'FAIL' -Code 'BACKUP_HASH_MISMATCH' -Message ("SHA-256 mismatch for {0}: A={1} B={2}" -f $rel, $ha, $hb)
            $mismatch++
        } else {
            $verified++
        }
    }

    foreach ($rel in ($mapB.Keys | Sort-Object)) {
        if (-not $mapA.ContainsKey($rel)) {
            Add-Check -State $state -Level 'FAIL' -Code 'BACKUP_EXTRA_B' -Message ("Extra file only in Copy B: {0}" -f $rel)
            $mismatch++
        }
    }

    if (-not $Json) {
        Write-Output ("Backup Verification Summary: Verified={0} Mismatch={1}" -f $verified, $mismatch)
    }

    if ($mismatch -gt 0) {
        Write-ReportOutput -State $state -ExitCode 1
        return 1
    }

    Add-Check -State $state -Level 'PASS' -Code 'BACKUP_VERIFIED' -Message ("Both independent backup copies match byte-for-byte on SHA-256 ({0} files)." -f $verified)
    Write-ReportOutput -State $state -ExitCode 0
    return 0
}

# Validate mutually exclusive actions
$extraArgs = if ($null -ne $RemainingArgs) { @($RemainingArgs) } else { @() }
$actionCount = 0
if ($CheckOnly) { $actionCount++ }
if ($Agent) { $actionCount++ }
if ($VerifyBackup) { $actionCount++ }

if ($actionCount -gt 1) {
    $errState = New-ReportState -Mode 'InvalidArgs' -TargetPath $WorkDir
    Add-Check -State $errState -Level 'FAIL' -Code 'INVALID_ARGS' -Message 'Choose only one action: -CheckOnly, -Agent, or -VerifyBackup.'
    Write-ReportOutput -State $errState -ExitCode 2
    exit 2
}

if ($VerifyBackup) {
    $dirA = ''
    $dirB = ''
    if ($CopyA -ne '' -and $CopyB -ne '' -and $extraArgs.Count -eq 0) {
        $dirA = $CopyA
        $dirB = $CopyB
    } elseif ($CopyA -eq '' -and $CopyB -eq '' -and $extraArgs.Count -eq 2) {
        $dirA = $extraArgs[0]
        $dirB = $extraArgs[1]
    } else {
        $errState = New-ReportState -Mode 'VerifyBackup' -TargetPath $WorkDir
        Add-Check -State $errState -Level 'FAIL' -Code 'INVALID_ARGS' -Message 'Usage: -VerifyBackup <DirA> <DirB> or -VerifyBackup -CopyA <DirA> -CopyB <DirB>'
        Write-ReportOutput -State $errState -ExitCode 2
        exit 2
    }
    exit (Invoke-VerifyBackup -DirA $dirA -DirB $dirB)
}

if ($CopyA -ne '' -or $CopyB -ne '' -or $extraArgs.Count -gt 0) {
    $errState = New-ReportState -Mode 'InvalidArgs' -TargetPath $WorkDir
    Add-Check -State $errState -Level 'FAIL' -Code 'INVALID_ARGS' -Message 'Unexpected positional or backup arguments without -VerifyBackup.'
    Write-ReportOutput -State $errState -ExitCode 2
    exit 2
}

if ($Agent) {
    $res = Invoke-CheckOnly -BaseDir $WorkDir -ModeName 'Agent'
    exit $res.exitCode
}

# Default to -CheckOnly
$res = Invoke-CheckOnly -BaseDir $WorkDir -ModeName 'CheckOnly'
exit $res.exitCode
