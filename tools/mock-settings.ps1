# Render the settings-window interaction mockup (1:1 pixel spec for the Win32 implementation)
# usage: powershell -File tools\mock-settings.ps1
Add-Type -AssemblyName System.Drawing

$W = 620; $H = 660
$pad = 40
$canvas = New-Object System.Drawing.Bitmap ($W + 2 * $pad), ($H + 2 * $pad)
$g = [System.Drawing.Graphics]::FromImage($canvas)
$g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
$g.TextRenderingHint = [System.Drawing.Text.TextRenderingHint]::ClearTypeGridFit
$g.Clear([System.Drawing.Color]::FromArgb(255, 240, 241, 244))

function C([int]$r, [int]$g_, [int]$b, [int]$a = 255) { [System.Drawing.Color]::FromArgb($a, $r, $g_, $b) }

$bg      = C 30 31 35
$panel   = C 38 40 45
$border  = C 52 55 61
$text    = C 232 233 236
$sub     = C 154 160 170
$accent  = C 47 111 237
$fieldBg = C 22 23 26

function RoundPath([single]$x, [single]$y, [single]$w, [single]$h, [single]$r) {
    $p = New-Object System.Drawing.Drawing2D.GraphicsPath
    $p.AddArc($x, $y, $r * 2, $r * 2, 180, 90)
    $p.AddArc($x + $w - $r * 2, $y, $r * 2, $r * 2, 270, 90)
    $p.AddArc($x + $w - $r * 2, $y + $h - $r * 2, $r * 2, $r * 2, 0, 90)
    $p.AddArc($x, $y + $h - $r * 2, $r * 2, $r * 2, 90, 90)
    $p.CloseFigure()
    return $p
}

function Box([single]$x, [single]$y, [single]$w, [single]$h, [single]$r, $fill, $stroke, [single]$sw = 1) {
    $p = RoundPath $x $y $w $h $r
    if ($fill) { $b = New-Object System.Drawing.SolidBrush($fill); $g.FillPath($b, $p); $b.Dispose() }
    if ($stroke) { $pen = New-Object System.Drawing.Pen($stroke, $sw); $g.DrawPath($pen, $p); $pen.Dispose() }
    $p.Dispose()
}

function Txt([string]$s, [single]$x, [single]$y, [single]$w, [single]$h, $color, [single]$size = 13, [string]$style = "Regular", [string]$align = "Near") {
    $f = New-Object System.Drawing.Font("Microsoft YaHei UI", $size, [System.Drawing.FontStyle]::$style, [System.Drawing.GraphicsUnit]::Pixel)
    $b = New-Object System.Drawing.SolidBrush($color)
    $sf = New-Object System.Drawing.StringFormat
    $sf.Alignment = [System.Drawing.StringAlignment]::$align
    $sf.LineAlignment = [System.Drawing.StringAlignment]::Center
    $g.DrawString($s, $f, $b, (New-Object System.Drawing.RectangleF($x, $y, $w, $h)), $sf)
    $sf.Dispose(); $b.Dispose(); $f.Dispose()
}

# ---------- window ----------
$ox = $pad; $oy = $pad
$shadow = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(28, 0, 0, 0))
$g.FillRectangle($shadow, $ox + 4, $oy + 6, $W, $H)
$shadow.Dispose()
Box $ox $oy $W $H 10 $bg $border 1

# title
Txt "设置" ($ox + 26) ($oy + 14) 200 34 $text 18 "Bold"
Txt "Screenshotool" ($ox + 26) ($oy + 46) 240 20 $sub 12
$penX = New-Object System.Drawing.Pen($sub, 1.6)
$g.DrawLine($penX, $ox + $W - 38, $oy + 26, $ox + $W - 26, $oy + 38)
$g.DrawLine($penX, $ox + $W - 26, $oy + 26, $ox + $W - 38, $oy + 38)
$penX.Dispose()
$penLine = New-Object System.Drawing.Pen($border, 1)
$g.DrawLine($penLine, $ox + 1, $oy + 76, $ox + $W - 1, $oy + 76)

$cx = $ox + 26; $cw = $W - 52   # content column

# ---------- 快捷键 ----------
Txt "快捷键" $cx ($oy + 88) 200 20 $sub 12
Txt "截图" $cx ($oy + 118) 80 28 $text 13
Box ($cx + 92) ($oy + 114) 150 30 6 $fieldBg $border
Txt "F1" ($cx + 104) ($oy + 114) 120 30 $text 13
Txt "点击可重新录制" ($cx + 252) ($oy + 114) 160 30 $sub 12

Txt "贴图剪贴板" $cx ($oy + 158) 80 28 $text 13
Box ($cx + 92) ($oy + 154) 150 30 6 $fieldBg $border
Txt "F3" ($cx + 104) ($oy + 154) 120 30 $text 13

# ---------- 截图后 ----------
Txt "截图后（Enter 的动作）" $cx ($oy + 200) 300 20 $sub 12
$cards = @("复制到剪贴板", "直接保存文件", "贴到屏幕上", "什么都不做")
$cardW = 132; $gap = 12
for ($i = 0; $i -lt 4; $i++) {
    $x = $cx + $i * ($cardW + $gap)
    if ($i -eq 0) { Box $x ($oy + 226) $cardW 56 8 (C 40 62 110) $accent 1.5 } else { Box $x ($oy + 226) $cardW 56 8 $panel $border }
    $col = if ($i -eq 0) { $text } else { (C 196 200 208) }
    Txt $cards[$i] $x ($oy + 226) $cardW 56 $col 13
}


# ---------- 保存 ----------
Txt "保存" $cx ($oy + 300) 200 20 $sub 12
Txt "保存目录" $cx ($oy + 330) 80 28 $text 13
Box ($cx + 92) ($oy + 326) 300 30 6 $fieldBg $border
Txt "D:\Pictures\Screenshotool" ($cx + 104) ($oy + 326) 280 30 (C 200 205 212) 12
Box ($cx + 400) ($oy + 326) 72 30 6 $panel $border
Txt "浏览…" ($cx + 400) ($oy + 326) 72 30 $text 12 "Regular" "Center"

Txt "文件名" $cx ($oy + 370) 80 28 $text 13
Box ($cx + 92) ($oy + 366) 380 30 6 $fieldBg $border
Txt "Shot_{yyyy}{MM}{dd}_{HH}{mm}{ss}" ($cx + 104) ($oy + 366) 360 30 $text 12

Txt "可用变量 {yyyy} {yy} {MM} {dd} {HH} {mm} {ss}　示例：Shot_20261205_231530.png" $cx ($oy + 402) $cw 20 $sub 11

# ---------- 贴图 ----------
Txt "贴图" $cx ($oy + 436) 200 20 $sub 12
Txt "默认不透明度" $cx ($oy + 466) 90 28 $text 13
# slider
$tx = $cx + 92; $tw = 320
$penTrack = New-Object System.Drawing.Pen((C 70 74 82), 4)
$g.DrawLine($penTrack, $tx + 8, $oy + 480, $tx + $tw - 8, $oy + 480)
$penTrack.Dispose()
$penFill = New-Object System.Drawing.Pen($accent, 4)
$g.DrawLine($penFill, $tx + 8, $oy + 480, $tx + 8 + ($tw - 16) * 0.90, $oy + 480)
$penFill.Dispose()
$knob = New-Object System.Drawing.SolidBrush((C 245 246 248))
$kx = $tx + 8 + ($tw - 16) * 0.90
$g.FillEllipse($knob, $kx - 7, $oy + 473, 14, 14)
$knob.Dispose()
$penKnob = New-Object System.Drawing.Pen($accent, 2)
$g.DrawEllipse($penKnob, $kx - 7, $oy + 473, 14, 14)
$penKnob.Dispose()
Txt "90%" ($cx + 424) ($oy + 466) 60 28 $text 13

# checkbox 置顶
Box $cx ($oy + 502) 14 14 3 $fieldBg $border
$penChk = New-Object System.Drawing.Pen($accent, 2)
$g.DrawLine($penChk, $cx + 3, $oy + 509, $cx + 6, $oy + 512)
$g.DrawLine($penChk, $cx + 6, $oy + 512, $cx + 12, $oy + 504)
$penChk.Dispose()
Txt "贴图窗口始终置顶" ($cx + 22) ($oy + 496) 240 26 $text 13

# ---------- 通用 ----------
Txt "通用" $cx ($oy + 536) 200 20 $sub 12
Box $cx ($oy + 562) 14 14 3 $fieldBg $border
$penChk2 = New-Object System.Drawing.Pen($accent, 2)
$g.DrawLine($penChk2, $cx + 3, $oy + 569, $cx + 6, $oy + 572)
$g.DrawLine($penChk2, $cx + 6, $oy + 572, $cx + 12, $oy + 564)
$penChk2.Dispose()
Txt "开机自启" ($cx + 22) ($oy + 556) 240 26 $text 13

# ---------- buttons ----------
$by = $oy + $H - 54
Txt "恢复默认" $cx $by 100 32 $sub 12
Box ($ox + $W - 26 - 88) $by 88 32 6 $accent $null
Txt "保存" ($ox + $W - 26 - 88) $by 88 32 (C 255 255 255) 13 "Bold" "Center"
Box ($ox + $W - 26 - 88 - 12 - 76) $by 76 32 6 $panel $border
Txt "取消" ($ox + $W - 26 - 88 - 12 - 76) $by 76 32 $text 13 "Regular" "Center"

$g.Dispose()
$canvas.Save((Join-Path $PSScriptRoot "..\docs\img\S5-设置窗口-交互图.png"), [System.Drawing.Imaging.ImageFormat]::Png)
$canvas.Dispose()
Write-Output "mockup written"
