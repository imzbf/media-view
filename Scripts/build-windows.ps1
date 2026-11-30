[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidatePattern('^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$')][string]$Version,
    [switch]$NoSetup, [switch]$SkipTests
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$taskRoot = Split-Path $PSScriptRoot -Parent
if (-not $NoSetup) { & (Join-Path $PSScriptRoot 'setup-windows.ps1') -IncludeInstaller }
& (Join-Path $PSScriptRoot 'native-build.ps1') -Version $Version -Test:(-not $SkipTests)
$taskVswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
$taskVs = & $taskVswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$taskCmake = Join-Path $taskVs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
# Stage each package separately so previous builds cannot contribute stale files.
$taskStage = Join-Path $taskRoot ('build\windows-native\publish-' + [Guid]::NewGuid().ToString('N'))
$taskRelease = Join-Path $taskRoot 'build\release'
New-Item -ItemType Directory -Force -Path $taskStage,$taskRelease | Out-Null
& $taskCmake --install (Join-Path $taskRoot 'build\windows-native') --config Release --prefix $taskStage
if ($LASTEXITCODE -ne 0) { throw 'Native staging failed.' }
$taskFiles = @(Get-ChildItem -LiteralPath $taskStage -Recurse -File | ForEach-Object {
    [ordered]@{ path = [IO.Path]::GetRelativePath($taskStage,$_.FullName).Replace('\','/'); bytes = $_.Length; sha256 = (Get-FileHash -LiteralPath $_.FullName).Hash.ToLowerInvariant() }
})
[ordered]@{ schemaVersion=1; version=$Version; architecture='x64'; backend='win32-wic-mf'; files=$taskFiles } | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $taskStage 'package-manifest.json') -Encoding utf8NoBOM
$taskZip = Join-Path $taskRelease "MediaView-$Version-windows-x64.zip"
Compress-Archive -Path (Join-Path $taskStage '*') -DestinationPath $taskZip -CompressionLevel Optimal -Force
$taskReport = & (Join-Path $PSScriptRoot 'verify-windows-package.ps1') -ZipPath $taskZip -ExpectedVersion $Version
if (-not $NoSetup) {
    $taskCompiler = Join-Path $taskRoot '.tools\inno\ISCC.exe'
    if (-not (Test-Path -LiteralPath $taskCompiler)) { throw 'Run Scripts/setup-windows.ps1 -IncludeInstaller first.' }
    & $taskCompiler "/DAppVersion=$Version" "/DPublishDir=$taskStage" "/DOutputDir=$taskRelease" (Join-Path $taskRoot 'apps\windows\Packaging\MediaView.iss')
    if ($LASTEXITCODE -ne 0) { throw 'Native installer compilation failed.' }
    $taskSetup = Join-Path $taskRelease "MediaView-$Version-windows-x64-setup.exe"
    if ((Get-Item -LiteralPath $taskSetup).Length -gt 30MB) { throw 'Installer exceeds the 30 MiB review budget.' }
    $taskReport | Add-Member -NotePropertyName InstallerBytes -NotePropertyValue (Get-Item -LiteralPath $taskSetup).Length
    $taskReport | Add-Member -NotePropertyName InstallerSHA256 -NotePropertyValue (Get-FileHash -LiteralPath $taskSetup).Hash.ToLowerInvariant()
}
$taskReport | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $taskRoot 'build\native-package-verification.json') -Encoding utf8NoBOM
$taskReport | Format-List
Write-Host "Published native Windows files: $taskRelease"
