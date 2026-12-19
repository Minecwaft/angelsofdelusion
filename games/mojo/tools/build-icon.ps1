[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Disc,
    [Parameter(Mandatory)][string]$DiscBin,
    [Parameter(Mandatory)][string]$MojoDisc,
    [Parameter(Mandatory)][string]$OutputPng,
    [Parameter(Mandatory)][string]$OutputIcon
)

$ErrorActionPreference = 'Stop'

foreach ($inputPath in @($Disc, $DiscBin)) {
    if (!(Test-Path -LiteralPath $inputPath -PathType Leaf)) {
        throw "Cannot build the Mojo executable icon: original disc file is missing: $inputPath"
    }
}
if (!(Test-Path -LiteralPath $MojoDisc -PathType Leaf)) {
    throw "Cannot build the Mojo executable icon: mojo_disc was not built at $MojoDisc"
}

$null = [System.IO.Directory]::CreateDirectory([System.IO.Path]::GetDirectoryName($OutputPng))
$null = [System.IO.Directory]::CreateDirectory([System.IO.Path]::GetDirectoryName($OutputIcon))
& $MojoDisc texture $Disc --resource 3621 --output $OutputPng --overwrite
if ($LASTEXITCODE -ne 0) {
    throw "mojo_disc could not extract original marble resource 3621 (exit code $LASTEXITCODE)"
}

Add-Type -AssemblyName System.Drawing
$sourceBitmap = [System.Drawing.Bitmap]::new($OutputPng)
try {
    if ($sourceBitmap.Width -ne 128 -or $sourceBitmap.Height -ne 128) {
        throw "Expected original marble resource 3621 to be 128x128, got $($sourceBitmap.Width)x$($sourceBitmap.Height)"
    }

    # The game's ball selector samples this 80x80 region from the 128x128 texture.
    $sourceRectangle = [System.Drawing.Rectangle]::new(0, 0, 80, 80)
    $sizes = [int[]]@(16, 24, 32, 48, 64, 128, 256)
    $frames = [System.Collections.Generic.List[object]]::new()
    foreach ($size in $sizes) {
        $bitmap = [System.Drawing.Bitmap]::new(
            $size,
            $size,
            [System.Drawing.Imaging.PixelFormat]::Format32bppArgb
        )
        $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
        $pngStream = [System.IO.MemoryStream]::new()
        try {
            $graphics.CompositingMode = [System.Drawing.Drawing2D.CompositingMode]::SourceCopy
            $graphics.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
            $graphics.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
            $graphics.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
            $graphics.Clear([System.Drawing.Color]::Transparent)
            $graphics.DrawImage(
                $sourceBitmap,
                [System.Drawing.Rectangle]::new(0, 0, $size, $size),
                0,
                0,
                $sourceRectangle.Width,
                $sourceRectangle.Height,
                [System.Drawing.GraphicsUnit]::Pixel
            )
            $bitmap.Save($pngStream, [System.Drawing.Imaging.ImageFormat]::Png)
            $frames.Add([pscustomobject]@{ Size = $size; Data = $pngStream.ToArray() })
        } finally {
            $pngStream.Dispose()
            $graphics.Dispose()
            $bitmap.Dispose()
        }
    }

    $fileStream = [System.IO.File]::Create($OutputIcon)
    $writer = [System.IO.BinaryWriter]::new($fileStream)
    try {
        $writer.Write([UInt16]0)
        $writer.Write([UInt16]1)
        $writer.Write([UInt16]$frames.Count)

        $offset = 6 + 16 * $frames.Count
        foreach ($frame in $frames) {
            $dimension = if ($frame.Size -eq 256) { 0 } else { [byte]$frame.Size }
            $writer.Write([byte]$dimension)
            $writer.Write([byte]$dimension)
            $writer.Write([byte]0)
            $writer.Write([byte]0)
            $writer.Write([UInt16]1)
            $writer.Write([UInt16]32)
            $writer.Write([UInt32]$frame.Data.Length)
            $writer.Write([UInt32]$offset)
            $offset += $frame.Data.Length
        }
        foreach ($frame in $frames) {
            $writer.Write([byte[]]$frame.Data)
        }
    } finally {
        $writer.Dispose()
    }
} finally {
    $sourceBitmap.Dispose()
}

Write-Output "Built $OutputIcon from original marble resource 3621"
