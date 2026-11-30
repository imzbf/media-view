[CmdletBinding()]
param([switch]$IncludeInstaller)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$taskRoot = Split-Path $PSScriptRoot -Parent
$taskVswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $taskVswhere)) { throw 'Install Visual Studio 2022 Build Tools: Desktop development with C++, Windows SDK and CMake tools.' }
$taskVs = & $taskVswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $taskVs -or -not (Test-Path -LiteralPath (Join-Path $taskVs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'))) { throw 'MSVC x64 and CMake tools are required.' }
$taskJson = Join-Path $taskRoot 'apps\windows\third_party\nlohmann\json.hpp'
if ((Get-FileHash -LiteralPath $taskJson -Algorithm SHA256).Hash.ToLowerInvariant() -cne 'aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63') { throw 'Vendored nlohmann/json 3.12.0 header failed verification.' }
if ($IncludeInstaller) {
    $taskLock = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'windows-tools.lock.json') -Raw | ConvertFrom-Json
    $taskTools = Join-Path $taskRoot '.tools'
    $taskCompiler = Join-Path $taskTools 'inno\ISCC.exe'
    if (-not (Test-Path -LiteralPath $taskCompiler)) {
        $taskDownloads = Join-Path $taskTools 'downloads'
        New-Item -ItemType Directory -Force -Path $taskDownloads | Out-Null
        $taskInstaller = Join-Path $taskDownloads ([IO.Path]::GetFileName(([Uri]$taskLock.inno.url).AbsolutePath))
        if (-not (Test-Path -LiteralPath $taskInstaller)) { Invoke-WebRequest -Uri $taskLock.inno.url -OutFile $taskInstaller }
        if ((Get-FileHash -LiteralPath $taskInstaller -Algorithm SHA256).Hash -ine $taskLock.inno.hash) { throw 'Inno Setup checksum mismatch.' }
        $taskInstall = Start-Process -FilePath $taskInstaller -ArgumentList @('/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART','/CURRENTUSER',('/DIR="' + (Join-Path $taskTools 'inno') + '"')) -WindowStyle Hidden -PassThru -Wait
        if ($taskInstall.ExitCode -ne 0 -or -not (Test-Path -LiteralPath $taskCompiler)) { throw 'Inno Setup installation failed.' }
    }
}
Write-Host "Native Windows toolchain ready: $taskVs"
