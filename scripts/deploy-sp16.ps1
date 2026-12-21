<#
.SYNOPSIS
    One-command deployment of Live Sixteen (livesp16) to a FAT32 USB stick or directly over SSH via bootmenu `ctl update`.
.EXAMPLE
    .\scripts\deploy-sp16.ps1 -Mode usb -Source nightly -AsDev -WithBootmenu
.EXAMPLE
    .\scripts\deploy-sp16.ps1 -Mode usb -Source nightly -Channel twl -WithBootmenu
.EXAMPLE
    .\scripts\deploy-sp16.ps1 -Mode ssh -Source nightly -AsDev
.EXAMPLE
    .\scripts\deploy-sp16.ps1 -Mode ssh -Source nightly -Channel twl
.EXAMPLE
    .\scripts\deploy-sp16.ps1 -Mode usb -Source local -Drive E: -Eject
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [ValidateSet('usb', 'ssh')]
    [string]$Mode,

    [ValidateSet('nightly', 'release', 'artifact', 'local')]
    [string]$Source = 'nightly',

    [ValidateSet('base', 'twl')]
    [string]$Channel = 'base',

    [string]$Tag = '',
    [string]$RunId = '',
    [string]$Branch = 'main',
    [string]$Repo = 'labestiaroot/livesp16',
    [string]$BootmenuRepo = 'labestiaroot/bootmenu',
    [string]$LocalPath = '',
    [string]$Slot = 'livesp16',
    [switch]$AsDev,

    [string]$Drive = '',
    [switch]$WithBootmenu,
    [switch]$Eject,

    [string]$TargetHost = '',
    [string]$SshUser = 'root',
    [string]$SshKey = '',
    [switch]$DryRun
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Require-Command {
    param([string]$Name)
    $cmd = Get-Command $Name -ErrorAction SilentlyContinue
    if (-not $cmd) {
        throw "Required command '$Name' was not found on PATH."
    }
    return $cmd.Source
}

function Assert-ValidSlot {
    param([string]$Name)
    if ([string]::IsNullOrEmpty($Name) -or $Name -eq '.' -or $Name -eq '..' -or $Name.Contains('..') -or $Name.StartsWith('-') -or $Name -notmatch '^[A-Za-z0-9._-]+$') {
        throw "Invalid slot name '$Name'. Use only letters, digits, '.', '_', or '-' (cannot be '.' or '..', contain '..', or start with '-')."
    }
}

function Assert-ArmelElf {
    param([string]$Path)
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        throw "Binary not found: $Path"
    }
    $info = Get-Item -LiteralPath $Path
    if ($info.Length -lt 65536) {
        throw "Binary '$Path' is too small ($($info.Length) bytes) to be a valid livesp16 ARM executable."
    }
    $header = New-Object byte[] 20
    $fs = [System.IO.File]::OpenRead($Path)
    try {
        $read = $fs.Read($header, 0, 20)
    } finally {
        $fs.Dispose()
    }
    if ($read -lt 20) {
        throw "Failed to read ELF header from '$Path'."
    }
    if ($header[0] -ne 0x7F -or $header[1] -ne 0x45 -or $header[2] -ne 0x4C -or $header[3] -ne 0x46) {
        throw "'$Path' is not an ELF binary (missing ELF magic)."
    }
    if ($header[4] -ne 1) {
        throw "'$Path' is not a 32-bit ELF (EI_CLASS=$($header[4]); expected 1 for ARM32 armel)."
    }
    if ($header[5] -ne 1) {
        throw "'$Path' is not little-endian (EI_DATA=$($header[5]); expected 1)."
    }
    $eMachine = [uint16]$header[18] -bor ([uint16]$header[19] -shl 8)
    if ($eMachine -ne 40) {
        throw "'$Path' is not an ARM ELF (e_machine=$eMachine; expected 40 for EM_ARM)."
    }
}

function Assert-Sha256MatchesFile {
    param(
        [string]$SumsPath,
        [string]$TargetName,
        [string]$ActualPath
    )
    if (-not (Test-Path -LiteralPath $SumsPath -PathType Leaf)) {
        throw "SHA256SUMS manifest not found at '$SumsPath'."
    }
    $expected = $null
    foreach ($line in (Get-Content -LiteralPath $SumsPath -Encoding UTF8)) {
        if ($line -match '^\s*([0-9a-fA-F]{64})\s+\*?(.+?)\s*$') {
            $hash = $Matches[1].ToLowerInvariant()
            $file = [System.IO.Path]::GetFileName($Matches[2].Trim())
            if ($file -eq $TargetName) {
                $expected = $hash
                break
            }
        }
    }
    if (-not $expected) {
        throw "Could not find entry for '$TargetName' inside '$SumsPath'."
    }
    $actual = (Get-FileHash -LiteralPath $ActualPath -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actual -ne $expected) {
        throw "SHA-256 mismatch for '$TargetName'! Expected $expected, got $actual."
    }
    return $actual
}

function Format-WinArg {
    param([string]$Arg)
    if ($Arg -eq '') { return '""' }
    if ($Arg -notmatch '[\s"]') { return $Arg }
    $escaped = $Arg -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1'
    return '"' + $escaped + '"'
}

function Resolve-UsbDrive {
    param([string]$RequestedDrive)
    $removable = @(Get-CimInstance -ClassName Win32_LogicalDisk | Where-Object { $_.DriveType -eq 2 })
    if ($RequestedDrive) {
        $norm = $RequestedDrive.Trim().TrimEnd('\').ToUpperInvariant()
        if ($norm.Length -eq 1) { $norm = "${norm}:" }
        if ($norm -eq 'C:') {
            throw "Refusing to target system drive C:."
        }
        $match = @($removable | Where-Object { $_.DeviceID.ToUpperInvariant() -eq $norm })
        if ($match.Count -eq 0) {
            $avail = if ($removable.Count -gt 0) { ($removable | ForEach-Object { "$($_.DeviceID) ($($_.FileSystem))" }) -join ', ' } else { 'none' }
            throw "Drive '$norm' is not a mounted removable USB drive. Available removable drives: $avail"
        }
        if ($match[0].FileSystem -ne 'FAT32') {
            throw "Drive '$norm' is formatted as '$($match[0].FileSystem)'. Pioneer DJ TORAIZ SP-16 requires FAT32 (MBR)."
        }
        return $norm
    }

    $fat32 = @($removable | Where-Object { $_.FileSystem -eq 'FAT32' -and $_.DeviceID.ToUpperInvariant() -ne 'C:' })
    if ($fat32.Count -eq 0) {
        throw "No removable FAT32 USB drive detected. Plug in a FAT32 USB stick or pass -Drive X:."
    }
    if ($fat32.Count -gt 1) {
        $list = ($fat32 | ForEach-Object { "$($_.DeviceID) [$($_.VolumeName)]" }) -join ', '
        throw "Multiple removable FAT32 drives detected ($list). Please specify -Drive X:."
    }
    return $fat32[0].DeviceID.ToUpperInvariant()
}

$NightlyTag = if ($Channel -eq 'twl') { 'nightly-twl' } else { 'nightly' }
if ($Channel -eq 'twl' -and -not $PSBoundParameters.ContainsKey('Branch')) {
    $Branch = 'two-layer'
}
if ($AsDev) {
    $Slot = if ($Channel -eq 'twl') { 'livesp16-twl-dev' } else { 'livesp16-dev' }
} elseif ($Channel -eq 'twl' -and -not $PSBoundParameters.ContainsKey('Slot')) {
    $Slot = 'livesp16-twl'
}
Assert-ValidSlot -Name $Slot

$RepoRoot = Split-Path -Parent $PSScriptRoot
$StageDir = Join-Path ([System.IO.Path]::GetTempPath()) ("livesp16-deploy-" + [System.Guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Path $StageDir -Force | Out-Null

try {
    $BinaryPath = ''
    $VerifiedSha = ''

    switch ($Source) {
        'local' {
            $BinaryPath = if ($LocalPath) { $LocalPath } else { Join-Path $RepoRoot 'deliverables\unit-armel\livesp16' }
            Write-Host "[deploy] Using local binary: $BinaryPath"
        }
        'nightly' {
            $null = Require-Command 'gh'
            Write-Host "[deploy] Downloading '$NightlyTag' pre-release from $Repo ..."
            & gh release download $NightlyTag --repo $Repo --pattern 'livesp16' --pattern 'SHA256SUMS' --dir $StageDir --clobber
            if ($LASTEXITCODE -ne 0) { throw "Failed to download '$NightlyTag' release from $Repo." }
            $BinaryPath = Join-Path $StageDir 'livesp16'
            $VerifiedSha = Assert-Sha256MatchesFile -SumsPath (Join-Path $StageDir 'SHA256SUMS') -TargetName 'livesp16' -ActualPath $BinaryPath
        }
        'release' {
            $null = Require-Command 'gh'
            $resolvedTag = $Tag
            if (-not $resolvedTag) {
                $releasesJson = & gh release list --repo $Repo --limit 20 --json tagName,isPrerelease,isDraft
                if ($LASTEXITCODE -ne 0) { throw "Failed to list releases from $Repo." }
                $releases = $releasesJson | ConvertFrom-Json
                $stable = @($releases | Where-Object { -not $_.isPrerelease -and -not $_.isDraft })
                if ($stable.Count -eq 0) {
                    throw "No stable release found on $Repo. Use -Source nightly or specify -Tag."
                }
                $resolvedTag = $stable[0].tagName
            }
            Write-Host "[deploy] Downloading release '$resolvedTag' from $Repo ..."
            & gh release download $resolvedTag --repo $Repo --pattern 'livesp16' --pattern 'SHA256SUMS' --dir $StageDir --clobber
            if ($LASTEXITCODE -ne 0) { throw "Failed to download release '$resolvedTag' from $Repo." }
            $BinaryPath = Join-Path $StageDir 'livesp16'
            $VerifiedSha = Assert-Sha256MatchesFile -SumsPath (Join-Path $StageDir 'SHA256SUMS') -TargetName 'livesp16' -ActualPath $BinaryPath
        }
        'artifact' {
            $null = Require-Command 'gh'
            $resolvedRun = $RunId
            if (-not $resolvedRun) {
                $runsJson = & gh run list --repo $Repo --workflow ci.yml --branch $Branch --status success --limit 1 --json databaseId
                if ($LASTEXITCODE -ne 0) { throw "Failed to query CI runs from $Repo." }
                $runs = $runsJson | ConvertFrom-Json
                if (-not $runs -or $runs.Count -eq 0) {
                    throw "No successful ci.yml run found on branch '$Branch' in $Repo."
                }
                $resolvedRun = [string]$runs[0].databaseId
            }
            Write-Host "[deploy] Downloading 'armel-binary' artifact from run $resolvedRun ($Repo) ..."
            & gh run download $resolvedRun --repo $Repo --name armel-binary --dir $StageDir
            if ($LASTEXITCODE -ne 0) { throw "Failed to download armel-binary artifact from run $resolvedRun." }
            $BinaryPath = Join-Path $StageDir 'livesp16'
        }
    }

    Assert-ArmelElf -Path $BinaryPath
    $SourceSha = if ($VerifiedSha) { $VerifiedSha } else { (Get-FileHash -LiteralPath $BinaryPath -Algorithm SHA256).Hash.ToLowerInvariant() }
    $SizeMB = [math]::Round(((Get-Item -LiteralPath $BinaryPath).Length / 1MB), 2)
    Write-Host "[preflight] OK: ARM32 LE ELF ($SizeMB MiB), SHA-256: $SourceSha"

    if ($Mode -eq 'usb') {
        $DriveRoot = Resolve-UsbDrive -RequestedDrive $Drive
        $DestPath = Join-Path $DriveRoot $Slot
        $TmpPath = Join-Path $DriveRoot "$Slot.tmp"

        if ($WithBootmenu -and -not (Test-Path -LiteralPath (Join-Path $DriveRoot 'autoexec.bin'))) {
            if ($DryRun) {
                Write-Host "[DRY-RUN] autoexec.bin missing on $DriveRoot; would download latest release from $BootmenuRepo and install to $DriveRoot\autoexec.bin"
            } else {
                $null = Require-Command 'gh'
                $bmDir = Join-Path $StageDir 'bootmenu'
                New-Item -ItemType Directory -Path $bmDir -Force | Out-Null
                $bmTag = (& gh release view --repo $BootmenuRepo --json tagName -q '.tagName').Trim()
                if ($LASTEXITCODE -ne 0 -or -not $bmTag) {
                    throw "Failed to resolve latest release tag from $BootmenuRepo."
                }
                Write-Host "[bootmenu] Installing autoexec.bin ($bmTag) from $BootmenuRepo ..."
                & gh release download $bmTag --repo $BootmenuRepo --pattern 'autoexec.bin' --pattern 'SHA256SUMS' --dir $bmDir --clobber
                if ($LASTEXITCODE -ne 0) { throw "Failed to download bootmenu $bmTag." }
                $bmBin = Join-Path $bmDir 'autoexec.bin'
                $bmSha = Assert-Sha256MatchesFile -SumsPath (Join-Path $bmDir 'SHA256SUMS') -TargetName 'autoexec.bin' -ActualPath $bmBin
                $bmTmp = Join-Path $DriveRoot 'autoexec.bin.tmp'
                $bmDst = Join-Path $DriveRoot 'autoexec.bin'
                Copy-Item -LiteralPath $bmBin -Destination $bmTmp -Force
                $writtenBmSha = (Get-FileHash -LiteralPath $bmTmp -Algorithm SHA256).Hash.ToLowerInvariant()
                if ($writtenBmSha -ne $bmSha) {
                    Remove-Item -LiteralPath $bmTmp -Force -ErrorAction SilentlyContinue
                    throw "USB write verification failed for autoexec.bin."
                }
                Move-Item -LiteralPath $bmTmp -Destination $bmDst -Force
                Write-Host "[bootmenu] Installed $bmDst (SHA-256: $bmSha)"
            }
        }

        if ($DryRun) {
            Write-Host "[DRY-RUN] Would write '$BinaryPath' atomically to '$DestPath' (SHA-256: $SourceSha)."
            if ($Eject) {
                Write-Host "[DRY-RUN] Would safely eject '$DriveRoot'."
            }
            return
        }

        Write-Host "[usb] Writing '$Slot' to $DriveRoot ..."
        Copy-Item -LiteralPath $BinaryPath -Destination $TmpPath -Force
        $writtenSha = (Get-FileHash -LiteralPath $TmpPath -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($writtenSha -ne $SourceSha) {
            Remove-Item -LiteralPath $TmpPath -Force -ErrorAction SilentlyContinue
            throw "USB write verification failed! Expected $SourceSha, got $writtenSha."
        }
        Move-Item -LiteralPath $TmpPath -Destination $DestPath -Force
        Write-Host "[usb] Deployed '$DestPath' (verified SHA-256: $writtenSha)."

        if ($Eject) {
            $shell = New-Object -ComObject Shell.Application
            $ns = $shell.Namespace(17)
            $driveForShell = if ($DriveRoot.EndsWith('\')) { $DriveRoot } else { "$DriveRoot\" }
            $item = $ns.ParseName($driveForShell)
            if ($item) {
                $item.InvokeVerb('Eject')
                Write-Host "[usb] Eject requested for $DriveRoot."
            }
        }
    } else {
        $sshExe = Require-Command 'ssh'
        $Target = if ($TargetHost) { $TargetHost } elseif ($env:SP16_IP) { $env:SP16_IP } else { '169.254.16.16' }
        $sshArgs = @('-o', 'BatchMode=yes', '-o', 'ConnectTimeout=5')
        if ($SshKey) {
            $sshArgs += @('-i', $SshKey)
        }
        $remote = "$SshUser@$Target"

        if ($DryRun) {
            Write-Host "[DRY-RUN] Would stream '$BinaryPath' (SHA-256: $SourceSha) via: ssh $($sshArgs -join ' ') $remote `"ctl update $Slot`""
            return
        }

        Write-Host "[ssh] Checking bootmenu ctl on $remote ..."
        & $sshExe @sshArgs $remote 'ctl status'
        if ($LASTEXITCODE -ne 0) {
            throw "SSH preflight failed against $remote. Ensure SP-16 is running a Dropbear bootmenu dev image and Ethernet Link ($Target) is up."
        }

        Write-Host "[ssh] Streaming '$Slot' ($SizeMB MiB) to $remote (`ctl update $Slot`) ..."
        $psi = New-Object System.Diagnostics.ProcessStartInfo
        $psi.FileName = $sshExe
        $psi.Arguments = (($sshArgs + @($remote, "ctl update $Slot")) | ForEach-Object { Format-WinArg $_ }) -join ' '
        $psi.UseShellExecute = $false
        $psi.RedirectStandardInput = $true
        $psi.RedirectStandardOutput = $true
        $psi.RedirectStandardError = $true

        $proc = [System.Diagnostics.Process]::Start($psi)
        $fs = [System.IO.File]::OpenRead($BinaryPath)
        try {
            $fs.CopyTo($proc.StandardInput.BaseStream)
            $proc.StandardInput.BaseStream.Flush()
        } finally {
            $fs.Dispose()
            $proc.StandardInput.BaseStream.Close()
        }

        $stderrTask = $proc.StandardError.ReadToEndAsync()
        $stdout = $proc.StandardOutput.ReadToEnd()
        $proc.WaitForExit()
        $stderr = $stderrTask.GetAwaiter().GetResult()

        if ($stdout) { Write-Host $stdout.TrimEnd() }
        if ($stderr) { Write-Host $stderr.TrimEnd() }
        if ($proc.ExitCode -ne 0) {
            throw "ssh ctl update exited with code $($proc.ExitCode)."
        }

        Write-Host "[ssh] Verifying unit status and recent log ..."
        & $sshExe @sshArgs $remote 'ctl status && ctl log 15'
    }
} finally {
    if (Test-Path -LiteralPath $StageDir) {
        Remove-Item -LiteralPath $StageDir -Recurse -Force -ErrorAction SilentlyContinue
    }
}
