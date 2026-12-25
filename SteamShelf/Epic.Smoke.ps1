# Smoke test for "Epic games in Steam": runs EpicBridge.exe's one-shot commands against a
# made-up Epic Games Launcher data folder and a made-up Steam folder. The real launcher and
# the real Steam are not touched, no link is opened and nothing is downloaded.
#
# CouchSwitch may keep running: only one-shot commands are used.
param(
    [string]$Executable = (Join-Path $PSScriptRoot 'bin\EpicBridge.exe')
)

$ErrorActionPreference = 'Stop'
$Executable = (Resolve-Path $Executable).Path
$Dir = Join-Path ([IO.Path]::GetTempPath()) ('couchswitch-epic-test-' + [Guid]::NewGuid().ToString('N'))
$Epic = Join-Path $Dir 'epic'
$Steam = Join-Path $Dir 'steam'
$Config = Join-Path $Steam 'userdata\123\config'
$Games = Join-Path $Dir 'games'
$Log = Join-Path $Dir 'CouchSwitch.log'
$Shortcuts = Join-Path $Config 'shortcuts.vdf'
$script:Failed = 0

$env:COUCHSWITCH_DATA_DIR = $Dir
$env:COUCHSWITCH_EPIC_DIR = $Epic
$env:COUCHSWITCH_STEAM_DIR = $Steam
$env:COUCHSWITCH_EPIC_FAKE_LINKS = '1'

# ---- helpers ----------------------------------------------------------------

function Check([string]$Name, $Ok) {
    if ($Ok) { "  PASS  $Name" } else { "  FAIL  $Name"; $script:Failed++ }
}
function Run([string]$Arguments, [string]$Program = $Executable) {
    (Start-Process -FilePath $Program -ArgumentList $Arguments -PassThru -Wait).ExitCode
}
function LogText { if (Test-Path $Log) { [IO.File]::ReadAllText($Log, [Text.Encoding]::UTF8) } else { '' } }
function WaitUntil([scriptblock]$Condition, [int]$Seconds) {
    $end = (Get-Date).AddSeconds($Seconds)
    while ((Get-Date) -lt $end) { try { if (& $Condition) { return $true } } catch { }; Start-Sleep -Milliseconds 300 }
    return $false
}
function WriteText([string]$Path, [string]$Text) {
    New-Item -ItemType Directory -Force -Path (Split-Path $Path) | Out-Null
    [IO.File]::WriteAllText($Path, $Text, (New-Object Text.UTF8Encoding $false))
}

# Valve's binary format, as far as a shortcut file uses it.
function VdfString([string]$Name, [string]$Value) {
    [byte[]](@(1) + [Text.Encoding]::UTF8.GetBytes($Name) + @(0) + [Text.Encoding]::UTF8.GetBytes($Value) + @(0))
}
function VdfNumber([string]$Name, [uint32]$Value) {
    [byte[]](@(2) + [Text.Encoding]::UTF8.GetBytes($Name) + @(0) + [BitConverter]::GetBytes($Value))
}
function ReadShortcuts([string]$Path) {
    $data = [IO.File]::ReadAllBytes($Path)
    $pos = 11                                   # past: 0, "shortcuts", 0
    $list = @()
    $readName = { $end = [Array]::IndexOf($data, [byte]0, $pos); $text = [Text.Encoding]::UTF8.GetString($data, $pos, $end - $pos); Set-Variable pos ($end + 1) -Scope 1; $text }
    while ($data[$pos] -ne 8) {
        $pos++
        [void](& $readName)
        $entry = @{}
        $depth = 1
        while ($depth -gt 0) {
            $kind = $data[$pos]; $pos++
            if ($kind -eq 8) { $depth--; continue }
            $name = & $readName
            if ($kind -eq 0) { $depth++ }
            elseif ($kind -eq 1) { $value = & $readName; if ($depth -eq 1) { $entry[$name] = $value } }
            elseif ($kind -eq 2) { if ($depth -eq 1) { $entry[$name] = [BitConverter]::ToUInt32($data, $pos) }; $pos += 4 }
            else { throw "Unknown type $kind in $Path" }
        }
        $list += , $entry
    }
    , $list
}

try {
    # ---- a made-up Epic Games Launcher ------------------------------------------
    # Alpha    installed, with a cover in the launcher's picture folder
    # AlphaDlc an add-on of Alpha (its installation names Alpha's as its parent)
    # Echo     "installed", but its program is not on disk
    # Fox      its installation never completed
    # Beta     owned, never installed: not in the list of installations at all
    $title = 'Alpha ' + [char]0x6D4B + [char]0x8BD5
    $alphaDir = Join-Path $Games 'Alpha'
    New-Item -ItemType Directory -Force -Path $alphaDir, (Join-Path $Games 'Echo'), (Join-Path $Games 'Fox'), $Config, (Join-Path $Steam 'userdata\0\config') | Out-Null

    $compiler = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
    if (-not (Test-Path $compiler)) { $compiler = Join-Path $env:WINDIR 'Microsoft.NET\Framework\v4.0.30319\csc.exe' }
    $source = Join-Path $Dir 'FakeGame.cs'
    WriteText $source 'class FakeGame { static void Main(string[] a) { System.Threading.Thread.Sleep(int.Parse(a[0]) * 1000); } }'
    $fakeGame = Join-Path $alphaDir 'bin\Alpha.exe'
    New-Item -ItemType Directory -Force -Path (Split-Path $fakeGame) | Out-Null
    & $compiler /nologo /target:winexe "/out:$fakeGame" $source
    if (-not (Test-Path $fakeGame)) { throw 'Could not build the stand-in game.' }
    Copy-Item $fakeGame (Join-Path $Games 'Fox\Fox.exe')

    function Catalog($ns, $item, $app, $name, $categories, $platform, $main, $md5) {
        @{ item = @{ id = $item; namespace = $ns; title = $name
                keyImages = @(@{ type = 'DieselGameBox'; url = ''; md5 = '' }, @{ type = 'DieselGameBoxTall'; url = ''; md5 = $md5 })
                categories = @($categories | ForEach-Object { @{ path = $_ } })
                releaseInfo = @(@{ appId = $app; platform = @($platform) })
                mainGameItem = $main } }
    }
    $md5 = '0123456789abcdef0123456789abcdef'
    WriteText (Join-Path $Epic 'cache\prod\catalog-cache.json') (@{ schemaVersion = 1; items = @{
        itema = (Catalog 'nsa' 'itema' 'AppA' $title @('games', 'applications') 'Windows' $null $md5)
        itemb = (Catalog 'nsb' 'itemb' 'AppB' 'Beta' @('public', 'games', 'applications') 'Windows' $null '')
        itemc = (Catalog 'nsa' 'itemc' 'AppC' 'Alpha DLC' @('addons', 'applications') 'Windows' @{ id = 'itema' } '')
        iteme = (Catalog 'nse' 'iteme' 'AppE' 'Echo' @('games', 'applications') 'Windows' $null '')
        itemf = (Catalog 'nsf' 'itemf' 'AppF' 'Fox' @('games', 'applications') 'Windows' $null '') } } | ConvertTo-Json -Depth 8 -Compress)
    New-Item -ItemType Directory -Force -Path (Join-Path $Epic 'images') | Out-Null
    [IO.File]::WriteAllBytes((Join-Path $Epic "images\$md5.jpg"), [byte[]](0xFF, 0xD8, 0xFF, 0xE0, 1, 2, 3, 4))

    function Installation($id, $complete, $dir, $ns, $item, $app, $program, $parent) {
        $record = [ordered]@{ installationId = $id; complete = $complete; dir = $dir; platform = 'Windows'; namespace = $ns; itemId = $item; artifactId = $app }
        if ($parent) { $record.parentInstallationId = $parent }
        $record.launchCommand = ''; $record.launchExecutable = $program
        $record | ConvertTo-Json -Compress
    }
    $header = '{"version":1,"writtenAt":"2026-01-01T00:00:00Z","entries":6}'
    $installed = @($header,
        (Installation 'AAAA' $false $alphaDir 'nsa' 'itema' 'AppA' 'bin/Alpha.exe' $null),
        (Installation 'CCCC' $true $alphaDir 'nsa' 'itemc' 'AppC' '' 'AAAA'),
        (Installation 'AAAA' $true $alphaDir 'nsa' 'itema' 'AppA' 'bin/Alpha.exe' $null),
        (Installation 'EEEE' $true (Join-Path $Games 'Echo') 'nse' 'iteme' 'AppE' 'Echo.exe' $null),
        (Installation 'FFFF' $true (Join-Path $Games 'Fox') 'nsf' 'itemf' 'AppF' 'Fox.exe' $null),
        (Installation 'FFFF' $false (Join-Path $Games 'Fox') 'nsf' 'itemf' 'AppF' 'Fox.exe' $null)) -join "`n"
    WriteText (Join-Path $Epic 'installations.jsonl') ($installed + "`n")

    # ---- a made-up Steam, with one shortcut of the user's own ------------------
    $foreign = [byte[]]((VdfNumber 'appid' 2596069104) + (VdfString 'AppName' 'Notepad') + (VdfString 'Exe' '"C:\Windows\notepad.exe"') +
        (VdfString 'StartDir' '"C:\Windows\"') + (VdfString 'icon' '') + (VdfString 'LaunchOptions' '') + (VdfNumber 'LastPlayTime' 1700000000) +
        @(0) + [Text.Encoding]::UTF8.GetBytes('tags') + @(0) + (VdfString '0' 'favorite') + @(8) + @(8))
    $original = [byte[]](@(0) + [Text.Encoding]::UTF8.GetBytes('shortcuts') + @(0) + @(0) + [Text.Encoding]::UTF8.GetBytes('0') + @(0) + $foreign + @(8, 8))
    [IO.File]::WriteAllBytes($Shortcuts, $original)

    # ---- what is found ---------------------------------------------------------
    'Reading what is installed'
    Check '--epic-check runs' ((Run '--epic-check') -eq 0)
    Check 'one game is installed (not the add-on, the missing one, the unfinished one)' ((LogText) -match ': 1 installed \(Alpha ')

    # ---- putting the entries into Steam ----------------------------------------
    'Adding to Steam'
    Check '--epic-sync succeeds' ((Run '--epic-sync') -eq 0)
    $list = ReadShortcuts $Shortcuts
    $alpha = $list | Where-Object { $_.LaunchOptions -eq '--epic-launch nsa:itema:AppA' }
    Check 'two entries: the user''s own and the game' ($list.Count -eq 2)
    Check 'the user''s own entry comes first, unchanged' ($list[0].AppName -eq 'Notepad' -and $list[0].LastPlayTime -eq 1700000000 -and $list[0].appid -eq 2596069104)
    Check 'the game is listed under its own name' ($alpha -and $alpha.AppName -eq $title)
    Check 'the game''s entry starts this program' ($alpha -and $alpha.Exe -eq "`"$Executable`"")
    Check 'the game''s icon is its own program' ($alpha -and $alpha.icon -eq $fakeGame)
    Check 'the cover is in Steam''s picture folder' ($alpha -and (Test-Path (Join-Path $Config "grid\$($alpha.appid)p.jpg")))
    Check 'the file as it was is kept next to it' ((Test-Path "$Shortcuts.couchswitch.bak") -and
        [Convert]::ToBase64String([IO.File]::ReadAllBytes("$Shortcuts.couchswitch.bak")) -eq [Convert]::ToBase64String($original))
    Check 'the folder of no account is left alone' (-not (Test-Path (Join-Path $Steam 'userdata\0\config\shortcuts.vdf')))

    $before = [Convert]::ToBase64String([IO.File]::ReadAllBytes($Shortcuts))
    $stamp = (Get-Item $Shortcuts).LastWriteTimeUtc
    Start-Sleep -Milliseconds 1100
    Check 'a second pass succeeds' ((Run '--epic-sync') -eq 0)
    Check 'a second pass writes nothing' ((Get-Item $Shortcuts).LastWriteTimeUtc -eq $stamp -and
        [Convert]::ToBase64String([IO.File]::ReadAllBytes($Shortcuts)) -eq $before)

    # ---- this program has moved --------------------------------------------------
    'Another copy of the program'
    # A user rename and a tag on a managed entry must survive switching launchers.
    $raw = [IO.File]::ReadAllBytes($Shortcuts)
    $latin = [Text.Encoding]::GetEncoding(28591)
    $oldTitle = $latin.GetString((VdfString 'AppName' $title))
    $renamed = $latin.GetString((VdfString 'AppName' 'Custom title'))
    $emptyTags = [string][char]0 + 'tags' + [char]0 + [char]8
    $tagged = [string][char]0 + 'tags' + [char]0 + $latin.GetString((VdfString '0' 'My category')) + [char]8
    $modified = $latin.GetString($raw).Replace($oldTitle, $renamed).Replace($emptyTags, $tagged)
    [IO.File]::WriteAllBytes($Shortcuts, $latin.GetBytes($modified))
    $copy = Join-Path $Dir 'copy\CouchSwitch.exe'
    New-Item -ItemType Directory -Force -Path (Split-Path $copy) | Out-Null
    Copy-Item $Executable $copy
    Check 'a pass from the copy succeeds' ((Run '--epic-sync' $copy) -eq 0)
    $moved = (ReadShortcuts $Shortcuts) | Where-Object { $_.LaunchOptions -eq '--epic-launch nsa:itema:AppA' }
    Check 'the entry now starts the copy' ($moved -and $moved.Exe -eq "`"$copy`"")
    Check 'and keeps its number, so its pictures still fit' ($moved -and $moved.appid -eq $alpha.appid)
    Check 'migration preserves the custom title and tag' ($moved.AppName -eq 'Custom title' -and
        $latin.GetString([IO.File]::ReadAllBytes($Shortcuts)).Contains($tagged))
    Check 'a pass from the first one puts it back' ((Run '--epic-sync') -eq 0 -and
        @((ReadShortcuts $Shortcuts) | Where-Object { $_.Exe -eq "`"$Executable`"" }).Count -eq 1)

    # ---- starting a game -----------------------------------------------------------
    'Starting a game'
    $launch = Start-Process -FilePath $Executable -ArgumentList '--epic-launch nsa:itema:AppA' -PassThru
    Start-Sleep -Seconds 3
    Check 'the launcher is asked with its own link' ((LogText).Contains('would open com.epicgames.launcher://apps/nsa%3Aitema%3AAppA?action=launch&silent=true'))
    Check 'it waits for the game to come up' (-not $launch.HasExited)
    $game = Start-Process -FilePath $fakeGame -ArgumentList '6' -PassThru
    Start-Sleep -Seconds 4
    Check 'it stays while the game runs' (-not $launch.HasExited)
    # A launcher can hand over to a second executable before it exits.
    $next = Start-Process -FilePath $fakeGame -ArgumentList '8' -PassThru
    $game.WaitForExit()
    Start-Sleep -Seconds 4
    Check 'a replacement in the same folder keeps the game running' (-not $next.HasExited -and -not $launch.HasExited)
    $next.WaitForExit()
    Check 'it ends once the game has ended' ($launch.WaitForExit(10000) -and $launch.ExitCode -eq 0)
    if (-not $launch.HasExited) { $launch.Kill() }

    $launch = Start-Process -FilePath $Executable -ArgumentList '--epic-launch nsa:itema:AppA' -PassThru
    Check 'it gives up when the game never comes up' ($launch.WaitForExit(20000) -and $launch.ExitCode -eq 1)
    if (-not $launch.HasExited) { $launch.Kill() }

    # ---- the game is uninstalled -----------------------------------------------------
    'Uninstalling'
    WriteText (Join-Path $Epic 'installations.jsonl') ($header + "`n")
    Check 'a pass succeeds' ((Run '--epic-sync') -eq 0)
    $list = ReadShortcuts $Shortcuts
    Check 'the game''s entry is gone' (-not ($list | Where-Object { $_.LaunchOptions -like '--epic-launch*' }))
    Check 'its pictures are gone' (@(Get-ChildItem (Join-Path $Config 'grid')).Count -eq 0)
    Check 'the user''s own entry stays' ($list.Count -eq 1 -and $list[0].AppName -eq 'Notepad')

    # ---- a list of installations that cannot be read is not "nothing installed" -------
    'A file that cannot be read'
    WriteText (Join-Path $Epic 'installations.jsonl') ($installed + "`n")
    [void](Run '--epic-sync')
    $lock = [IO.File]::Open((Join-Path $Epic 'installations.jsonl'), 'Open', 'ReadWrite', 'None')
    try {
        Check 'the pass reports the failure' ((Run '--epic-sync') -eq 1)
    }
    finally { $lock.Close() }
    Check 'and leaves the entries as they were' (@((ReadShortcuts $Shortcuts) | Where-Object { $_.LaunchOptions -like '--epic-launch*' }).Count -eq 1)

    # ---- nor is a list that is not there, or a game on a drive that is not there -------
    Rename-Item (Join-Path $Epic 'installations.jsonl') 'installations.jsonl.away'
    Check 'a pass without the list of installations changes nothing' ((Run '--epic-sync') -eq 1 -and
        @((ReadShortcuts $Shortcuts) | Where-Object { $_.LaunchOptions -like '--epic-launch*' }).Count -eq 1)
    Rename-Item (Join-Path $Epic 'installations.jsonl.away') 'installations.jsonl'
    $free = [char[]]'QRSTUVWXYZ' | Where-Object { -not (Test-Path "${_}:\") } | Select-Object -First 1
    if ($free) {
        $away = Installation 'AAAA' $true "${free}:\Games\Alpha" 'nsa' 'itema' 'AppA' 'bin/Alpha.exe' $null
        WriteText (Join-Path $Epic 'installations.jsonl') ($header + "`n" + $away + "`n")
        Check 'a game on a drive that is not there fails the pass' ((Run '--epic-sync') -eq 1)
        Check 'and keeps its entry and its cover' (@((ReadShortcuts $Shortcuts) | Where-Object { $_.LaunchOptions -like '--epic-launch*' }).Count -eq 1 -and
            @(Get-ChildItem (Join-Path $Config 'grid')).Count -ge 1)
        WriteText (Join-Path $Epic 'installations.jsonl') ($installed + "`n")
    }

    # ---- a file that is something else is left alone ------------------------------------
    $other = Join-Path $Steam 'userdata\456\config'
    New-Item -ItemType Directory -Force -Path $other | Out-Null
    [IO.File]::WriteAllText((Join-Path $other 'shortcuts.vdf'), 'something else')
    Check 'a pass over an unexpected file reports it' ((Run '--epic-sync') -eq 1)
    Check 'and does not touch it' ([IO.File]::ReadAllText((Join-Path $other 'shortcuts.vdf')) -eq 'something else')
    Remove-Item -Recurse -Force (Join-Path $Steam 'userdata\456')

    # ---- kept up to date in the background -----------------------------------------------
    'In the background'
    [void](Run '--epic-remove')
    $watch = Start-Process -FilePath $Executable -ArgumentList '--epic-watch' -PassThru
    try {
        $hasGame = { @((ReadShortcuts $Shortcuts) | Where-Object { $_.LaunchOptions -like '--epic-launch*' }).Count -eq 1 }
        $hasNone = { @((ReadShortcuts $Shortcuts) | Where-Object { $_.LaunchOptions -like '--epic-launch*' }).Count -eq 0 }
        Check 'the entries are put in when it starts' (WaitUntil $hasGame 10)
        WriteText (Join-Path $Epic 'installations.jsonl') ($header + "`n")
        Check 'a game that is uninstalled is taken out' (WaitUntil $hasNone 15)
        WriteText (Join-Path $Epic 'installations.jsonl') ($installed + "`n")
        Check 'a game that is installed is added' (WaitUntil $hasGame 15)
        [IO.File]::WriteAllBytes($Shortcuts, $original)       # Steam writes its own list over the file
        Check 'entries that Steam has written over are put back' (WaitUntil $hasGame 15)
        Check 'it keeps running' (-not $watch.HasExited)
    }
    finally { if (-not $watch.HasExited) { $watch.Kill(); [void]$watch.WaitForExit(5000) } }

    # ---- taking everything out again -------------------------------------------------------
    'Turning it off'
    Check '--epic-remove succeeds' ((Run '--epic-remove') -eq 0)
    Check 'the file is what it was before, byte for byte' ([Convert]::ToBase64String([IO.File]::ReadAllBytes($Shortcuts)) -eq [Convert]::ToBase64String($original))
}
finally {
    Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($Dir, [StringComparison]::OrdinalIgnoreCase) } | Stop-Process -Force -ErrorAction SilentlyContinue
    if ($script:Failed -gt 0) {
        ''
        'Log:'
        LogText
    }
    Remove-Item -Recurse -Force $Dir -ErrorAction SilentlyContinue
}

''
if ($script:Failed -gt 0) { "$($script:Failed) check(s) FAILED"; exit 1 }
'All checks passed'
