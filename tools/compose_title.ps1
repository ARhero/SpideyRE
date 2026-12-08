# Builds title_bg.bmp and legal_bg.bmp (2560x1440) for SpideyMod from your own art:
#   -Background  a 16:9 city picture with no character or text on it
#   -Art         a folder holding spiderman.png and logo.png (transparent cut-outs)
# It draws a web from the hand, PRESS ENTER (title) or the copyright text (legal),
# and writes the BMPs plus PNG previews to -Out.
param(
  [string]$Background = 'C:\SpideyRE\asset-work\for-chatgpt\ai_title_clean.png',
  [string]$Art = 'C:\SpideyRE\asset-work\user-art',
  [string]$Out = 'C:\SpideyRE\asset-work\composed')
Add-Type -AssemblyName System.Drawing
$art = $Art
$bgPath = $Background
New-Item -ItemType Directory -Force $Out | Out-Null
$W = 2560; $H = 1440

# Layout (canvas pixels). The 4:3 area of the original is x 320..2240.
$spX = 860; $spY = 245; $spH = 990          # Spider-Man
$lgX = 760; $lgY = 150; $lgW = 1020         # logo
$hand = @(40, 292)                          # web hand in the Spider-Man cut-out, in its own pixels

function New-Layer { param([string]$Mode)
  $bmp = New-Object System.Drawing.Bitmap $W, $H, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
  $g = [System.Drawing.Graphics]::FromImage($bmp)
  $g.SmoothingMode = 'AntiAlias'; $g.InterpolationMode = 'HighQualityBicubic'; $g.PixelOffsetMode = 'HighQuality'
  $g.TextRenderingHint = 'AntiAlias'
  $bg = [System.Drawing.Image]::FromFile($bgPath); $g.DrawImage($bg, 0, 0, $W, $H); $bg.Dispose()

  $sp = [System.Drawing.Image]::FromFile("$art\spiderman.png")
  $s = $spH / $sp.Height; $spW = [int]($sp.Width * $s)
  $hx = $spX + $hand[0] * $s; $hy = $spY + $hand[1] * $s

  # Web: a soft strand (and a faint second one) from the hand up to the top edge.
  $top = @(1215, -10)
  $strands = @(@(0, 0, 4, 170), @(-12, 8, 2, 95))
  foreach ($st in $strands) {
    $ox = $st[0]; $oy = $st[1]; $wid = $st[2]; $al = $st[3]
    $p0 = New-Object System.Drawing.PointF ([float]($hx)), ([float]($hy))
    $p3 = New-Object System.Drawing.PointF ([float]($top[0] + $ox)), ([float]$top[1])
    $c1 = New-Object System.Drawing.PointF ([float]($hx + ($top[0]-$hx)*0.30 + $oy)), ([float]($hy + ($top[1]-$hy)*0.36))
    $c2 = New-Object System.Drawing.PointF ([float]($hx + ($top[0]-$hx)*0.68 + $ox)), ([float]($hy + ($top[1]-$hy)*0.70))
    $shadow = New-Object System.Drawing.Pen ([System.Drawing.Color]::FromArgb([int]($al*0.25), 255, 235, 225)), ([float]($wid + 4))
    $pen = New-Object System.Drawing.Pen ([System.Drawing.Color]::FromArgb($al, 238, 230, 236)), ([float]$wid)
    $g.DrawBezier($shadow, $p0, $c1, $c2, $p3); $g.DrawBezier($pen, $p0, $c1, $c2, $p3)
    $shadow.Dispose(); $pen.Dispose()
  }
  # little splay of web at the hand
  $pen = New-Object System.Drawing.Pen ([System.Drawing.Color]::FromArgb(140, 238, 230, 236)), 2
  foreach ($a in -60, -35, -10, 15) { $r = [Math]::PI * $a / 180
    $g.DrawLine($pen, [float]$hx, [float]$hy, [float]($hx + 34*[Math]::Sin($r) + 10), [float]($hy - 34*[Math]::Cos($r))) }
  $pen.Dispose()

  $lg = New-Object System.Drawing.Bitmap "$art\logo.png"
  # remove the white halo left around the logo's cut-out edge
  for ($y = 0; $y -lt $lg.Height; $y++) { for ($x = 0; $x -lt $lg.Width; $x++) { $px = $lg.GetPixel($x, $y)
    if ($px.A -gt 0) { $mn = [Math]::Min($px.R, [Math]::Min($px.G, $px.B))
      if ($mn -gt 200) { $lg.SetPixel($x, $y, [System.Drawing.Color]::FromArgb(0, 0, 0, 0)) }
      elseif ($mn -gt 160) { $lg.SetPixel($x, $y, [System.Drawing.Color]::FromArgb([int]($px.A * (200 - $mn) / 40), $px.R, $px.G, $px.B)) } } } }
  $g.DrawImage($lg, $lgX, $lgY, $lgW, [int]($lgW * $lg.Height / $lg.Width)); $lg.Dispose()
  $g.DrawImage($sp, [int]$spX, [int]$spY, $spW, $spH); $sp.Dispose()

  if ($Mode -eq 'title') {
    Draw-Text $g @('PRESS ENTER') 'Arial Black' 86 1267 1250 0 'press'
  } else {
    $c = [string][char]0xA9; $r = [string][char]0xAE
    $lines = [string[]]@(
      "MARVEL and SPIDER-MAN TM & $c 2001 Marvel Characters, Inc. $c 2001",
      "Activision Inc. and its affiliates.  Activision $r is a registered trademark of",
      'Activision, Inc. and its affiliates.  All rights reserved.  The ratings icon',
      'is a trademark of the Interactive Digital Software Association. All other',
      'trademarks and trade names are the properties of their respective owners.')
    Draw-Text $g $lines 'Arial' 50 1280 1125 54 'legal'
  }
  $g.Dispose()
  return $bmp
}

function Draw-Text { param($g, [string[]]$lines, [string]$fontName, [float]$size, [float]$cx, [float]$y0, [float]$lineH, [string]$style)
  $ff = New-Object System.Drawing.FontFamily $fontName
  $fs = [System.Drawing.FontStyle]::Bold -bor [System.Drawing.FontStyle]::Italic
  $fmt = New-Object System.Drawing.StringFormat; $fmt.Alignment = 'Center'
  for ($i = 0; $i -lt $lines.Count; $i++) {
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $path.AddString($lines[$i], $ff, [int]$fs, $size, (New-Object System.Drawing.PointF $cx, ($y0 + $i * $lineH)), $fmt)
    # slant: the bold italic of Arial is mild, so add extra shear like the original lettering
    $b = $path.GetBounds()
    $m = New-Object System.Drawing.Drawing2D.Matrix 1, 0, -0.12, 1, ([float](0.12 * ($b.Y + $b.Height))), 0
    $path.Transform($m); $b = $path.GetBounds()
    if ($style -eq 'press') {
      # logo-style lettering: red extrusion down-right, black outline, yellow-to-orange fill
      $red = New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 205, 45, 30))
      $blk = New-Object System.Drawing.Pen ([System.Drawing.Color]::FromArgb(255, 20, 12, 10)), 7; $blk.LineJoin = 'Round'
      $last = $null
      for ($k = 1; $k -le 9; $k++) { $sh = $path.Clone(); $sh.Transform((New-Object System.Drawing.Drawing2D.Matrix 1, 0, 0, 1, ([float]$k), ([float]($k * 0.5)))); $g.FillPath($red, $sh); $last = $sh }
      $g.DrawPath($blk, $last); $g.FillPath($red, $last)
      $g.DrawPath($blk, $path)
      $rect = New-Object System.Drawing.RectangleF $b.X, $b.Y, $b.Width, $b.Height
      $br = New-Object System.Drawing.Drawing2D.LinearGradientBrush $rect, ([System.Drawing.Color]::White), ([System.Drawing.Color]::Black), 90
      $blend = New-Object System.Drawing.Drawing2D.ColorBlend 3
      $blend.Colors = @([System.Drawing.Color]::FromArgb(255, 252, 228, 120), [System.Drawing.Color]::FromArgb(255, 246, 196, 78), [System.Drawing.Color]::FromArgb(255, 236, 150, 45))
      $blend.Positions = @([float]0, [float]0.55, [float]1); $br.InterpolationColors = $blend
      $g.FillPath($br, $path)
    } else {
      $outer = New-Object System.Drawing.Pen ([System.Drawing.Color]::FromArgb(235, 25, 20, 45)), 7; $outer.LineJoin = 'Round'
      $g.DrawPath($outer, $path)
      $g.FillPath((New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 250, 250, 252))), $path)
    }
    $path.Dispose()
  }
}

foreach ($mode in 'title', 'legal') {
  $bmp = New-Layer $mode
  $rgb = $bmp.Clone((New-Object System.Drawing.Rectangle 0, 0, $W, $H), [System.Drawing.Imaging.PixelFormat]::Format24bppRgb)
  $rgb.Save("$Out\${mode}_bg.bmp", [System.Drawing.Imaging.ImageFormat]::Bmp)
  $bmp.Save("$Out\${mode}_preview.png", [System.Drawing.Imaging.ImageFormat]::Png)
  $rgb.Dispose(); $bmp.Dispose()
}
'done'
