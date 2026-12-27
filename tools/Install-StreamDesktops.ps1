# Set up native Sunshine Desktop entries while the host is idle. This does
# not restart Sunshine or change Windows' active display.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$AppsPath,
    [Parameter(Mandatory)][string]$CouchSwitch,
    [Parameter(Mandatory)][string]$DriverSettings,
    [Parameter(Mandatory)][string]$BackupDirectory
)
$ErrorActionPreference = 'Stop'
$AppsPath = (Resolve-Path -LiteralPath $AppsPath).Path
$DriverSettings = (Resolve-Path -LiteralPath $DriverSettings).Path
$CouchSwitch = (Resolve-Path -LiteralPath $CouchSwitch).Path
$tvName = 'Desktop · 电视模式'
$tabletName = 'Desktop · 平板模式'
$utf8 = [Text.UTF8Encoding]::new($false)
function Read-JsonFile([string]$Path) {
    [IO.File]::ReadAllText($Path, [Text.Encoding]::UTF8) | ConvertFrom-Json
}
function Write-UpdatedFile([string]$Path, [string]$Content, [string]$ExpectedHash) {
    $stage = $Path + '.' + [guid]::NewGuid().ToString('N') + '.tmp'
    [IO.File]::WriteAllText($stage, $Content, $utf8)
    if ((Get-FileHash -LiteralPath $Path).Hash -ne $ExpectedHash) {throw "Configuration changed: $Path"}
    [IO.File]::Replace($stage, $Path, (Join-Path $BackupDirectory ([IO.Path]::GetFileName($Path))))
}
$appsHash = (Get-FileHash -LiteralPath $AppsPath).Hash
$modeHash = (Get-FileHash -LiteralPath $DriverSettings).Hash
$config = Read-JsonFile $AppsPath
$regular = @($config.apps | Where-Object { $_.name -in 'Desktop', $tvName })
$tablet = @($config.apps | Where-Object name -eq $tabletName)
if ($regular.Count -ne 1 -or $tablet.Count -gt 1) {throw 'Expected a single Desktop entry.'}
$tv = $regular[0]
if ($tv.cmd -or $tv.'prep-cmd' -or $tv.'detached' -or $tv.'exclude-global-prep-cmd' -eq 'true') {
    throw 'Desktop has custom commands or skips the global TV hook. Check it first.'
}
$hostFile = Join-Path (Split-Path $AppsPath) 'sunshine.conf'
$prep = @(Get-Content -LiteralPath $hostFile -Encoding UTF8 | Where-Object {$_ -match '^\s*global_prep_cmd\s*='})
if ($prep.Count -ne 1) {throw 'Configure the global TV hooks first.'}
$pair = @(($prep[0] -split '=',2)[1] | ConvertFrom-Json)
$cmd = if ($CouchSwitch.Contains(' ')) { '"' + $CouchSwitch + '"' } else { $CouchSwitch }
if ($pair.Count -ne 1 -or $pair[0].do -ne "$cmd --stream-start" -or $pair[0].undo -ne "$cmd --stream-end") {
    throw 'Expected only the CouchSwitch TV hooks in global_prep_cmd.'
}
$tv.name = $tvName
$hooks = @([ordered]@{do="$cmd --stream-tablet-start";undo="$cmd --stream-tablet-end";elevated='false'})
if ($tablet.Count) {
    $pad = $tablet[0]
    if ($pad.cmd -or $pad.'detached' -or @($pad.'prep-cmd').Count -ne 1 -or
        $pad.'prep-cmd'[0].do -ne $hooks[0].do -or $pad.'prep-cmd'[0].undo -ne $hooks[0].undo) {
        throw 'An unrelated application already uses the tablet name.'
    }
} else {
    $pad = $tv | ConvertTo-Json -Depth 50 | ConvertFrom-Json
    $pad.name = $tabletName
    if ($pad.PSObject.Properties['image-path']) { $pad.'image-path' = 'desktop' }
}
$pad | Add-Member -Force -MemberType NoteProperty -Name 'exclude-global-prep-cmd' -Value 'true'
$pad | Add-Member -Force -MemberType NoteProperty -Name 'prep-cmd' -Value $hooks
# A customized cover belongs to the user. Only replace the wallpaper/default
# or re-install the matching bundled cover. Sunshine resolves names in config/covers.
function Install-DesktopCover($App, [string]$Name) {
    $prior = $App.'image-path'
    if ($prior -and $prior -notin 'desktop','desktop.png',$Name) {return}
    $source = Join-Path $PSScriptRoot "StreamCovers\$Name"
    $folder = Join-Path (Split-Path -Parent $AppsPath) 'covers'
    $target = Join-Path $folder $Name
    $expected = (Get-FileHash -LiteralPath $source).Hash
    if (!(Test-Path -LiteralPath $target)) {
        [void][IO.Directory]::CreateDirectory($folder)
        [IO.File]::Copy($source, $target, $false)
    }
    if ((Get-FileHash -LiteralPath $target).Hash -ne $expected) {
        throw "Existing cover differs. Keeping the original file: $target"
    }
    if ($App.PSObject.Properties['image-path']) { $App.'image-path' = $Name }
    else { $App | Add-Member -MemberType NoteProperty -Name 'image-path' -Value $Name }
}
Install-DesktopCover $tv 'couchswitch-tv.png'
Install-DesktopCover $pad 'couchswitch-tablet.png'
$others = @($config.apps | Where-Object { $_.name -notin $tvName,$tabletName })
$config.apps = @($tv,$pad) + $others
$newJson = $config | ConvertTo-Json -Depth 50
$check = $newJson | ConvertFrom-Json
if ($check.apps.Count -ne (2 + $others.Count) -or $check.apps[1].'prep-cmd'[0].do -ne $hooks[0].do) {throw 'Invalid output'}
[xml]$xml = [IO.File]::ReadAllText($DriverSettings)
$modes = $xml.vdd_settings.resolutions
$rates = $xml.vdd_settings.global
if (!$modes -or !$rates) {throw 'Unrecognized Zako configuration.'}
$changed = $false
if (!$modes.SelectSingleNode('resolution[width=3040 and height=1904]')) {
    $node = $xml.CreateElement('resolution')
    $node.InnerXml = '<width>3040</width><height>1904</height>'
    [void]$modes.AppendChild($node)
    $changed = $true
}
if (!$rates.SelectSingleNode('g_refresh_rate[.=165]')) {
    $node = $xml.CreateElement('g_refresh_rate')
    $node.InnerText = '165'
    [void]$rates.AppendChild($node)
    $changed = $true
}
$appsChanged = $newJson -cne ((Read-JsonFile $AppsPath) | ConvertTo-Json -Depth 50)
if (!$appsChanged -and !$changed) { 'Both profiles already configured.'; return }
if (Test-Path -LiteralPath $BackupDirectory) {throw 'Use a new backup directory.'}
$BackupDirectory = (New-Item -ItemType Directory -Path $BackupDirectory).FullName
if ($changed) {
    $stream = [IO.MemoryStream]::new()
    $xml.Save($stream)
    $content = [Text.Encoding]::UTF8.GetString($stream.ToArray()).TrimStart([char]0xFEFF)
    $stream.Dispose()
    [void]([xml]$content)
    Write-UpdatedFile $DriverSettings $content $modeHash
}
if ($appsChanged) { Write-UpdatedFile $AppsPath $newJson $appsHash }
"Profiles ready. Restart Sunshine while idle. Backup: $BackupDirectory"
