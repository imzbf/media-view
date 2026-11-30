#Requires -Version 7.2
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$SetupPath,
    [string]$UpgradeSetupPath,
    [switch]$NativeUpgrade,
    [switch]$ExerciseLegacyProtection,
    [switch]$PreflightOnly
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$taskRoot = Split-Path $PSScriptRoot -Parent
$taskBuild = [IO.Path]::GetFullPath((Join-Path $taskRoot 'build'))
$taskRun = Join-Path $taskBuild ('installer-check-' + [Guid]::NewGuid().ToString('N'))
$taskInstall = Join-Path $taskRun 'MediaView install'
$taskUninstallSubkey = 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{B584AC30-FCEF-48BB-9DBD-CE6EA40D702A}_is1'
$taskClassSubkeys = @('Software\Classes\MediaView.Media', 'Software\Classes\Applications\MediaView.exe')
$taskRecordDirectory = Join-Path $env:LOCALAPPDATA 'MediaView'
$taskMarker = Join-Path $taskRecordDirectory ('installer-check-' + [Guid]::NewGuid().ToString('N') + '.json')
$taskMarkerContents = '{"purpose":"MediaView installer preservation verification"}'
$taskExtensions = @('.jpg','.jpeg','.jpe','.png','.heic','.heif','.gif','.tif','.tiff','.webp','.dng','.cr2','.cr3','.nef','.nrw','.arw','.sr2','.srf','.raf','.orf','.rw2','.rwl','.pef','.srw','.3fr','.fff','.iiq','.raw','.mp4','.mov','.m4v')
$taskRegistryViews = @([Microsoft.Win32.RegistryView]::Registry64, [Microsoft.Win32.RegistryView]::Registry32)
$taskRegistryHives = @([Microsoft.Win32.RegistryHive]::CurrentUser, [Microsoft.Win32.RegistryHive]::LocalMachine)
$taskStartMenuShortcut = Join-Path ([Environment]::GetFolderPath('Programs')) 'MediaView.lnk'
$taskShortcutPaths = @(
    foreach ($folder in @('Programs','CommonPrograms','DesktopDirectory','CommonDesktopDirectory')) {
        $directory = [Environment]::GetFolderPath([Environment+SpecialFolder]$folder)
        if ($directory) { Join-Path $directory 'MediaView.lnk'; Join-Path $directory 'MediaView' }
    }
) | Sort-Object -Unique

function Read-RegistryKey([Microsoft.Win32.RegistryHive]$Hive, [Microsoft.Win32.RegistryView]$View, [string]$Subkey) {
    $base = [Microsoft.Win32.RegistryKey]::OpenBaseKey($Hive, $View)
    try {
        $key = $base.OpenSubKey($Subkey, $false)
        if (-not $key) { return $null }
        try {
            $values = [ordered]@{}
            foreach ($name in $key.GetValueNames() | Sort-Object) {
                $values[$name] = $key.GetValue($name, $null, [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
            }
            return ,$values
        } finally { $key.Dispose() }
    } finally { $base.Dispose() }
}

function Read-DefaultAssociations {
    $defaults = [ordered]@{}
    foreach ($extension in $taskExtensions) {
        foreach ($hive in $taskRegistryHives) {
            foreach ($view in $taskRegistryViews) {
                $key = Read-RegistryKey $hive $view ('Software\Classes\' + $extension)
                $defaults["$hive/$view/$extension"] = if ($null -ne $key -and $key.Contains('')) { $key[''] } else { $null }
            }
        }
        $choice = Read-RegistryKey CurrentUser Registry64 ('Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\' + $extension + '\UserChoice')
        $defaults["UserChoice/$extension"] = $choice
    }
    return $defaults | ConvertTo-Json -Depth 6 -Compress
}

function Assert-NoExistingInstallation {
    if (Get-Process -Name MediaView -ErrorAction SilentlyContinue) {
        throw 'Close MediaView before running installer verification.'
    }
    foreach ($hive in $taskRegistryHives) {
        foreach ($view in $taskRegistryViews) {
            foreach ($subkey in @($taskUninstallSubkey) + $taskClassSubkeys + @('Software\Microsoft\Windows\CurrentVersion\App Paths\MediaView.exe')) {
                if ($null -ne (Read-RegistryKey $hive $view $subkey)) {
                    throw "An existing MediaView installation must be preserved; use a clean account for this check: $hive/$view/$subkey"
                }
            }
            foreach ($extension in $taskExtensions) {
                $key = Read-RegistryKey $hive $view ('Software\Classes\' + $extension + '\OpenWithProgids')
                if ($null -ne $key -and $key.Contains('MediaView.Media')) {
                    throw "An existing MediaView Open With registration must be preserved: $hive/$view/$extension"
                }
            }
        }
    }
    $locations = @((Join-Path $env:LOCALAPPDATA 'Programs\MediaView')) + @($taskShortcutPaths)
    foreach ($programRoot in @($env:ProgramFiles, [Environment]::GetEnvironmentVariable('ProgramFiles(x86)'))) {
        if ($programRoot) { $locations += Join-Path $programRoot 'MediaView' }
    }
    foreach ($location in $locations | Sort-Object -Unique) {
        if (Test-Path -LiteralPath $location) {
            throw "An existing MediaView installation must be preserved; use a clean account for this check: $location"
        }
    }
}

function Assert-OwnedInstallDirectory {
    $resolved = [IO.Path]::GetFullPath($taskInstall)
    if (-not $resolved.StartsWith($taskBuild + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase) -or
        [IO.Path]::GetDirectoryName($resolved) -ne $taskRun -or (Test-Path -LiteralPath $taskRun -PathType Leaf)) {
        throw 'Unexpected verification installation directory.'
    }
    foreach ($path in @($taskBuild,$taskRun,$taskInstall)) {
        if ((Test-Path -LiteralPath $path) -and
            ((Get-Item -LiteralPath $path -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Verification installation directory is a reparse point: $path"
        }
    }
    return $resolved
}

function Read-UserRecordSnapshot {
    if (-not (Test-Path -LiteralPath $taskRecordDirectory)) { return '[]' }
    $root = Get-Item -LiteralPath $taskRecordDirectory -Force
    if (-not $root.PSIsContainer -or ($root.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw 'The user record location is not an ordinary directory; use a clean account for installer verification.'
    }
    $entries = @(
        foreach ($entry in Get-ChildItem -LiteralPath $taskRecordDirectory -Recurse -Force | Sort-Object FullName) {
            if ($entry.Attributes -band [IO.FileAttributes]::ReparsePoint) {
                throw "The user record tree contains a reparse point; verification did not follow it: $($entry.FullName)"
            }
            if ($entry.FullName -eq $taskMarker) { continue }
            [ordered]@{
                path = [IO.Path]::GetRelativePath($taskRecordDirectory, $entry.FullName)
                directory = $entry.PSIsContainer
                bytes = if ($entry.PSIsContainer) { 0 } else { $entry.Length }
                sha256 = if ($entry.PSIsContainer) { $null } else { (Get-FileHash -LiteralPath $entry.FullName -Algorithm SHA256).Hash.ToLowerInvariant() }
            }
        }
    )
    return ConvertTo-Json -InputObject $entries -Depth 5 -Compress
}

function Assert-RecordsPreserved {
    if ((Read-UserRecordSnapshot) -cne $taskOriginalRecords) { throw 'Installer operation changed pre-existing user records.' }
    if (-not (Test-Path -LiteralPath $taskMarker -PathType Leaf) -or
        [IO.File]::ReadAllText($taskMarker) -cne $taskMarkerContents) { throw 'Installer operation removed or changed the user-record preservation marker.' }
}

function Read-OwnedRegistration {
    $registration = Read-RegistryKey CurrentUser Registry64 $taskUninstallSubkey
    if ($null -eq $registration -or -not $registration.Contains('InstallLocation') -or
        [string]::IsNullOrWhiteSpace($registration['InstallLocation']) -or
        [IO.Path]::GetFullPath([string]$registration['InstallLocation']).TrimEnd('\') -ne $taskInstall.TrimEnd('\')) {
        throw 'Installer did not register the isolated verification location in HKCU.'
    }
    return ,$registration
}

function Run-Setup([string]$Path, [string]$LogName) {
    $null = Assert-OwnedInstallDirectory
    $arguments = @('/VERYSILENT','/SUPPRESSMSGBOXES','/SP-','/NORESTART','/NORESTARTAPPLICATIONS',
        '/NOCLOSEAPPLICATIONS','/CURRENTUSER','/NOICONS','/TASKS=""',('/DIR="' + $taskInstall + '"'),
        ('/LOG="' + (Join-Path $taskRun $LogName) + '"'))
    $process = Start-Process -FilePath $Path -ArgumentList $arguments -WindowStyle Hidden -Wait -PassThru
    if ($process.ExitCode -ne 0) { throw "Installer returned $($process.ExitCode). See $LogName." }
    if (-not (Test-Path -LiteralPath (Join-Path $taskRun $LogName) -PathType Leaf)) { throw "Installer log is missing: $LogName" }
    if (-not (Test-Path -LiteralPath (Join-Path $taskInstall 'MediaView.exe') -PathType Leaf)) { throw 'Installed executable is missing.' }
    $registration = Read-OwnedRegistration
    foreach ($view in $taskRegistryViews) {
        if ($null -ne (Read-RegistryKey LocalMachine $view $taskUninstallSubkey)) { throw 'The installer created a machine-wide product registration.' }
    }
    $expectedCommand = '"' + (Join-Path $taskInstall 'MediaView.exe') + '" "%1"'
    foreach ($subkey in $taskClassSubkeys) {
        $command = Read-RegistryKey CurrentUser Registry64 ($subkey + '\shell\open\command')
        if ($null -eq $command -or -not $command.Contains('') -or $command[''] -cne $expectedCommand) {
            throw "Open With command is incorrect: $subkey"
        }
    }
    foreach ($extension in $taskExtensions) {
        $key = Read-RegistryKey CurrentUser Registry64 ('Software\Classes\' + $extension + '\OpenWithProgids')
        if ($null -eq $key -or -not $key.Contains('MediaView.Media')) { throw "Missing Open With candidate for $extension." }
    }
    # /NOICONS suppresses {group} entries, not the {autoprograms} entry used here.
    if (-not (Test-Path -LiteralPath $taskStartMenuShortcut -PathType Leaf)) { throw 'The per-user Start Menu shortcut is missing.' }
    $shell = New-Object -ComObject WScript.Shell
    $link = $null
    try {
        $link = $shell.CreateShortcut($taskStartMenuShortcut)
        if ([IO.Path]::GetFullPath($link.TargetPath) -ne (Join-Path $taskInstall 'MediaView.exe')) { throw 'The Start Menu shortcut points to a different application.' }
    } finally {
        if ($null -ne $link) { [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($link) }
        [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($shell)
    }
    foreach ($shortcut in $taskShortcutPaths) {
        if ($shortcut -ne $taskStartMenuShortcut -and (Test-Path -LiteralPath $shortcut)) { throw "Silent installation created an unexpected desktop or common shortcut: $shortcut" }
    }
    if (Get-Process -Name MediaView -ErrorAction SilentlyContinue) { throw 'Silent installation unexpectedly started MediaView.' }
    if ((Read-DefaultAssociations) -cne $taskOriginalDefaults) { throw 'Installation changed default file associations.' }
    Assert-RecordsPreserved
    if (-not $registration.Contains('DisplayVersion') -or [string]::IsNullOrWhiteSpace($registration['DisplayVersion'])) {
        throw 'Installed DisplayVersion is missing.'
    }
    $registeredVersion = [version]$registration['DisplayVersion']
    $fileVersion = [version](Get-Item -LiteralPath (Join-Path $taskInstall 'MediaView.exe')).VersionInfo.FileVersion
    if ($fileVersion.ToString(3) -ne $registeredVersion.ToString(3)) { throw 'Installed executable version differs from the registered installer version.' }
    return [string]$registration['DisplayVersion']
}

$taskSetup = (Resolve-Path -LiteralPath $SetupPath).ProviderPath
$taskUpgrade = if ($UpgradeSetupPath) { (Resolve-Path -LiteralPath $UpgradeSetupPath).ProviderPath } else { $taskSetup }
foreach ($setup in @($taskSetup,$taskUpgrade)) {
    if (-not (Test-Path -LiteralPath $setup -PathType Leaf) -or [IO.Path]::GetExtension($setup) -ine '.exe') {
        throw "Expected an installer executable: $setup"
    }
}
Assert-NoExistingInstallation
$null = Assert-OwnedInstallDirectory
$taskOriginalDefaults = Read-DefaultAssociations
$taskOriginalRecords = Read-UserRecordSnapshot
if ($PreflightOnly) { Write-Host 'Installer verification preflight passed; no installation or user-data changes were made.'; return }

New-Item -ItemType Directory -Path $taskRun -Force | Out-Null
$taskOriginalDefaults | Set-Content -LiteralPath (Join-Path $taskRun 'default-associations-before.json') -Encoding utf8NoBOM
$taskOriginalRecords | Set-Content -LiteralPath (Join-Path $taskRun 'records-before.json') -Encoding utf8NoBOM
$taskReport = [ordered]@{
    Status = 'running'
    StartedUtc = [DateTime]::UtcNow.ToString('O')
    SetupSHA256 = (Get-FileHash -LiteralPath $taskSetup -Algorithm SHA256).Hash.ToLowerInvariant()
    UpgradeSetupSHA256 = (Get-FileHash -LiteralPath $taskUpgrade -Algorithm SHA256).Hash.ToLowerInvariant()
    InitialVersion = $null
    VersionAfter = $null
    UpgradeTested = [bool]$UpgradeSetupPath
    ReinstallTested = -not [bool]$UpgradeSetupPath
    PerUserInstallation = $false
    DefaultAssociationsUnchanged = $false
    OpenWithExtensions = $taskExtensions.Count
    UninstallPreservedRecords = $false
    RegistrationRemoved = $false
    InstalledBytes = 0
    LegacyBytesRemoved = 0
    LegacyProtectionTested = $false
    LogDirectory = $taskRun
}
$taskErrors = [Collections.Generic.List[string]]::new()
$taskAttempted = $false
$taskMarkerCreated = $false
try {
    New-Item -ItemType Directory -Path $taskRecordDirectory -Force | Out-Null
    $markerStream = [IO.File]::Open($taskMarker, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
    try {
        $markerBytes = [Text.Encoding]::UTF8.GetBytes($taskMarkerContents)
        $markerStream.Write($markerBytes, 0, $markerBytes.Length)
        $taskMarkerCreated = $true
    } finally { $markerStream.Dispose() }
    $taskAttempted = $true
    $taskReport.InitialVersion = Run-Setup $taskSetup 'install.log'
    $taskReport.InitialExecutableSHA256 = (Get-FileHash -LiteralPath (Join-Path $taskInstall 'MediaView.exe') -Algorithm SHA256).Hash.ToLowerInvariant()
    $taskInitialBytes = (Get-ChildItem -LiteralPath $taskInstall -Recurse -File | Measure-Object Length -Sum).Sum
    if ($ExerciseLegacyProtection) {
        if (-not $NativeUpgrade -or -not $UpgradeSetupPath) { throw 'Legacy protection requires NativeUpgrade and UpgradeSetupPath.' }
        Set-Content -LiteralPath (Join-Path $taskInstall 'user-unknown.txt') -Value 'preserve unknown installation file' -Encoding utf8NoBOM
        $taskModifiedLegacy = Join-Path $taskInstall 'THIRD-PARTY-NOTICES.md'
        Add-Content -LiteralPath $taskModifiedLegacy -Value 'test: user modified legacy file' -Encoding utf8NoBOM
        $taskModifiedHash = (Get-FileHash -LiteralPath $taskModifiedLegacy).Hash
        $taskLegacyTools = Join-Path $taskInstall 'tools'
        $taskToolsBackup = Join-Path $taskRun 'legacy-tools-outside-install'
        $taskExternalTarget = Join-Path $taskRun 'external-link-target'
        New-Item -ItemType Directory -Path (Join-Path $taskExternalTarget 'ffmpeg') -Force | Out-Null
        Copy-Item -LiteralPath (Join-Path $taskLegacyTools 'ffmpeg\ffmpeg.exe') -Destination (Join-Path $taskExternalTarget 'ffmpeg\ffmpeg.exe')
        if ([IO.Path]::GetDirectoryName([IO.Path]::GetFullPath($taskLegacyTools)) -ne $taskInstall -or [IO.Path]::GetDirectoryName([IO.Path]::GetFullPath($taskToolsBackup)) -ne $taskRun) { throw 'Unexpected legacy protection path.' }
        Move-Item -LiteralPath $taskLegacyTools -Destination $taskToolsBackup
        New-Item -ItemType Junction -Path $taskLegacyTools -Target $taskExternalTarget | Out-Null
    }
    $taskReport.VersionAfter = Run-Setup $taskUpgrade 'upgrade.log'
    if ($NativeUpgrade) {
        foreach ($legacy in @('coreclr.dll','hostfxr.dll','libvlc','third-party-sources')) {
            if (Test-Path -LiteralPath (Join-Path $taskInstall $legacy)) { throw "Native upgrade retained legacy payload: $legacy" }
        }
        if ($ExerciseLegacyProtection) {
            if (-not (Test-Path -LiteralPath (Join-Path $taskInstall 'user-unknown.txt')) -or (Get-FileHash -LiteralPath $taskModifiedLegacy).Hash -cne $taskModifiedHash -or -not (Test-Path -LiteralPath (Join-Path $taskExternalTarget 'ffmpeg\ffmpeg.exe'))) { throw 'Native upgrade removed a protected file.' }
            $taskReport.LegacyProtectionTested = $true
            # Detach only the verified test junction before invoking the uninstaller.
            if ([IO.Path]::GetDirectoryName([IO.Path]::GetFullPath($taskLegacyTools)) -ne $taskInstall -or -not ((Get-Item -LiteralPath $taskLegacyTools -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw 'Unexpected test junction.' }
            [IO.Directory]::Delete($taskLegacyTools)
        }
        $taskReport.InstalledBytes = (Get-ChildItem -LiteralPath $taskInstall -Recurse -File | Measure-Object Length -Sum).Sum
        $taskReport.LegacyBytesRemoved = $taskInitialBytes - $taskReport.InstalledBytes
        if ($taskReport.InstalledBytes -gt 50MB) { throw 'Native upgrade remains larger than 50 MiB.' }
    } else {
        $taskReport.InstalledBytes = (Get-ChildItem -LiteralPath $taskInstall -Recurse -File | Measure-Object Length -Sum).Sum
    }
    if ($UpgradeSetupPath -and [version]$taskReport.VersionAfter -le [version]$taskReport.InitialVersion) {
        throw 'The upgrade installer did not increase the registered version.'
    }
    if (-not $UpgradeSetupPath -and $taskReport.VersionAfter -cne $taskReport.InitialVersion) {
        throw 'Reinstalling the same package changed the registered version.'
    }
    $taskReport.PerUserInstallation = $true
    $taskReport.InstalledExecutableSHA256 = (Get-FileHash -LiteralPath (Join-Path $taskInstall 'MediaView.exe') -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($UpgradeSetupPath -and $taskReport.InitialExecutableSHA256 -eq $taskReport.InstalledExecutableSHA256) { throw 'The upgrade installer did not replace the application executable.' }
} catch {
    $taskErrors.Add($_.Exception.Message)
} finally {
    if ($taskAttempted) {
        try {
            $ownedInstall = Assert-OwnedInstallDirectory
            $uninstallerPath = Join-Path $ownedInstall 'unins000.exe'
            if (Test-Path -LiteralPath $uninstallerPath -PathType Leaf) {
                if ((Get-Item -LiteralPath $uninstallerPath -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
                    throw 'Refusing to execute a reparse-point verification uninstaller.'
                }
                $registered = Read-RegistryKey CurrentUser Registry64 $taskUninstallSubkey
                if ($null -ne $registered) { $null = Read-OwnedRegistration }
                $uninstaller = Start-Process -FilePath $uninstallerPath -ArgumentList @(
                    '/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART',
                    ('/LOG="' + (Join-Path $taskRun 'uninstall.log') + '"')) -WindowStyle Hidden -Wait -PassThru
                if ($uninstaller.ExitCode -ne 0) { throw "Uninstaller returned $($uninstaller.ExitCode)." }
                if (-not (Test-Path -LiteralPath (Join-Path $taskRun 'uninstall.log') -PathType Leaf)) { throw 'Uninstaller log is missing.' }
            }
            foreach ($hive in $taskRegistryHives) {
                foreach ($view in $taskRegistryViews) {
                    foreach ($subkey in @($taskUninstallSubkey) + $taskClassSubkeys) {
                        if ($null -ne (Read-RegistryKey $hive $view $subkey)) { throw "Uninstall retained product registration: $hive/$view/$subkey" }
                    }
                    foreach ($extension in $taskExtensions) {
                        $key = Read-RegistryKey $hive $view ('Software\Classes\' + $extension + '\OpenWithProgids')
                        if ($null -ne $key -and $key.Contains('MediaView.Media')) { throw "Uninstall retained Open With entry: $hive/$view/$extension" }
                    }
                }
            }
            if (Test-Path -LiteralPath (Join-Path $taskInstall 'MediaView.exe')) { throw 'Installed app remains after uninstall.' }
            foreach ($shortcut in $taskShortcutPaths) {
                if (Test-Path -LiteralPath $shortcut) { throw "Uninstall retained a product shortcut: $shortcut" }
            }
            $taskReport.RegistrationRemoved = $true
        } catch { $taskErrors.Add('Cleanup: ' + $_.Exception.Message) }
    }
    try {
        if ((Read-DefaultAssociations) -cne $taskOriginalDefaults) { throw 'Installer verification changed default file associations.' }
        $taskReport.DefaultAssociationsUnchanged = $true
        if ($taskMarkerCreated) { Assert-RecordsPreserved } elseif ((Read-UserRecordSnapshot) -cne $taskOriginalRecords) {
            throw 'Installer verification changed pre-existing user records.'
        }
        $taskReport.UninstallPreservedRecords = $true
    } catch { $taskErrors.Add('Preservation: ' + $_.Exception.Message) }
    if ($taskMarkerCreated) {
        try {
            if ((Test-Path -LiteralPath $taskMarker -PathType Leaf) -and [IO.File]::ReadAllText($taskMarker) -ceq $taskMarkerContents) {
                Remove-Item -LiteralPath $taskMarker
            }
        } catch { $taskErrors.Add('Marker cleanup: ' + $_.Exception.Message) }
    }
    $taskReport.Status = if ($taskErrors.Count -eq 0) { 'passed' } else { 'failed' }
    $taskReport.Errors = @($taskErrors)
    $taskReport.FinishedUtc = [DateTime]::UtcNow.ToString('O')
    $taskReport | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $taskRun 'result.json') -Encoding utf8NoBOM
}
if ($taskErrors.Count -gt 0) { throw ("Installer verification failed: " + ($taskErrors -join ' | ') + ". Report: " + (Join-Path $taskRun 'result.json')) }
[PSCustomObject]$taskReport
