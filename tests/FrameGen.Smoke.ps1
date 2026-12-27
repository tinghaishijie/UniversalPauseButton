# Smoke test for the frame generation row and the target frame rate (Lossless Scaling):
# runs CouchSwitch.exe's one-shot commands against a made-up Lossless Scaling settings
# folder. The real Lossless Scaling is not touched: no key is pressed, and it is neither
# ended nor started.
#
# CouchSwitch may keep running: only one-shot commands are used. What the running app adds
# (waiting for Game Bar to close, the widget's state file), the restart of Lossless Scaling
# and real display changes are not covered here.
param(
    [string]$Executable = (Join-Path $PSScriptRoot '..\build\x64\Release\CouchSwitch.exe')
)

$ErrorActionPreference = 'Stop'
$Executable = (Resolve-Path $Executable).Path
$Dir = Join-Path ([IO.Path]::GetTempPath()) ('couchswitch-framegen-test-' + [Guid]::NewGuid().ToString('N'))
$Ls = Join-Path $Dir 'ls'
$Log = Join-Path $Dir 'CouchSwitch.log'
$Settings = Join-Path $Ls 'Settings.xml'
$State = Join-Path $Ls 'state.txt'
$script:Failed = 0

$env:COUCHSWITCH_DATA_DIR = $Dir
$env:COUCHSWITCH_TEST_LS = $Ls

function Check([string]$Name, $Ok) {
    if ($Ok) { "  PASS  $Name" } else { "  FAIL  $Name"; $script:Failed++ }
}
function Run([string]$Arguments) {
    (Start-Process -FilePath $Executable -ArgumentList $Arguments -WindowStyle Hidden -PassThru -Wait).ExitCode
}
function LastLine { if (Test-Path $Log) { @(Get-Content $Log -Encoding UTF8)[-1] } else { '' } }
# A settings file the way Lossless Scaling writes it. $Hotkey $null leaves the two values out.
function WriteSettings($Hotkey, [string]$Modifiers) {
    $values = if ($null -ne $Hotkey) { "  <Hotkey>$Hotkey</Hotkey>`r`n  <HotkeyModifierKeys>$Modifiers</HotkeyModifierKeys>`r`n" } else { '' }
    $xml = "<?xml version=`"1.0`" encoding=`"utf-8`"?>`r`n<Settings>`r`n  <WindowMaximized>true</WindowMaximized>`r`n$values  <StartAsAdmin>true</StartAsAdmin>`r`n</Settings>`r`n"
    [IO.File]::WriteAllText($Settings, $xml, (New-Object Text.UTF8Encoding $true))
}
# A settings file with one profile for each target frame rate given.
function WriteProfiles([string[]]$Targets) {
    $profiles = ($Targets | ForEach-Object { "    <Profile>`r`n      <Title>Game</Title>`r`n      <LSFG3Target>$_</LSFG3Target>`r`n      <LSFGFlowScale>50</LSFGFlowScale>`r`n    </Profile>`r`n" }) -join ''
    $xml = "<?xml version=`"1.0`" encoding=`"utf-8`"?>`r`n<Settings>`r`n  <Hotkey>S</Hotkey>`r`n  <GameProfiles>`r`n$profiles  </GameProfiles>`r`n</Settings>`r`n"
    [IO.File]::WriteAllText($Settings, $xml, (New-Object Text.UTF8Encoding $false))
}
function Targets { ([regex]::Matches([IO.File]::ReadAllText($Settings), '<LSFG3Target>([^<]*)<') | ForEach-Object { $_.Groups[1].Value }) -join ',' }
# Presses the row once and returns the log line that says what was sent.
function Press {
    $script:Exit = Run '--framegen-toggle'
    LastLine
}

try {
    New-Item -ItemType Directory -Force -Path $Ls | Out-Null

    'Not installed'
    Check 'the check says so and fails' ((Run '--framegen-check') -eq 1 -and (LastLine) -match 'is not installed')
    Check 'a press sends nothing' ((Press) -match 'not installed; nothing sent' -and $script:Exit -eq 1)

    'Installed, not running'
    WriteSettings 'S' 'Alt Control'
    Set-Content -Path $State -Value '1' -Encoding ASCII
    Check 'the check says so and fails' ((Run '--framegen-check') -eq 1 -and (LastLine) -match 'installed but not running; its shortcut: Ctrl\+Alt\+S')
    Check 'a press sends nothing' ((Press) -match 'not running; nothing sent' -and $script:Exit -eq 1)

    'Running'
    Set-Content -Path $State -Value '2' -Encoding ASCII
    Check 'the check passes and sees no scaling' ((Run '--framegen-check') -eq 0 -and (LastLine) -match 'running and not scaling')
    Check 'a press sends the shortcut' ((Press) -match 'would send Ctrl\+Alt\+S to Lossless Scaling' -and $script:Exit -eq 0)
    Check 'after it scaling is on' ((Run '--framegen-check') -eq 0 -and (LastLine) -match 'scaling a window')
    Check 'a second press sends it again' ((Press) -match 'would send Ctrl\+Alt\+S' -and $script:Exit -eq 0)
    Check 'and scaling is off' ((Run '--framegen-check') -eq 0 -and (LastLine) -match 'running and not scaling')

    'The shortcut follows the settings file'
    $cases = @(
        @('S', 'Alt', 'Alt\+S'),
        @('F10', 'None', 'F10 to '),
        @('D1', 'Control, Shift', 'Ctrl\+Shift\+D1'),
        @('NumPad7', 'Shift', 'Shift\+NumPad7'),
        @('PageDown', 'Windows Alt', 'Alt\+Win\+PageDown'),
        @('OemTilde', 'Control Alt Shift', 'Ctrl\+Shift\+Alt\+OemTilde')
    )
    foreach ($case in $cases) {
        WriteSettings $case[0] $case[1]
        Check ($case[1] + ' + ' + $case[0]) ((Press) -match ('would send ' + $case[2]) -and $script:Exit -eq 0)
    }
    WriteSettings $null ''
    Check 'no shortcut in the file: Lossless Scaling''s own default' ((Press) -match 'would send Ctrl\+Alt\+S' -and $script:Exit -eq 0)

    'A shortcut this app cannot send'
    WriteSettings 'BrowserHome' 'Alt'
    Check 'an unknown key sends nothing' ((Press) -match 'could not read Lossless Scaling''s shortcut.*nothing sent' -and $script:Exit -eq 1)
    WriteSettings 'S' 'Alt Hyper'
    Check 'an unknown modifier sends nothing' ((Press) -match 'could not read Lossless Scaling''s shortcut.*nothing sent' -and $script:Exit -eq 1)

    'Target frame rate'
    Remove-Item (Join-Path $Ls 'gamebar') -ErrorAction SilentlyContinue
    WriteProfiles '144', '144'
    $original = [IO.File]::ReadAllText($Settings)
    Check 'the check tells the rate' ((Run '--framegen-check') -eq 0 -and (LastLine) -match 'target frame rate: 144 in 2 profiles;')
    Check 'a new rate is written to every profile' ((Run '--framegen-target 60') -eq 0 -and (Targets) -eq '60,60' -and (LastLine) -match 'set to 60 \(was 144\) in 2 profiles')
    Check 'nothing else in the file changes' ([IO.File]::ReadAllText($Settings) -eq $original.Replace('>144<', '>60<'))
    Check 'the file as it was is kept next to it' ([IO.File]::ReadAllText($Settings + '.couchswitch.bak') -eq $original)
    $lines = @(Get-Content $Log -Encoding UTF8).Count
    $stamp = (Get-Item $Settings).LastWriteTimeUtc
    Check 'the same rate again changes nothing' ((Run '--framegen-target 60') -eq 1 -and (Get-Item $Settings).LastWriteTimeUtc -eq $stamp -and @(Get-Content $Log -Encoding UTF8).Count -eq $lines)
    WriteProfiles '59.94', '120'
    Check 'profiles that differ all get the rate' ((Run '--framegen-target 144') -eq 0 -and (Targets) -eq '144,144')
    Set-Content -Path $State -Value '1' -Encoding ASCII
    Check 'not running: the file is changed, nothing is restarted' ((Run '--framegen-target 60') -eq 0 -and (Targets) -eq '60,60' -and (LastLine) -match 'it is not running')
    Set-Content -Path $State -Value '2' -Encoding ASCII
    Check 'a rate that is no rate is refused' ((Run '--framegen-target fast') -eq 2 -and (Targets) -eq '60,60')
    Check 'a rate out of range is refused' ((Run '--framegen-target 5') -eq 2 -and (Targets) -eq '60,60')
    Remove-Item $Settings, ($Settings + '.couchswitch.bak')
    Check 'not installed: nothing to do' ((Run '--framegen-target 60') -eq 1 -and -not (Test-Path $Settings))

    'Per-display HDR and FPS'
    $root = 'HKCU:\Software\CouchSwitchTvTest'
    if (Test-Path $root) { throw 'Private test registry is already in use.' }
    New-Item -Path $root | Out-Null
    try {
        $env:COUCHSWITCH_TV_TEST_REGISTRY = '1'
        $env:COUCHSWITCH_FAKE_STREAM = Join-Path $Dir 'stream.client'
        $env:COUCHSWITCH_FAKE_TV_MODE = '1'
        $key = "$root\Software\CouchSwitch"
        $snapshot = Join-Path $Dir 'stream.display'
        function SetOption($Name, $Value) {
            New-ItemProperty -Path $key -Name $Name -Value $Value -PropertyType DWord -Force | Out-Null
        }
        function HdrValues {
            (([xml][IO.File]::ReadAllText($Settings)).Settings.GameProfiles.Profile |
                ForEach-Object { $_.HdrSupport }) -join ','
        }
        WriteProfiles '59.94', '60'
        $xml = [IO.File]::ReadAllText($Settings).Replace('</Profile>', '<HdrSupport>false</HdrSupport></Profile>')
        [IO.File]::WriteAllText($Settings, $xml)
        Check 'HDR is opt-in even for a named screen' ((Run '--framegen-target tv') -eq 1 -and (HdrValues) -eq 'false,false')
        if (-not (Test-Path $key)) { throw 'Registry isolation unavailable.' }
        SetOption LsHdrFollowsScreen 1
        Check 'TV changes only HDR when FPS already matches' ((Run '--framegen-target follow') -eq 0 -and (HdrValues) -eq 'true,true' -and (Targets) -eq '59.94,60')
        Check 'exactly the HDR settings changed' ([IO.File]::ReadAllText($Settings) -ceq $xml.Replace('>false<','>true<'))
        Check 'check reports HDR' ((Run '--framegen-check') -eq 0 -and (LastLine) -match 'HDR: on')
        Check 'repeat does not restart LS' ((Run '--framegen-target follow') -eq 1)
        $env:COUCHSWITCH_FAKE_TV_MODE = '0'
        Check 'monitor turns HDR off without following FPS' ((Run '--framegen-target follow') -eq 0 -and [IO.File]::ReadAllText($Settings) -ceq $xml)
        SetOption LsTargetFollowsScreen 1
        SetOption TvStreamOnTv 1
        SetOption LsTargetOnTv 75
        New-Item -ItemType File -Path $snapshot | Out-Null
        Check 'stream uses the TV profile' ((Run '--framegen-target follow') -eq 0 -and (HdrValues) -eq 'true,true' -and (Targets) -eq '75,75')
        Check 'one backup holds both original settings' ([IO.File]::ReadAllText($Settings + '.couchswitch.bak') -ceq $xml)
        [IO.File]::WriteAllBytes($snapshot, [byte[]](1,0,0,0,1,0,0,0,1,0,0,0))
        Check 'tablet follows its own profile' ((Run '--framegen-target follow') -eq 0 -and (Targets) -eq '165,165' -and (HdrValues) -eq 'true,true')
        SetOption LsTargetOnTablet 120
        SetOption LsHdrOnTablet 0
        Check 'tablet settings can be changed independently' ((Run '--framegen-target tablet') -eq 0 -and (Targets) -eq '120,120' -and (HdrValues) -eq 'false,false')
        Check 'TV profile stays independent' ((Run '--framegen-target tv') -eq 0 -and (Targets) -eq '75,75' -and (HdrValues) -eq 'true,true')
        Remove-Item -LiteralPath $snapshot
        Check 'manually selecting the monitor changes both' ((Run '--framegen-target follow') -eq 0 -and (HdrValues) -eq 'false,false' -and (Targets) -eq '144,144')
        SetOption LsHdrOnMonitor 1
        Check 'monitor override works at unchanged FPS' ((Run '--framegen-target monitor') -eq 0 -and (HdrValues) -eq 'true,true')
        Check 'numeric FPS leaves HDR alone' ((Run '--framegen-target 90') -eq 0 -and (HdrValues) -eq 'true,true')
        WriteProfiles '90', '90'
        Check 'omitted HDR is added to each profile' ((Run '--framegen-target tv') -eq 0 -and (HdrValues) -eq 'true,true')
        $bad = $xml.Replace('</HdrSupport>', '')
        [IO.File]::WriteAllText($Settings, $bad)
        Check 'incomplete HDR does not cause a partial write' ((Run '--framegen-target tv') -eq 2 -and [IO.File]::ReadAllText($Settings) -ceq $bad)
    }
    finally {
        Remove-Item Env:\COUCHSWITCH_TV_TEST_REGISTRY, Env:\COUCHSWITCH_FAKE_STREAM, Env:\COUCHSWITCH_FAKE_TV_MODE -ErrorAction SilentlyContinue
        Remove-Item -LiteralPath $root -Recurse -Force
    }

    'Game Bar in front'
    WriteSettings 'S' 'Alt Control'
    New-Item -ItemType File -Force -Path (Join-Path $Ls 'gamebar') | Out-Null
    Check 'the check says that a press would wait' ((Run '--framegen-check') -eq 0 -and (LastLine) -match 'a press would wait')
}
finally {
    Remove-Item Env:\COUCHSWITCH_DATA_DIR, Env:\COUCHSWITCH_TEST_LS -ErrorAction SilentlyContinue
    Remove-Item -Recurse -Force $Dir -ErrorAction SilentlyContinue
}

''
if ($script:Failed -eq 0) { 'All frame generation checks passed.' } else { "$($script:Failed) check(s) FAILED."; exit 1 }
