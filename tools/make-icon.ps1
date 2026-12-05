# Generate Screenshotool.ico (multi-size, PNG-compressed frames)
# usage: powershell -File tools\make-icon.ps1
Add-Type -AssemblyName System.Drawing

$out = Join-Path $PSScriptRoot "..\src\res\Screenshotool.ico"
$outDir = Split-Path $out -Parent
if (-not (Test-Path $outDir)) { New-Item -ItemType Directory -Path $outDir | Out-Null }

function New-Frame([int]$size) {
    $bmp = New-Object System.Drawing.Bitmap($size, $size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.Clear([System.Drawing.Color]::Transparent)
    $s = $size / 256.0
    $g.ScaleTransform($s, $s)

    # rounded square background with vertical gradient
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $r = 54.0; $x = 14.0; $y = 14.0; $w = 228.0; $h = 228.0
    $path.AddArc($x, $y, $r, $r, 180, 90)
    $path.AddArc($x + $w - $r, $y, $r, $r, 270, 90)
    $path.AddArc($x + $w - $r, $y + $h - $r, $r, $r, 0, 90)
    $path.AddArc($x, $y + $h - $r, $r, $r, 90, 90)
    $path.CloseFigure()
    $brush = New-Object System.Drawing.Drawing2D.LinearGradientBrush(
        (New-Object System.Drawing.PointF(0, 0)),
        (New-Object System.Drawing.PointF(0, 256)),
        [System.Drawing.Color]::FromArgb(255, 74, 132, 247),
        [System.Drawing.Color]::FromArgb(255, 32, 86, 200))
    $g.FillPath($brush, $path)

    # four corner brackets only: cleanest at 16px
    $penB = New-Object System.Drawing.Pen([System.Drawing.Color]::White, 20.0)
    $penB.StartCap = [System.Drawing.Drawing2D.LineCap]::Round
    $penB.EndCap = [System.Drawing.Drawing2D.LineCap]::Round
    $L = 40.0; $a = 58.0; $b = 256 - 58.0
    $g.DrawLine($penB, $a, $a, $a + $L, $a)
    $g.DrawLine($penB, $a, $a, $a, $a + $L)
    $g.DrawLine($penB, $b - $L, $a, $b, $a)
    $g.DrawLine($penB, $b, $a, $b, $a + $L)
    $g.DrawLine($penB, $a, $b - $L, $a, $b)
    $g.DrawLine($penB, $a, $b, $a + $L, $b)
    $g.DrawLine($penB, $b - $L, $b, $b, $b)
    $g.DrawLine($penB, $b, $b - $L, $b, $b)

    $penB.Dispose(); $brush.Dispose(); $path.Dispose(); $g.Dispose()
    return $bmp
}

$sizes = @(256, 128, 64, 48, 40, 32, 24, 20, 16)
$frames = @()
foreach ($sz in $sizes) {
    $bmp = New-Frame $sz
    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    $frames += , @{ size = $sz; data = $ms.ToArray() }
    $ms.Dispose()
}

$fs = [System.IO.File]::Create($out)
$bw = New-Object System.IO.BinaryWriter($fs)
$bw.Write([uint16]0)              # reserved
$bw.Write([uint16]1)              # type = icon
$bw.Write([uint16]$frames.Count)  # count
$offset = 6 + 16 * $frames.Count
foreach ($f in $frames) {
    $dim = if ($f.size -ge 256) { 0 } else { $f.size }
    $bw.Write([byte]$dim)
    $bw.Write([byte]$dim)
    $bw.Write([byte]0)            # palette
    $bw.Write([byte]0)            # reserved
    $bw.Write([uint16]1)          # planes
    $bw.Write([uint16]32)         # bpp
    $bw.Write([uint32]$f.data.Length)
    $bw.Write([uint32]$offset)
    $offset += $f.data.Length
}
foreach ($f in $frames) { $bw.Write($f.data) }
$bw.Flush(); $bw.Dispose(); $fs.Dispose()

Write-Output ("icon written: {0} ({1} bytes, {2} frames)" -f $out, (Get-Item $out).Length, $frames.Count)

