[CmdletBinding()]
param(
    [string]$Version = '1.1.0',
    [ValidateSet('Release','Debug')][string]$Configuration = 'Release',
    [string[]]$Targets = @(),
    [switch]$Test,
    [switch]$ConfigureOnly
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$taskRoot = Split-Path $PSScriptRoot -Parent
$taskVswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $taskVswhere)) { throw 'Install Visual Studio 2022 Build Tools with Desktop development with C++.' }
$taskVs = & $taskVswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $taskVs) { throw 'The MSVC x64 toolchain is missing.' }
$taskCmake = Join-Path $taskVs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
$taskCtest = Join-Path (Split-Path $taskCmake) 'ctest.exe'
if (-not (Test-Path -LiteralPath $taskCmake)) { throw 'Install the C++ CMake tools component in Visual Studio Build Tools.' }
$taskBuild = Join-Path $taskRoot 'build\windows-native'
$taskSource = [IO.Path]::GetFullPath((Join-Path $taskRoot 'apps\windows'))
$taskConfigureArgs = @('-S', $taskSource, '-B', $taskBuild, '-G', 'Visual Studio 17 2022', '-A', 'x64', "-DMEDIAVIEW_VERSION=$Version", '-DBUILD_TESTING=ON')
$taskCache = Join-Path $taskBuild 'CMakeCache.txt'
# CMake records an absolute source path; refresh its cache after a checkout moves.
if (Test-Path -LiteralPath $taskCache) {
    $taskCachedHome = Get-Content -LiteralPath $taskCache | Where-Object { $_ -match '^CMAKE_HOME_DIRECTORY:[^=]+=' } | Select-Object -First 1
    if ($taskCachedHome) {
        $taskCachedSource = [IO.Path]::GetFullPath($taskCachedHome.Substring($taskCachedHome.IndexOf('=') + 1))
        if (-not [string]::Equals($taskCachedSource.TrimEnd([char[]]'\/'), $taskSource.TrimEnd([char[]]'\/'), [StringComparison]::OrdinalIgnoreCase)) {
            Write-Host 'Windows source directory changed; refreshing the CMake configuration.'
            $taskConfigureArgs += '--fresh'
        }
    }
}
& $taskCmake @taskConfigureArgs
if ($LASTEXITCODE -ne 0) { throw 'Native configure failed.' }
if ($ConfigureOnly) { return }
$taskArgs = @('--build', $taskBuild, '--config', $Configuration, '--parallel', '4')
if ($Targets.Count -gt 0) { $taskArgs += @('--target') + $Targets }
& $taskCmake @taskArgs
if ($LASTEXITCODE -ne 0) { throw 'Native build failed.' }
if ($Test) {
    New-Item -ItemType Directory -Force -Path (Join-Path $taskRoot 'build\TestResults') | Out-Null
    & $taskCtest --test-dir $taskBuild -C $Configuration --output-on-failure --output-junit (Join-Path $taskRoot 'build\TestResults\native.xml')
    if ($LASTEXITCODE -ne 0) { throw 'Native tests failed.' }
}
