# Add the tablet modes to the installed Zako driver's own settings. Run while idle.
param([string]$Sunshine = 'D:\Sunshine')
$ErrorActionPreference = 'Stop'
$folder = (Get-ItemProperty 'HKLM:\SOFTWARE\ZakoTech\ZakoDisplayAdapter').VDDPATH
$file = Join-Path $folder 'vdd_settings.xml'
$source = if (Test-Path -LiteralPath $file) { $file } else { Join-Path $Sunshine 'scripts\driver\vdd_settings.xml' }
$xml = [xml](Get-Content -LiteralPath $source -Raw)
$settings = $xml.vdd_settings
foreach ($mode in '2560x1600','3040x1904') {
    $width,$height = $mode.Split('x')
    if (!$settings.resolutions.SelectSingleNode("resolution[width=$width and height=$height]")) {
        $node = $xml.CreateElement('resolution')
        $node.InnerXml = "<width>$width</width><height>$height</height>"
        [void]$settings.resolutions.AppendChild($node)
    }
}
if (!$settings.global.SelectSingleNode('g_refresh_rate[.=165]')) {
    $rate = $xml.CreateElement('g_refresh_rate')
    $rate.InnerText = '165'
    [void]$settings.global.AppendChild($rate)
}
if (Test-Path -LiteralPath $file) {
    Copy-Item -LiteralPath $file -Destination "$file.$(Get-Date -Format yyyyMMddHHmmss).bak"
} else {
    [void][IO.Directory]::CreateDirectory($folder)
}
$xml.Save($file)
"Saved $file"
