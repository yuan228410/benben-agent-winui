param(
    [string]$OutputDirectory = (Join-Path $PSScriptRoot "..\assets")
)

Add-Type -AssemblyName System.Drawing

function New-RoundedPath {
    param(
        [System.Drawing.RectangleF]$Rect,
        [single]$Radius
    )

    $path = [System.Drawing.Drawing2D.GraphicsPath]::new()
    $diameter = [single]($Radius * 2.0)
    $path.AddArc($Rect.X, $Rect.Y, $diameter, $diameter, 180, 90)
    $path.AddArc($Rect.Right - $diameter, $Rect.Y, $diameter, $diameter, 270, 90)
    $path.AddArc($Rect.Right - $diameter, $Rect.Bottom - $diameter, $diameter, $diameter, 0, 90)
    $path.AddArc($Rect.X, $Rect.Bottom - $diameter, $diameter, $diameter, 90, 90)
    $path.CloseFigure()
    return $path
}

function New-AppIconBitmap {
    param([int]$Size)

    $bitmap = [System.Drawing.Bitmap]::new(
        $Size, $Size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    $graphics.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $graphics.TextRenderingHint =
        [System.Drawing.Text.TextRenderingHint]::AntiAliasGridFit
    $graphics.CompositingQuality =
        [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
    $graphics.Clear([System.Drawing.Color]::Transparent)

    $inset = [single]([Math]::Max(1.0, $Size * 0.045))
    $rect = [System.Drawing.RectangleF]::new(
        $inset, $inset,
        [single]($Size - $inset * 2.0), [single]($Size - $inset * 2.0))
    $radius = [single]([Math]::Max(3.0, $Size * 0.22))
    $path = New-RoundedPath -Rect $rect -Radius $radius

    $background = [System.Drawing.Drawing2D.LinearGradientBrush]::new(
        $rect,
        [System.Drawing.ColorTranslator]::FromHtml("#0B1B33"),
        [System.Drawing.ColorTranslator]::FromHtml("#1A4F96"),
        [single]45.0)
    $graphics.FillPath($background, $path)

    $border = [System.Drawing.Pen]::new(
        [System.Drawing.Color]::FromArgb(55, 120, 185, 255),
        [single]([Math]::Max(1.0, $Size * 0.008)))
    $graphics.DrawPath($border, $path)

    $fontScale = if ($Size -lt 32) { 0.70 } else { 0.62 }
    $fontSize = [single]($Size * $fontScale)
    $font = [System.Drawing.Font]::new(
        "Segoe UI", $fontSize, [System.Drawing.FontStyle]::Bold,
        [System.Drawing.GraphicsUnit]::Pixel)
    $format = [System.Drawing.StringFormat]::new()
    $format.Alignment = [System.Drawing.StringAlignment]::Center
    $format.LineAlignment = [System.Drawing.StringAlignment]::Center
    $format.FormatFlags = [System.Drawing.StringFormatFlags]::NoClip
    $textRect = [System.Drawing.RectangleF]::new(
        [single]0.0, [single](-$Size * 0.02), [single]$Size, [single]$Size)
    $textBrush = [System.Drawing.SolidBrush]::new(
        [System.Drawing.ColorTranslator]::FromHtml("#F7FAFF"))
    $graphics.DrawString("B", $font, $textBrush, $textRect, $format)

    if ($Size -ge 32) {
        $centerX = [single]($Size * 0.78)
        $centerY = [single]($Size * 0.22)
        $orbitRadius = [single]($Size * 0.13)
        $orbitPen = [System.Drawing.Pen]::new(
            [System.Drawing.ColorTranslator]::FromHtml("#6FD3FF"),
            [single]([Math]::Max(1.5, $Size * 0.032)))
        $orbitPen.StartCap = [System.Drawing.Drawing2D.LineCap]::Round
        $orbitPen.EndCap = [System.Drawing.Drawing2D.LineCap]::Round
        $orbitRect = [System.Drawing.RectangleF]::new(
            [single]($centerX - $orbitRadius),
            [single]($centerY - $orbitRadius),
            [single]($orbitRadius * 2.0),
            [single]($orbitRadius * 2.0))
        $graphics.DrawArc($orbitPen, $orbitRect, 205, 115)

        $dotRadius = [single]([Math]::Max(1.2, $Size * 0.032))
        $dotBrush = [System.Drawing.SolidBrush]::new(
            [System.Drawing.ColorTranslator]::FromHtml("#9BE7FF"))
        $angle = 320.0 * [Math]::PI / 180.0
        $dotX = [single]($centerX + $orbitRadius * [Math]::Cos($angle))
        $dotY = [single]($centerY + $orbitRadius * [Math]::Sin($angle))
        $graphics.FillEllipse(
            $dotBrush,
            [single]($dotX - $dotRadius), [single]($dotY - $dotRadius),
            [single]($dotRadius * 2.0), [single]($dotRadius * 2.0))
        $dotBrush.Dispose()
        $orbitPen.Dispose()
    }

    $textBrush.Dispose()
    $format.Dispose()
    $font.Dispose()
    $border.Dispose()
    $background.Dispose()
    $path.Dispose()
    $graphics.Dispose()
    return $bitmap
}

$sizes = @(16, 20, 24, 32, 40, 48, 64, 128, 256)
$images = @{}
foreach ($size in $sizes) {
    $bitmap = New-AppIconBitmap -Size $size
    $stream = [System.IO.MemoryStream]::new()
    $bitmap.Save($stream, [System.Drawing.Imaging.ImageFormat]::Png)
    $images[$size] = $stream.ToArray()
    $stream.Dispose()
    $bitmap.Dispose()
}

if (-not (Test-Path -LiteralPath $OutputDirectory)) {
    New-Item -ItemType Directory -Path $OutputDirectory | Out-Null
}

$previewPath = Join-Path $OutputDirectory "app-icon-preview.png"
[System.IO.File]::WriteAllBytes($previewPath, $images[256])

$iconPath = Join-Path $OutputDirectory "app.ico"
$file = [System.IO.File]::Create($iconPath)
$writer = [System.IO.BinaryWriter]::new($file)
$writer.Write([UInt16]0)
$writer.Write([UInt16]1)
$writer.Write([UInt16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
foreach ($size in $sizes) {
    $data = $images[$size]
    $dimension = if ($size -eq 256) { 0 } else { $size }
    $writer.Write([Byte]$dimension)
    $writer.Write([Byte]$dimension)
    $writer.Write([Byte]0)
    $writer.Write([Byte]0)
    $writer.Write([UInt16]1)
    $writer.Write([UInt16]32)
    $writer.Write([UInt32]$data.Length)
    $writer.Write([UInt32]$offset)
    $offset += $data.Length
}
foreach ($size in $sizes) {
    $writer.Write($images[$size])
}
$writer.Dispose()
$file.Dispose()

Write-Output "Icon:    $iconPath"
Write-Output "Preview: $previewPath"
