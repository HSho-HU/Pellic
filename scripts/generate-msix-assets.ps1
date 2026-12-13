<#
.SYNOPSIS
  Regenerates the Microsoft Store tile / logo PNGs in packaging\msix\Assets from resources\icon.ico.

The 256x256 image inside icon.ico is scaled onto transparent canvases (Square44x44Logo with its
targetsize-N and altform-unplated variants, Square150x150Logo, Wide310x150Logo, StoreLogo).
Run it only when the icon changes; the PNGs are committed. Works in Windows PowerShell 5.1 and
PowerShell 7 on Windows (System.Drawing).
#>
[CmdletBinding()]
param([string]$OutDir = '')

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $OutDir) { $OutDir = Join-Path $root 'packaging\msix\Assets' }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
Add-Type -AssemblyName System.Drawing

# Pull the largest PNG entry out of the .ico container.
$ico = [IO.File]::ReadAllBytes((Join-Path $root 'resources\icon.ico'))
$count = [BitConverter]::ToUInt16($ico, 4)
$best = $null
for ($i = 0; $i -lt $count; $i++) {
    $entry = 6 + 16 * $i
    $w = if ($ico[$entry] -eq 0) { 256 } else { [int]$ico[$entry] }
    $size = [BitConverter]::ToUInt32($ico, $entry + 8)
    $offset = [BitConverter]::ToUInt32($ico, $entry + 12)
    $isPng = $ico[$offset] -eq 0x89 -and $ico[$offset + 1] -eq 0x50
    if ($isPng -and ((-not $best) -or $w -gt $best.W)) { $best = @{ W = $w; Offset = $offset; Size = $size } }
}
if (-not $best) { throw 'No PNG image found in resources\icon.ico' }
$ms = New-Object IO.MemoryStream (, [byte[]]($ico[$best.Offset..($best.Offset + $best.Size - 1)]))
$source = [System.Drawing.Image]::FromStream($ms)

function Save-Tile([string]$name, [int]$width, [int]$height, [double]$fill) {
    $bmp = New-Object System.Drawing.Bitmap $width, $height, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    try {
        $g.Clear([System.Drawing.Color]::Transparent)
        $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
        $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
        $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
        $side = [Math]::Max(1, [int][Math]::Round([Math]::Min($width, $height) * $fill))
        $x = [int][Math]::Floor(($width - $side) / 2)
        $y = [int][Math]::Floor(($height - $side) / 2)
        $g.DrawImage($source, $x, $y, $side, $side)
    }
    finally { $g.Dispose() }
    $bmp.Save((Join-Path $OutDir $name), [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
}

try {
    # Small app-list icons fill the whole square; tiles keep a margin.
    foreach ($s in 16, 24, 32, 48, 256) {
        Save-Tile "Square44x44Logo.targetsize-$s.png" $s $s 1.0
        Save-Tile "Square44x44Logo.targetsize-${s}_altform-unplated.png" $s $s 1.0
    }
    Save-Tile 'Square44x44Logo.scale-100.png' 44 44 1.0
    Save-Tile 'Square44x44Logo.scale-200.png' 88 88 1.0
    Save-Tile 'Square150x150Logo.scale-100.png' 150 150 0.7
    Save-Tile 'Square150x150Logo.scale-200.png' 300 300 0.7
    Save-Tile 'Wide310x150Logo.scale-100.png' 310 150 0.7
    Save-Tile 'Wide310x150Logo.scale-200.png' 620 300 0.7
    Save-Tile 'StoreLogo.scale-100.png' 50 50 1.0
    Save-Tile 'StoreLogo.scale-200.png' 100 100 1.0
}
finally {
    $source.Dispose()
    $ms.Dispose()
}
Write-Host "Assets written to $OutDir"
