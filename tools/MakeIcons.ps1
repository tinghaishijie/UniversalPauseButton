# Draws the CouchSwitch icon and writes every image the project uses:
#   CouchSwitch.ico                      app and tray icon (16 to 256 px)
#   CouchSwitch.png                      logo shown in the README
#   GameBarWidget\Assets\*.png           widget tiles and splash screen
#   GameBarWidget\GameBar\Icons\*.png    the widget's icon in Game Bar, white and black
# The mark is a couch with a pair of swap arrows above it, white on a violet-to-teal
# tile. Everything is drawn from the shapes below, so the images can be regenerated at
# any time:  powershell -NoProfile -ExecutionPolicy Bypass -File tools\MakeIcons.ps1
param([string]$Root = (Join-Path $PSScriptRoot '..'))

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$Root = (Resolve-Path $Root).Path

function New-RoundedRect([single]$X, [single]$Y, [single]$W, [single]$H, [single]$R) {
    $path = New-Object Drawing.Drawing2D.GraphicsPath
    $d = 2 * $R
    $path.AddArc($X, $Y, $d, $d, 180, 90)
    $path.AddArc($X + $W - $d, $Y, $d, $d, 270, 90)
    $path.AddArc($X + $W - $d, $Y + $H - $d, $d, $d, 0, 90)
    $path.AddArc($X, $Y + $H - $d, $d, $d, 90, 90)
    $path.CloseFigure()
    return $path
}

# The mark, in a 256 x 256 coordinate system. With -Arrows the couch sits a little
# lower to leave room for them; without, it is centred on its own.
function Draw-Mark([Drawing.Graphics]$G, [Drawing.Color]$Ink, [bool]$Arrows) {
    $dy = if ($Arrows) { 14 } else { -8 }
    $fill = New-Object Drawing.SolidBrush $Ink
    $clear = New-Object Drawing.SolidBrush ([Drawing.Color]::Transparent)

    $back  = New-RoundedRect 62 (80 + $dy) 132 70 22
    $left  = New-RoundedRect 34 (112 + $dy) 46 66 18
    $right = New-RoundedRect 176 (112 + $dy) 46 66 18
    $seat  = New-RoundedRect 52 (134 + $dy) 152 44 14
    $legL  = New-RoundedRect 60 (176 + $dy) 16 20 5
    $legR  = New-RoundedRect 180 (176 + $dy) 16 20 5

    $G.FillPath($fill, $back)
    $G.FillPath($fill, $legL)
    $G.FillPath($fill, $legR)

    # A see-through gap around the arms and the seat keeps them apart from the backrest.
    $gap = New-Object Drawing.Pen ([Drawing.Color]::Transparent), 11
    $gap.LineJoin = [Drawing.Drawing2D.LineJoin]::Round
    $G.CompositingMode = [Drawing.Drawing2D.CompositingMode]::SourceCopy
    foreach ($p in $left, $right, $seat) { $G.DrawPath($gap, $p); $G.FillPath($clear, $p) }
    $G.CompositingMode = [Drawing.Drawing2D.CompositingMode]::SourceOver
    foreach ($p in $left, $right, $seat) { $G.FillPath($fill, $p) }

    if ($Arrows) {
        $pen = New-Object Drawing.Pen $Ink, 10
        $pen.StartCap = [Drawing.Drawing2D.LineCap]::Round
        $pen.EndCap = [Drawing.Drawing2D.LineCap]::Round
        $pen.LineJoin = [Drawing.Drawing2D.LineJoin]::Round
        # to the right, on top
        $G.DrawLine($pen, 92, 44, 164, 44)
        $G.DrawLines($pen, [Drawing.PointF[]]@((New-Object Drawing.PointF 150, 30), (New-Object Drawing.PointF 164, 44), (New-Object Drawing.PointF 150, 58)))
        # to the left, below
        $G.DrawLine($pen, 92, 72, 164, 72)
        $G.DrawLines($pen, [Drawing.PointF[]]@((New-Object Drawing.PointF 106, 58), (New-Object Drawing.PointF 92, 72), (New-Object Drawing.PointF 106, 86)))
    }
}

# Renders one image. Tile: 'rounded' (app icon), 'full' (edge to edge) or 'none'
# (mark only, on transparent). MarkScale is the mark's size relative to the shorter side.
# Ink is the mark's colour.
function New-Image([int]$Width, [int]$Height, [string]$Tile, [bool]$Arrows, [double]$MarkScale,
                   [Drawing.Color]$Ink = [Drawing.Color]::White) {
    $ss = 4   # draw large, then shrink: smoother edges at small sizes
    $w = $Width * $ss
    $h = $Height * $ss
    $side = [Math]::Min($w, $h)

    $big = New-Object Drawing.Bitmap $w, $h, ([Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [Drawing.Graphics]::FromImage($big)
    $g.SmoothingMode = [Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.Clear([Drawing.Color]::Transparent)

    if ($Tile -ne 'none') {
        $rect = New-Object Drawing.RectangleF 0, 0, $w, $h
        $brush = New-Object Drawing.Drawing2D.LinearGradientBrush $rect,
            ([Drawing.Color]::FromArgb(255, 112, 88, 232)), ([Drawing.Color]::FromArgb(255, 0, 178, 168)), 45.0
        if ($Tile -eq 'rounded') {
            $g.FillPath($brush, (New-RoundedRect 0 0 $w $h ($side * 0.22)))
        } else {
            $g.FillRectangle($brush, $rect)
        }
    }

    # The mark goes on its own layer because its gaps are cut with transparency.
    $layer = New-Object Drawing.Bitmap $w, $h, ([Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $lg = [Drawing.Graphics]::FromImage($layer)
    $lg.SmoothingMode = [Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $lg.Clear([Drawing.Color]::Transparent)
    $scale = $side * $MarkScale / 256.0
    $lg.TranslateTransform(($w - 256 * $scale) / 2, ($h - 256 * $scale) / 2)
    $lg.ScaleTransform($scale, $scale)
    Draw-Mark $lg $Ink $Arrows
    $lg.Dispose()
    $g.DrawImage($layer, 0, 0, $w, $h)
    $layer.Dispose()
    $g.Dispose()

    $small = New-Object Drawing.Bitmap $Width, $Height, ([Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $sg = [Drawing.Graphics]::FromImage($small)
    $sg.InterpolationMode = [Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $sg.PixelOffsetMode = [Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $sg.CompositingQuality = [Drawing.Drawing2D.CompositingQuality]::HighQuality
    $sg.Clear([Drawing.Color]::Transparent)
    $sg.DrawImage($big, (New-Object Drawing.Rectangle 0, 0, $Width, $Height))
    $sg.Dispose()
    $big.Dispose()
    return $small
}

function Save-Png([Drawing.Bitmap]$Bitmap, [string]$Path) {
    $Bitmap.Save($Path, [Drawing.Imaging.ImageFormat]::Png)
    $Bitmap.Dispose()
    '  ' + $Path.Substring($Root.Length + 1)
}

# One image of an .ico file: PNG for 256 px, a classic 32-bit bitmap for the rest
# (older tools, including the resource compiler, are happier with those).
function Get-IconImage([Drawing.Bitmap]$Bitmap) {
    $size = $Bitmap.Width
    $ms = New-Object IO.MemoryStream
    if ($size -ge 256) {
        $Bitmap.Save($ms, [Drawing.Imaging.ImageFormat]::Png)
        return ,$ms.ToArray()
    }
    $bw = New-Object IO.BinaryWriter $ms
    $bw.Write([int]40); $bw.Write([int]$size); $bw.Write([int]($size * 2))
    $bw.Write([int16]1); $bw.Write([int16]32); $bw.Write([int]0); $bw.Write([int]($size * $size * 4))
    $bw.Write([int]0); $bw.Write([int]0); $bw.Write([int]0); $bw.Write([int]0)
    $rect = New-Object Drawing.Rectangle 0, 0, $size, $size
    $data = $Bitmap.LockBits($rect, [Drawing.Imaging.ImageLockMode]::ReadOnly, [Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $row = New-Object byte[] ($size * 4)
    for ($y = $size - 1; $y -ge 0; $y--) {      # bitmaps are stored bottom row first
        [Runtime.InteropServices.Marshal]::Copy([IntPtr]($data.Scan0.ToInt64() + $y * $data.Stride), $row, 0, $row.Length)
        $bw.Write($row)
    }
    $Bitmap.UnlockBits($data)
    $mask = New-Object byte[] ([int]([Math]::Ceiling($size / 32.0)) * 4 * $size)   # unused: alpha decides
    $bw.Write($mask)
    $bw.Flush()
    return ,$ms.ToArray()
}

function Save-Icon([string]$Path) {
    # Small sizes drop the arrows and enlarge the couch so it stays readable.
    $sizes = 16, 20, 24, 32, 40, 48, 64, 256
    $images = @()
    foreach ($s in $sizes) {
        $detailed = $s -ge 40
        $scale = if ($detailed) { 0.86 } else { 0.98 }
        $bmp = New-Image $s $s 'rounded' $detailed $scale
        $images += ,(Get-IconImage $bmp)
        $bmp.Dispose()
    }
    $fs = [IO.File]::Create($Path)
    $bw = New-Object IO.BinaryWriter $fs
    $bw.Write([int16]0); $bw.Write([int16]1); $bw.Write([int16]$sizes.Count)
    $offset = 6 + 16 * $sizes.Count
    for ($i = 0; $i -lt $sizes.Count; $i++) {
        $s = $sizes[$i]
        $dim = if ($s -ge 256) { 0 } else { $s }
        $bw.Write([byte]$dim); $bw.Write([byte]$dim); $bw.Write([byte]0); $bw.Write([byte]0)
        $bw.Write([int16]1); $bw.Write([int16]32); $bw.Write([int]$images[$i].Length); $bw.Write([int]$offset)
        $offset += $images[$i].Length
    }
    foreach ($image in $images) { $bw.Write($image) }
    $bw.Flush(); $fs.Close()
    '  ' + $Path.Substring($Root.Length + 1) + '  (' + ($sizes -join ', ') + ' px)'
}

'Writing:'
Save-Icon (Join-Path $Root 'CouchSwitch.ico')
Save-Png (New-Image 512 512 'rounded' $true 0.86) (Join-Path $Root 'CouchSwitch.png')

$assets = Join-Path $Root 'GameBarWidget\Assets'
# The small logo is the mark alone. Game Bar falls back to it when the icons below are missing.
Save-Png (New-Image 44 44 'none' $false 1.0) (Join-Path $assets 'Square44x44Logo.png')
Save-Png (New-Image 50 50 'rounded' $true 0.86) (Join-Path $assets 'StoreLogo.png')
Save-Png (New-Image 150 150 'rounded' $true 0.86) (Join-Path $assets 'Square150x150Logo.png')
Save-Png (New-Image 310 150 'full' $true 0.8) (Join-Path $assets 'Wide310x150Logo.png')
Save-Png (New-Image 620 300 'full' $true 0.8) (Join-Path $assets 'SplashScreen.png')

# The widget's icon in Game Bar's bar, widget list and title bar. Game Bar reads these from
# the "Icons" folder of the widget's public folder (PublicFolder in Package.appxmanifest):
# icon.targetsize-N.png on dark surfaces and icon.light.targetsize-N.png on light ones. The
# bar draws the widget that is open on a light tile, so without the second set the white
# mark stays white there while every other icon turns black. The mark fills the image but
# for a border of about a pixel, as Game Bar's guidance asks.
$icons = Join-Path $Root 'GameBarWidget\GameBar\Icons'
New-Item -ItemType Directory -Force -Path $icons | Out-Null
foreach ($s in 16, 20, 24, 32, 44, 256) {
    Save-Png (New-Image $s $s 'none' $false 1.2) (Join-Path $icons "icon.targetsize-$s.png")
    Save-Png (New-Image $s $s 'none' $false 1.2 ([Drawing.Color]::Black)) (Join-Path $icons "icon.light.targetsize-$s.png")
}
