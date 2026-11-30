[CmdletBinding()]
param(
    [Parameter(Mandatory,Position=0)][Alias('Path')][string]$ZipPath,
    [ValidatePattern('^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$')][string]$ExpectedVersion, [switch]$KeepExtracted
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
Add-Type -AssemblyName System.IO.Compression.FileSystem
$taskArchivePath = (Resolve-Path -LiteralPath $ZipPath).ProviderPath
if ((Get-Item -LiteralPath $taskArchivePath).Length -gt 30MB) { throw 'Portable ZIP exceeds the 30 MiB review budget.' }
$taskParent = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\','/')
$taskName = 'MediaView native 校验 ' + [Guid]::NewGuid().ToString('N')
$taskExtract = Join-Path $taskParent $taskName
$taskArchive = $null
$taskPayloadFiles = @('MediaView.exe','THIRD-PARTY-NOTICES.txt','licenses/nlohmann-json.txt')
$taskAllowedFiles = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
foreach ($taskNameToAllow in @($taskPayloadFiles) + @('package-manifest.json')) { $null = $taskAllowedFiles.Add($taskNameToAllow) }
function Assert-ObjectFields($Value, [string[]]$Fields, [string]$Label) {
    if ($null -eq $Value -or $Value -isnot [pscustomobject]) { throw "$Label must be a JSON object." }
    $names = @($Value.PSObject.Properties.Name)
    if ($names.Count -ne $Fields.Count) { throw "$Label has unexpected fields." }
    foreach ($field in $Fields) { if ($field -cnotin $names) { throw "$Label is missing field $field." } }
}
function Test-JsonInteger($Value) {
    return $Value -is [int] -or $Value -is [long] -or $Value -is [uint32] -or $Value -is [uint64]
}
function Assert-UniqueJsonProperties([System.Text.Json.JsonElement]$Element) {
    if ($Element.ValueKind -eq [System.Text.Json.JsonValueKind]::Object) {
        $names = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
        foreach ($property in $Element.EnumerateObject()) {
            if (-not $names.Add($property.Name)) { throw "Duplicate JSON property: $($property.Name)" }
            Assert-UniqueJsonProperties $property.Value
        }
    } elseif ($Element.ValueKind -eq [System.Text.Json.JsonValueKind]::Array) {
        foreach ($item in $Element.EnumerateArray()) { Assert-UniqueJsonProperties $item }
    }
}
function Read-NativeImports([string]$Path) {
    $bytes = [IO.File]::ReadAllBytes($Path)
    function U16([int]$p) { [BitConverter]::ToUInt16($bytes,$p) }
    function U32([int]$p) { [BitConverter]::ToUInt32($bytes,$p) }
    if ($bytes.Length -lt 64 -or (U16 0) -ne 0x5a4d) { throw 'Not a PE executable.' }
    $pe = U32 0x3c
    if ($pe + 264 -gt $bytes.Length -or (U32 $pe) -ne 0x4550 -or (U16 ($pe+4)) -ne 0x8664) { throw 'Executable must be native x64 PE.' }
    $optional = $pe + 24
    if ((U16 $optional) -ne 0x20b) { throw 'Executable must be PE32+.' }
    $directories = $optional + 112
    if ((U32 ($directories+14*8)) -ne 0) { throw 'Managed CLR payload is prohibited.' }
    if ((U32 ($directories+13*8)) -ne 0) { throw 'Unexpected delay-loaded imports; media APIs must be dynamically resolved.' }
    $sections = U16 ($pe+6)
    $sectionOffset = $optional + (U16 ($pe+20))
    function Offset([uint32]$rva) {
        for ($i=0; $i -lt $sections; $i++) {
            $s = $sectionOffset + 40*$i
            $virtual = U32 ($s+12); $size = U32 ($s+16); $raw = U32 ($s+20)
            if ($rva -ge $virtual -and $rva -lt $virtual+$size) { return [int]($raw+$rva-$virtual) }
        }
        throw "Invalid RVA $rva"
    }
    $imports = [Collections.Generic.List[string]]::new()
    $rva = U32 ($directories+8)
    if ($rva -ne 0) {
        $descriptor = Offset $rva
        while ((U32 ($descriptor+12)) -ne 0) {
            $start = Offset (U32 ($descriptor+12)); $end = $start
            while ($end -lt $bytes.Length -and $bytes[$end] -ne 0) { $end++ }
            if ($end -eq $bytes.Length) { throw 'Unterminated import.' }
            $imports.Add([Text.Encoding]::ASCII.GetString($bytes,$start,$end-$start))
            $descriptor += 20
        }
    }
    return $imports.ToArray()
}
try {
    $taskArchive = [IO.Compression.ZipFile]::OpenRead($taskArchivePath)
    # Validate entry paths and file limits before extracting any archive content.
    $taskPaths = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    $taskArchiveFiles = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    $taskExpanded = 0L
    foreach ($entry in $taskArchive.Entries) {
        $normalized = $entry.FullName.Replace('\','/')
        $isDirectory = $normalized.EndsWith('/')
        $name = $normalized.TrimEnd('/')
        if (-not $name -or [IO.Path]::IsPathRooted($name) -or $name.Contains(':')) { throw "Unsafe archive path: $name" }
        foreach ($part in $name.Split('/')) {
            if (-not $part -or $part -in '.', '..' -or $part.EndsWith('.') -or $part.EndsWith(' ') -or $part.IndexOfAny([IO.Path]::GetInvalidFileNameChars()) -ge 0 -or $part -match '^(?i:CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(?:\.|$)') { throw "Unsafe archive path: $name" }
        }
        $attributes = [BitConverter]::ToUInt32([BitConverter]::GetBytes([int]$entry.ExternalAttributes),0)
        if ((($attributes -shr 16) -band 0xf000) -eq 0xa000 -or ($attributes -band 0x400) -ne 0) { throw "Link in archive: $name" }
        if (-not $taskPaths.Add($name)) { throw "Duplicate archive entry: $name" }
        if ($isDirectory) {
            # ZIP implementations may include the one structural parent folder.
            # It is not a fifth payload file and must not carry hidden bytes.
            if ($name -cne 'licenses' -or $normalized -cne 'licenses/' -or $entry.Length -ne 0) { throw "Unexpected archive directory: $name" }
        } else {
            if (-not $taskAllowedFiles.Contains($name)) { throw "Unexpected archive file: $name" }
            if ($name -ceq 'package-manifest.json' -and $entry.Length -gt 64KB) { throw 'Package manifest is unexpectedly large.' }
            $null = $taskArchiveFiles.Add($name)
        }
        $taskExpanded += $entry.Length
        if ($taskExpanded -gt 50MB -or $taskPaths.Count -gt 100) { throw 'Native payload unexpectedly large.' }
    }
    foreach ($required in $taskAllowedFiles) { if (-not $taskArchiveFiles.Contains($required)) { throw "Missing archive file: $required" } }
    $taskArchive.Dispose(); $taskArchive = $null
    [IO.Compression.ZipFile]::ExtractToDirectory($taskArchivePath,$taskExtract)
    $taskManifestText = Get-Content -LiteralPath (Join-Path $taskExtract 'package-manifest.json') -Raw
    # Check duplicate properties before ConvertFrom-Json can collapse them.
    $taskJsonOptions = [System.Text.Json.JsonDocumentOptions]::new(); $taskJsonOptions.MaxDepth=16
    $taskJson = [System.Text.Json.JsonDocument]::Parse([string]$taskManifestText,$taskJsonOptions)
    try { Assert-UniqueJsonProperties $taskJson.RootElement } finally { $taskJson.Dispose() }
    $taskManifest = $taskManifestText | ConvertFrom-Json
    Assert-ObjectFields $taskManifest @('schemaVersion','version','architecture','backend','files') 'Package manifest'
    if (-not (Test-JsonInteger $taskManifest.schemaVersion) -or $taskManifest.schemaVersion -ne 1 -or
        $taskManifest.architecture -isnot [string] -or $taskManifest.architecture -cne 'x64' -or
        $taskManifest.backend -isnot [string] -or $taskManifest.backend -cne 'win32-wic-mf') { throw 'Invalid native package manifest.' }
    if ($taskManifest.version -isnot [string] -or $taskManifest.version -cnotmatch '^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$') { throw 'Invalid manifest version.' }
    if ($taskManifest.files -isnot [array] -or $taskManifest.files.Count -ne $taskPayloadFiles.Count) { throw 'Manifest must describe exactly three payload files.' }
    if ($ExpectedVersion -and $taskManifest.version -cne $ExpectedVersion) { throw 'Manifest version mismatch.' }
    $taskExpected = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    $null = $taskExpected.Add('package-manifest.json')
    foreach ($file in $taskManifest.files) {
        Assert-ObjectFields $file @('path','bytes','sha256') 'Manifest file entry'
        if ($file.path -isnot [string] -or $file.path -cnotin $taskPayloadFiles -or -not $taskArchiveFiles.Contains($file.path) -or -not $taskExpected.Add($file.path)) { throw "Invalid manifest path: $($file.path)" }
        if (-not (Test-JsonInteger $file.bytes) -or $file.bytes -lt 0 -or $file.bytes -gt 50MB) { throw "Invalid manifest byte count: $($file.path)" }
        if ($file.sha256 -isnot [string] -or $file.sha256 -cnotmatch '^[0-9a-fA-F]{64}$') { throw "Invalid manifest SHA-256: $($file.path)" }
        $path = Join-Path $taskExtract $file.path
        if ((Get-Item -LiteralPath $path).Length -ne $file.bytes -or (Get-FileHash -LiteralPath $path).Hash -ine $file.sha256) { throw "Payload checksum mismatch: $($file.path)" }
    }
    foreach ($file in Get-ChildItem -LiteralPath $taskExtract -File -Recurse) {
        $relative = [IO.Path]::GetRelativePath($taskExtract,$file.FullName).Replace('\','/')
        if (-not $taskExpected.Contains($relative)) { throw "Unmanifested file: $relative" }
        if (-not $taskAllowedFiles.Contains($relative)) { throw "Unexpected payload file: $relative" }
    }
    foreach ($required in $taskPayloadFiles) { if (-not $taskExpected.Contains($required)) { throw "Missing $required" } }
    $taskExe = Join-Path $taskExtract 'MediaView.exe'
    $taskImports = @(Read-NativeImports $taskExe)
    $taskAllowed = @('KERNEL32.dll','USER32.dll','GDI32.dll','ADVAPI32.dll','SHELL32.dll','SHLWAPI.dll','OLE32.dll','OLEAUT32.dll','COMCTL32.dll','COMDLG32.dll','DWMAPI.dll','UXTHEME.dll','IMM32.dll','UIAutomationCore.dll','D3D11.dll','DXGI.dll','D2D1.dll','DWRITE.dll','WINDOWSCODECS.dll','PROPSYS.dll','BCRYPT.dll','RPCRT4.dll','VERSION.dll','NTDLL.dll','WINMM.dll')
    foreach ($import in $taskImports) { if ($import -notin $taskAllowed -and $import -notmatch '^api-ms-win-') { throw "Unexpected import: $import" } }
    $taskFileVersion = (Get-Item -LiteralPath $taskExe).VersionInfo.FileVersion
    if ($taskFileVersion -ne $taskManifest.version) { throw "Executable version mismatch: $taskFileVersion" }
    [pscustomobject]@{Archive=$taskArchivePath;Version=$taskManifest.version;ArchiveBytes=(Get-Item -LiteralPath $taskArchivePath).Length;ExpandedBytes=$taskExpanded;Files=$taskExpected.Count;Imports=$taskImports;NativeX64=$true;SHA256=(Get-FileHash -LiteralPath $taskArchivePath).Hash.ToLowerInvariant();ExtractionPath=$(if($KeepExtracted){$taskExtract}else{$null})}
} finally {
    if ($taskArchive) { $taskArchive.Dispose() }
    if (-not $KeepExtracted -and (Test-Path -LiteralPath $taskExtract)) {
        $resolved = [IO.Path]::GetFullPath((Get-Item -LiteralPath $taskExtract).FullName)
        if ([IO.Path]::GetDirectoryName($resolved) -ne $taskParent -or [IO.Path]::GetFileName($resolved) -ne $taskName) { throw 'Unexpected cleanup path.' }
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
