$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$taskRoot = Split-Path $PSScriptRoot -Parent
$taskSource = Join-Path $taskRoot 'shared\assets\icon.png'
$taskDestination = Join-Path $taskRoot 'apps\windows\Packaging\AppIcon.ico'
New-Item -ItemType Directory -Force -Path (Split-Path $taskDestination) | Out-Null
$taskImage = [Drawing.Image]::FromFile($taskSource)
$taskFrames = [Collections.Generic.List[byte[]]]::new()
try {
    foreach ($size in @(16,24,32,48,64,128,256)) {
        $bitmap = [Drawing.Bitmap]::new($size,$size,[Drawing.Imaging.PixelFormat]::Format32bppArgb)
        $graphics = [Drawing.Graphics]::FromImage($bitmap)
        $memory = [IO.MemoryStream]::new()
        try {
            $graphics.CompositingMode = [Drawing.Drawing2D.CompositingMode]::SourceCopy
            $graphics.InterpolationMode = [Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
            $graphics.DrawImage($taskImage,0,0,$size,$size)
            $bitmap.Save($memory,[Drawing.Imaging.ImageFormat]::Png)
            $taskFrames.Add($memory.ToArray())
        } finally { $memory.Dispose(); $graphics.Dispose(); $bitmap.Dispose() }
    }
} finally { $taskImage.Dispose() }
$taskStream = [IO.File]::Create($taskDestination)
$taskWriter = [IO.BinaryWriter]::new($taskStream)
try {
    $taskWriter.Write([uint16]0); $taskWriter.Write([uint16]1); $taskWriter.Write([uint16]$taskFrames.Count)
    $offset = 6 + 16 * $taskFrames.Count
    $sizes = @(16,24,32,48,64,128,256)
    for ($i=0; $i -lt $taskFrames.Count; $i++) {
        $encodedSize = if ($sizes[$i] -eq 256) { 0 } else { $sizes[$i] }
        $taskWriter.Write([byte]$encodedSize); $taskWriter.Write([byte]$encodedSize)
        $taskWriter.Write([byte]0); $taskWriter.Write([byte]0)
        $taskWriter.Write([uint16]1); $taskWriter.Write([uint16]32)
        $taskWriter.Write([uint32]$taskFrames[$i].Length); $taskWriter.Write([uint32]$offset)
        $offset += $taskFrames[$i].Length
    }
    foreach ($frame in $taskFrames) { $taskWriter.Write($frame) }
} finally { $taskWriter.Dispose(); $taskStream.Dispose() }
Write-Host "Generated $taskDestination"
