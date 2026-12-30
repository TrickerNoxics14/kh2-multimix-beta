# Draws the OpenKH package's icon.png (128x128), preview.png and preview_beta.png (512x288, one for each version) with
# System.Drawing: an original drawing (two lock-on rings, player 1's red and player 2's blue, and the text Multimix), no
# Square Enix or Disney art.
# Run: powershell -NoProfile -File tools/openkh_package/make_art.ps1   (writes next to this script; the files are committed,
# tools/make_openkh_mod.py checks their sizes and puts them in the package)
Add-Type -AssemblyName System.Drawing
$here = $PSScriptRoot

function New-Art([int]$w, [int]$h, [bool]$wide, [string]$path, [string]$line) {
    $bmp = New-Object System.Drawing.Bitmap $w, $h, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = 'AntiAlias'
    $g.TextRenderingHint = 'AntiAliasGridFit'
    $rect = New-Object System.Drawing.Rectangle 0, 0, $w, $h
    $bg = New-Object System.Drawing.Drawing2D.LinearGradientBrush $rect, ([System.Drawing.Color]::FromArgb(255, 14, 20, 48)), ([System.Drawing.Color]::FromArgb(255, 36, 22, 70)), 60.0
    $g.FillRectangle($bg, $rect)
    # the two rings, overlapping in the middle of the upper part
    $ringR = [single]($(if ($wide) { $h * 0.27 } else { $w * 0.25 }))
    $cy = [single]($(if ($wide) { $h * 0.40 } else { $h * 0.38 }))
    $cx = [single]($w / 2)
    $off = [single]($ringR * 0.62)
    $penW = [single]($(if ($wide) { 9 } else { 6 }))
    $red = New-Object System.Drawing.Pen ([System.Drawing.Color]::FromArgb(255, 235, 70, 70)), $penW
    $blue = New-Object System.Drawing.Pen ([System.Drawing.Color]::FromArgb(255, 70, 130, 245)), $penW
    $g.DrawEllipse($red, [single]($cx - $off - $ringR), [single]($cy - $ringR), [single](2 * $ringR), [single](2 * $ringR))
    $g.DrawEllipse($blue, [single]($cx + $off - $ringR), [single]($cy - $ringR), [single](2 * $ringR), [single](2 * $ringR))
    # a four-point sparkle where they meet
    $s = [single]($(if ($wide) { $h * 0.13 } else { $w * 0.12 }))
    $star = New-Object System.Drawing.Drawing2D.GraphicsPath
    $pts = @(
        (New-Object System.Drawing.PointF $cx, ($cy - $s)),
        (New-Object System.Drawing.PointF ($cx + $s * 0.22), ($cy - $s * 0.22)),
        (New-Object System.Drawing.PointF ($cx + $s), $cy),
        (New-Object System.Drawing.PointF ($cx + $s * 0.22), ($cy + $s * 0.22)),
        (New-Object System.Drawing.PointF $cx, ($cy + $s)),
        (New-Object System.Drawing.PointF ($cx - $s * 0.22), ($cy + $s * 0.22)),
        (New-Object System.Drawing.PointF ($cx - $s), $cy),
        (New-Object System.Drawing.PointF ($cx - $s * 0.22), ($cy - $s * 0.22)))
    $star.AddPolygon([System.Drawing.PointF[]]$pts)
    $g.FillPath([System.Drawing.Brushes]::White, $star)
    # the text
    $fmt = New-Object System.Drawing.StringFormat
    $fmt.Alignment = 'Center'
    $fmt.LineAlignment = 'Center'
    $titleSize = [single]($(if ($wide) { 46 } else { 21 }))
    $titleFont = New-Object System.Drawing.Font 'Segoe UI', $titleSize, ([System.Drawing.FontStyle]::Bold), ([System.Drawing.GraphicsUnit]::Pixel)
    $titleY = [single]($(if ($wide) { $h * 0.80 } else { $h * 0.83 }))
    $g.DrawString('Multimix', $titleFont, [System.Drawing.Brushes]::White, (New-Object System.Drawing.PointF $cx, $titleY), $fmt)
    if ($wide) {
        $subFont = New-Object System.Drawing.Font 'Segoe UI', ([single]17), ([System.Drawing.FontStyle]::Regular), ([System.Drawing.GraphicsUnit]::Pixel)
        $sub = New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 190, 200, 235))
        $g.DrawString($line, $subFont, $sub, (New-Object System.Drawing.PointF $cx, ([single]($h * 0.94))), $fmt)
    }
    $g.Dispose()
    $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
}

New-Art 128 128 $false (Join-Path $here 'icon.png')
New-Art 512 288 $true (Join-Path $here 'preview.png') 'Online co-op for 2 to 6 players'
New-Art 512 288 $true (Join-Path $here 'preview_beta.png') 'Online co-op for 2 or 3 players'
Write-Host 'wrote icon.png (128x128), preview.png and preview_beta.png (512x288)'
