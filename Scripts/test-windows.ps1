[CmdletBinding()]
param([ValidateSet('Release','Debug')][string]$Configuration = 'Release', [switch]$NoSetup)
$ErrorActionPreference = 'Stop'
if (-not $NoSetup) { & (Join-Path $PSScriptRoot 'setup-windows.ps1') }
& (Join-Path $PSScriptRoot 'native-build.ps1') -Configuration $Configuration -Test
