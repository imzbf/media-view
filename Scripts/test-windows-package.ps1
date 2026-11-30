[CmdletBinding()]
param(
    # Read an already-built executable. This test never invokes a compiler,
    # setup bootstrapper, application process, or installer.
    [string]$Executable,
    [string]$ReportPath,
    [switch]$KeepWork
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
Add-Type -AssemblyName System.IO.Compression.FileSystem
$taskRoot = Split-Path $PSScriptRoot -Parent
if (-not $Executable) { $Executable = Join-Path $taskRoot 'build\windows-native\Release\MediaView.exe' }
$taskExe = (Resolve-Path -LiteralPath $Executable).ProviderPath
$taskVersion = (Get-Item -LiteralPath $taskExe).VersionInfo.FileVersion
if ($taskVersion -notmatch '^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$') { throw 'Supply an existing native MediaView executable with a three-part file version.' }
$taskParent = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\','/')
$taskName = 'MediaView-package-tests-' + [Guid]::NewGuid().ToString('N')
$taskWork = Join-Path $taskParent $taskName
$taskResults = [Collections.Generic.List[object]]::new()
New-Item -ItemType Directory -Path $taskWork | Out-Null
$taskVerifier = Join-Path $PSScriptRoot 'verify-windows-package.ps1'

function New-Package([string]$Name, [scriptblock]$ChangeManifest = {}, [scriptblock]$ChangeEntries = {}, [bool]$DirectoryEntry = $false) {
    $entries = [ordered]@{
        'MediaView.exe' = [IO.File]::ReadAllBytes($taskExe)
        'THIRD-PARTY-NOTICES.txt' = [Text.Encoding]::UTF8.GetBytes('Synthetic package validation notice.')
        'licenses/nlohmann-json.txt' = [Text.Encoding]::UTF8.GetBytes('Synthetic package validation license.')
    }
    $manifest = [ordered]@{ schemaVersion=1; version=$taskVersion; architecture='x64'; backend='win32-wic-mf'; files=@() }
    foreach ($key in @($entries.Keys)) {
        $sha = [Security.Cryptography.SHA256]::Create()
        try { $hash = [Convert]::ToHexString($sha.ComputeHash([byte[]]$entries[$key])).ToLowerInvariant() } finally { $sha.Dispose() }
        $manifest.files += [ordered]@{ path=$key; bytes=[long]$entries[$key].Length; sha256=$hash }
    }
    & $ChangeManifest $manifest
    $entries['package-manifest.json'] = [Text.Encoding]::UTF8.GetBytes(($manifest | ConvertTo-Json -Depth 10))
    & $ChangeEntries $entries
    $path = Join-Path $taskWork ($Name + '.zip')
    $archive = [IO.Compression.ZipFile]::Open($path,[IO.Compression.ZipArchiveMode]::Create)
    try {
        if ($DirectoryEntry) { $null = $archive.CreateEntry('licenses/') }
        foreach ($key in @($entries.Keys)) {
            $entry = $archive.CreateEntry($key,[IO.Compression.CompressionLevel]::Optimal)
            $stream = $entry.Open()
            try { $data = [byte[]]$entries[$key]; $stream.Write($data,0,$data.Length) } finally { $stream.Dispose() }
        }
    } finally { $archive.Dispose() }
    return $path
}
function Check-Package([string]$Name, [bool]$Accept, [scriptblock]$ChangeManifest = {}, [scriptblock]$ChangeEntries = {}, [string]$ExpectedError = '', [bool]$DirectoryEntry = $false) {
    $path = New-Package $Name $ChangeManifest $ChangeEntries $DirectoryEntry
    $errorMessage = $null
    try { $report = & $taskVerifier -ZipPath $path -ExpectedVersion $taskVersion }
    catch { $errorMessage = $_.Exception.Message }
    if ($Accept -and $errorMessage) { throw "$Name unexpectedly rejected: $errorMessage" }
    if (-not $Accept -and -not $errorMessage) { throw "$Name unexpectedly accepted." }
    if (-not $Accept -and $ExpectedError -and $errorMessage -notmatch $ExpectedError) { throw "$Name rejected for unexpected reason: $errorMessage" }
    if ($Accept -and ($report.Files -ne 4 -or -not $report.NativeX64)) { throw "$Name returned incomplete verification." }
    $taskResults.Add([ordered]@{ name=$Name; passed=$true; expected=$(if($Accept){'accept'}else{'reject'}); detail=$errorMessage })
    Write-Host "PASS $Name"
}

try {
    Check-Package -Name valid-four-files -Accept $true
    Check-Package -Name valid-structural-directory -Accept $true -DirectoryEntry $true
    Check-Package -Name extra-executable -Accept $false -ChangeEntries { param($e) $e['helper.exe']=[byte[]](1,2,3) } -ExpectedError 'Unexpected archive file'
    Check-Package -Name extra-binary -Accept $false -ChangeEntries { param($e) $e['payload.bin']=[byte[]](1,2,3) } -ExpectedError 'Unexpected archive file'
    Check-Package -Name wrong-file-case -Accept $false -ChangeEntries { param($e) $data=$e['MediaView.exe']; $e.Remove('MediaView.exe'); $e['mediaview.exe']=$data } -ExpectedError 'Unexpected archive file'
    Check-Package -Name missing-license -Accept $false -ChangeEntries { param($e) $e.Remove('licenses/nlohmann-json.txt') } -ExpectedError 'Missing archive file'
    Check-Package -Name traversal -Accept $false -ChangeEntries { param($e) $e['../outside.exe']=[byte[]](1) } -ExpectedError 'Unsafe archive path'
    Check-Package -Name reserved-name -Accept $false -ChangeEntries { param($e) $e['CON.txt']=[byte[]](1) } -ExpectedError 'Unsafe archive path'
    Check-Package -Name extra-directory -Accept $false -ChangeEntries { param($e) $e['extra/']=[byte[]]@() } -ExpectedError 'Unexpected archive directory'
    Check-Package -Name directory-with-data -Accept $false -ChangeEntries { param($e) $e['licenses/']=[byte[]](1) } -ExpectedError 'Unexpected archive directory'
    Check-Package -Name schema-as-string -Accept $false -ChangeManifest { param($m) $m.schemaVersion='1' } -ExpectedError 'Invalid native package manifest'
    Check-Package -Name unknown-root-field -Accept $false -ChangeManifest { param($m) $m.extra=$true } -ExpectedError 'unexpected fields'
    Check-Package -Name unknown-file-field -Accept $false -ChangeManifest { param($m) $m.files[0].extra=$true } -ExpectedError 'unexpected fields'
    Check-Package -Name manifest-object-instead-of-array -Accept $false -ChangeManifest { param($m) $m.files=$m.files[0] } -ExpectedError 'exactly three payload files'
    Check-Package -Name manifest-file-count -Accept $false -ChangeManifest { param($m) $m.files=@($m.files[0],$m.files[1]) } -ExpectedError 'exactly three payload files'
    Check-Package -Name manifest-duplicate-path -Accept $false -ChangeManifest { param($m) $m.files[1].path=$m.files[0].path } -ExpectedError 'Invalid manifest path'
    Check-Package -Name manifest-self-entry -Accept $false -ChangeManifest { param($m) $m.files[0].path='package-manifest.json' } -ExpectedError 'Invalid manifest path'
    Check-Package -Name wrong-backend-case -Accept $false -ChangeManifest { param($m) $m.backend='WIN32-WIC-MF' } -ExpectedError 'Invalid native package manifest'
    Check-Package -Name invalid-version -Accept $false -ChangeManifest { param($m) $m.version='01.1.0' } -ExpectedError 'Invalid manifest version'
    Check-Package -Name bytes-string -Accept $false -ChangeManifest { param($m) $m.files[0].bytes=[string]$m.files[0].bytes } -ExpectedError 'Invalid manifest byte count'
    Check-Package -Name bytes-negative -Accept $false -ChangeManifest { param($m) $m.files[0].bytes=-1 } -ExpectedError 'Invalid manifest byte count'
    Check-Package -Name bytes-fractional -Accept $false -ChangeManifest { param($m) $m.files[0].bytes=1.5 } -ExpectedError 'Invalid manifest byte count'
    Check-Package -Name sha-malformed -Accept $false -ChangeManifest { param($m) $m.files[0].sha256='xyz' } -ExpectedError 'Invalid manifest SHA-256'
    Check-Package -Name sha-wrong -Accept $false -ChangeManifest { param($m) $m.files[0].sha256='0'*64 } -ExpectedError 'Payload checksum mismatch'
    Check-Package -Name bytes-wrong -Accept $false -ChangeManifest { param($m) $m.files[0].bytes++ } -ExpectedError 'Payload checksum mismatch'
    Check-Package -Name duplicate-json-field -Accept $false -ChangeEntries { param($e) $json=[Text.Encoding]::UTF8.GetString($e['package-manifest.json']);$json=$json.Replace('"schemaVersion": 1','"schemaVersion": 0, "schemaVersion": 1');$e['package-manifest.json']=[Text.Encoding]::UTF8.GetBytes($json) } -ExpectedError 'Duplicate JSON property'

    # Execute the actual installer guard from the production AST, with NoSetup
    # set and an empty tools path. This verifies the skipped branch without
    # executing the build, cmake staging, compiler, or installer.
    $parseErrors = $null; $tokens = $null
    $buildAst = [Management.Automation.Language.Parser]::ParseFile((Join-Path $PSScriptRoot 'build-windows.ps1'),[ref]$tokens,[ref]$parseErrors)
    if ($parseErrors.Count) { throw 'build-windows.ps1 has syntax errors.' }
    $compilerCall = @($buildAst.FindAll({param($a) $a -is [Management.Automation.Language.CommandAst] -and $a.Extent.Text -match '^&\s+\$taskCompiler\b'},$true))
    if ($compilerCall.Count -ne 1) { throw 'Expected one installer compiler invocation.' }
    $ancestor = $compilerCall[0].Parent
    while ($ancestor -and $ancestor -isnot [Management.Automation.Language.IfStatementAst]) { $ancestor=$ancestor.Parent }
    if (-not $ancestor -or $ancestor.Clauses.Count -ne 1 -or $ancestor.Clauses[0].Item1.Extent.Text -notmatch '^-not\s+\$NoSetup$') { throw 'Installer invocation is not guarded by -not $NoSetup.' }
    $NoSetup=$true
    & ([scriptblock]::Create($ancestor.Extent.Text))
    $taskResults.Add([ordered]@{name='NoSetup-skips-installer-stage';passed=$true;expected='skip';detail='Actual guarded production statement ran without tools or installer invocation.'})
    Write-Host 'PASS NoSetup-skips-installer-stage'

    $summary=[ordered]@{ date=(Get-Date -Format o); executable=$taskExe; executableSHA256=(Get-FileHash -LiteralPath $taskExe).Hash.ToLowerInvariant(); version=$taskVersion; passed=$taskResults.Count; failed=0; tests=@($taskResults); workPath=$(if($KeepWork){$taskWork}else{$null}) }
    if ($ReportPath) { $summary | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $ReportPath -Encoding utf8NoBOM }
    [pscustomobject]$summary
} finally {
    if (-not $KeepWork -and (Test-Path -LiteralPath $taskWork)) {
        $resolved=[IO.Path]::GetFullPath((Get-Item -LiteralPath $taskWork).FullName)
        if ([IO.Path]::GetDirectoryName($resolved) -ne $taskParent -or [IO.Path]::GetFileName($resolved) -ne $taskName) { throw 'Unexpected package test cleanup path.' }
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
