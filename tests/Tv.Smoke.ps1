# Smoke test for the TV integration: drives CouchSwitch.exe against the mock
# TV in tests\MockTv.ps1 and sends it the window messages Windows sends on sleep and
# wake. No real TV is contacted, the PC does not sleep, and no screen is switched.
#
# Exit CouchSwitch first. The app's settings and startup registration are
# backed up and restored afterwards.
param(
    [string]$Executable = (Join-Path $PSScriptRoot '..\x64\Release\CouchSwitch.exe')
)

$ErrorActionPreference = 'Stop'
$Executable = (Resolve-Path $Executable).Path
if (Get-Process CouchSwitch -ErrorAction SilentlyContinue) {
    throw 'Exit CouchSwitch before running this test.'
}

Add-Type -AssemblyName System.Security
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class TvTestWindow {
    [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr w, int id);
    [DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr w);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern IntPtr SendMessageTimeout(
        IntPtr w, uint msg, IntPtr size, System.Text.StringBuilder text, uint flags, uint timeout, out IntPtr result);
    public static string Status(IntPtr dialog) {
        var text = new System.Text.StringBuilder(400);
        IntPtr result;
        if (SendMessageTimeout(GetDlgItem(dialog, 253), 13, (IntPtr)text.Capacity, text, 2, 300, out result) == IntPtr.Zero)
            return "";
        return text.ToString();
    }
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindow(string cls, string title);
    [DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr w, uint m, IntPtr p, IntPtr l);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr w, uint m, IntPtr p, IntPtr l);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern IntPtr OpenEventW(uint access, bool inherit, string name);
    [DllImport("kernel32.dll")] static extern bool SetEvent(IntPtr e);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
    // What a button of the Game Bar widget does: set one of the app's named events.
    public static bool Signal(string name) {
        IntPtr e = OpenEventW(2, false, name);
        if (e == IntPtr.Zero) return false;
        bool ok = SetEvent(e);
        CloseHandle(e);
        return ok;
    }
}
'@

$Port = 18766
$Key = 'HKCU:\Software\CouchSwitch'
$RunKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$Dir = Join-Path ([IO.Path]::GetTempPath()) ('upb-tv-test-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $Dir | Out-Null
$Log = Join-Path $Dir 'CouchSwitch.log'
$script:Failed = 0
$script:App = $null
$script:Window = [IntPtr]::Zero

# ---- helpers ----------------------------------------------------------------

function Http([string]$Url) {
    $client = New-Object Net.WebClient
    $client.Proxy = $null
    try { $client.DownloadString($Url) } finally { $client.Dispose() }
}
function State { Http "http://localhost:$Port/state" | ConvertFrom-Json }
function Control([string]$Query) { Http "http://localhost:$Port/control?$Query" | Out-Null }
function Run([string]$Arguments) { (Start-Process -FilePath $Executable -ArgumentList $Arguments -PassThru -Wait).ExitCode }
function Check([string]$Name, $Ok) {
    if ($Ok) { "  PASS  $Name" }
    else { "  FAIL  $Name   [mock: $(Http "http://localhost:$Port/state")]"; $script:Failed++ }
}
function WaitUntil([scriptblock]$Condition, [int]$Seconds) {
    $end = (Get-Date).AddSeconds($Seconds)
    while ((Get-Date) -lt $end) { if (& $Condition) { return $true }; Start-Sleep -Milliseconds 200 }
    return $false
}
function IsSuspended($Process) {
    $Process.Refresh()
    @($Process.Threads | Where-Object { -not ($_.ThreadState -eq 'Wait' -and $_.WaitReason -eq 'Suspended') }).Count -eq 0
}
function SetValue([string]$Name, $Value) {
    $kind = if ($Value -is [string]) { 'String' } else { 'DWord' }
    Set-ItemProperty -Path $Key -Name $Name -Value $Value -Type $kind
}
function StartApp([string]$FakeMode, [switch]$AsIfJustBooted) {
    $env:COUCHSWITCH_TEST_BOOT = if ($AsIfJustBooted) { '1' } else { $null }
    $env:COUCHSWITCH_FAKE_TV_MODE = $FakeMode
    $script:App = Start-Process -FilePath $Executable -ArgumentList '--background' -PassThru
    $env:COUCHSWITCH_TEST_BOOT = $null
    $script:Window = [IntPtr]::Zero
    WaitUntil {
        $script:Window = [TvTestWindow]::FindWindow('CouchSwitch_WndClass', 'CouchSwitch_Systray_Window')
        $script:Window -ne [IntPtr]::Zero
    } 8 | Out-Null
}
function StopApp {
    if ($script:App -and -not $script:App.HasExited) {
        if ($script:Window -ne [IntPtr]::Zero) { [TvTestWindow]::PostMessage($script:Window, 0x10, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null }
        if (-not $script:App.WaitForExit(5000)) { Stop-Process -Id $script:App.Id -Force }
    }
    $script:App = $null
}
function Power([int]$Event) { [TvTestWindow]::SendMessage($script:Window, 0x0218, [IntPtr]$Event, [IntPtr]::Zero) | Out-Null }
$Suspend = 0x4; $ResumeAutomatic = 0x12; $ResumeUser = 0x7

# ---- back up settings --------------------------------------------------------

if (-not (Test-Path $Key)) { New-Item -Path $Key -Force | Out-Null }
$Backup = @{}
$item = Get-Item $Key
foreach ($name in $item.GetValueNames()) {
    $Backup[$name] = @{ Value = $item.GetValue($name); Kind = $item.GetValueKind($name) }
}
$RunBackup = (Get-ItemProperty -Path $RunKey -Name CouchSwitch -ErrorAction SilentlyContinue).CouchSwitch

$mock = $null
$target = $null
try {
    $env:COUCHSWITCH_DATA_DIR = $Dir
    # The streaming host is simulated throughout: a client is connected while this file
    # exists. A Sunshine that happens to run on this PC is not looked at.
    $streamClient = "$Dir\stream.client"
    $env:COUCHSWITCH_FAKE_STREAM = $streamClient
    # So is the mouse pointer: its position is read from this file, and what the app does
    # to it is written to <file>.state. Game Bar's Gamepad Cursor is read from a throwaway key.
    $pointer = "$Dir\pointer.txt"
    $env:COUCHSWITCH_FAKE_POINTER = $pointer
    $gamepadCursorKey = 'Software\CouchSwitchTvTest\GameInput'
    $env:COUCHSWITCH_GAMEPAD_CURSOR_KEY = $gamepadCursorKey
    [Microsoft.Win32.Registry]::CurrentUser.DeleteSubKeyTree('Software\CouchSwitchTvTest', $false)
    $mock = Start-Process powershell -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$PSScriptRoot\MockTv.ps1`" -Port $Port -Psk testkey" -WindowStyle Hidden -PassThru
    if (-not (WaitUntil { try { State | Out-Null; $true } catch { $false } } 15)) { throw 'The mock TV did not start.' }

    # A harmless process to stand in for "the game" that auto-pause freezes on sleep.
    $csc = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
    & $csc /nologo "/out:$Dir\PauseTarget.exe" (Join-Path $PSScriptRoot 'PauseTarget.cs') | Out-Null
    $target = Start-Process -FilePath "$Dir\PauseTarget.exe" -WindowStyle Hidden -PassThru

    # Test settings: quiet app, unusual hotkey, auto-pause aimed at the stand-in.
    SetValue Debug 0; SetValue TrayIcon 0; SetValue WidgetPause 0; SetValue Autostart 0
    SetValue EpicInSteam 0; SetValue LsTargetFollowsScreen 0
    SetValue PauseKey 0x87; SetValue PauseKeyModifiers 7
    SetValue PauseOnSleep 1; SetValue ProcessNameToPause 'PauseTarget.exe'

    'Importing settings (including the encrypted key) from a cec-mote-win config:'
    $entropy = [Text.Encoding]::UTF8.GetBytes('cec-mote-win/psk/v1')
    $blob = [Security.Cryptography.ProtectedData]::Protect([Text.Encoding]::UTF8.GetBytes('testkey'), $entropy, 'CurrentUser')
    $json = '{ "TvHost": "localhost:' + $Port + '", "TvMac": "", "PskProtected": "' + [Convert]::ToBase64String($blob) +
        '", "HdmiPort": 3, "TvOffOnSleep": true, "TvOnOnResume": true, "TvOnAtStartup": false, "TvOffOnShutdown": false, "OnlyInXboxTvMode": false }'
    Set-Content -Path "$Dir\config.json" -Value $json -Encoding UTF8
    Check '--tv-import succeeds' ((Run "--tv-import `"$Dir\config.json`"") -eq 0)
    $saved = Get-ItemProperty $Key
    Check 'settings arrived in the registry' ($saved.TvEnabled -eq 1 -and $saved.TvHost -eq "localhost:$Port" -and $saved.TvHdmiPort -eq 3 -and $saved.TvOnlyInXboxTvMode -eq 0)
    Check 'the key is stored encrypted, not in clear text' ($saved.TvPskProtected.Length -gt 100 -and $saved.TvPskProtected -notmatch 'testkey')

    ''
    'TV settings stay responsive while the mock is slow:'
    SetValue TvMac ''
    StartApp '1'
    function Dialog([string]$Title) { [TvTestWindow]::FindWindow('#32770', $Title) }
    function Command([IntPtr]$Window, [int]$Id) {
        [void][TvTestWindow]::PostMessage($Window, 0x111, [IntPtr]$Id, [IntPtr]::Zero)
    }
    [void][TvTestWindow]::PostMessage($script:Window, 0x8002, [IntPtr]::Zero, [IntPtr]::Zero)
    if (-not (WaitUntil { (Dialog 'CouchSwitch Settings') -ne [IntPtr]::Zero } 8)) { throw 'Settings did not open' }
    $settings = Dialog 'CouchSwitch Settings'
    function OpenTvDialog {
        Command $settings 228
        if (-not (WaitUntil { (Dialog 'CouchSwitch TV and display') -ne [IntPtr]::Zero } 5)) { throw 'TV dialog did not open' }
        Dialog 'CouchSwitch TV and display'
    }
    $dialog = OpenTvDialog
    Control 'delayNext=1800'
    Command $dialog 246
    Check 'the connection test returns to the message loop' (WaitUntil { [TvTestWindow]::Status($dialog) -like 'Testing*' } 1)
    Check 'a second request is disabled' (-not [TvTestWindow]::IsWindowEnabled([TvTestWindow]::GetDlgItem($dialog, 246)))
    Command $dialog 2
    Check 'cancel closes the dialog before the reply' (WaitUntil { (Dialog 'CouchSwitch TV and display') -eq [IntPtr]::Zero } 1)
    $dialog = OpenTvDialog
    Start-Sleep -Milliseconds 2100
    Check 'a late reply does not update a reopened dialog' ([TvTestWindow]::Status($dialog) -like 'Now:*')
    Command $dialog 246
    Check 'a new test reports the model' (WaitUntil { [TvTestWindow]::Status($dialog) -like 'Connected*MOCK-TV*' } 5)
    Command $dialog 1
    Check 'save closes after the MAC lookup' (WaitUntil { (Dialog 'CouchSwitch TV and display') -eq [IntPtr]::Zero } 5)
    Check 'the MAC was saved' ((Get-ItemProperty $Key).TvMac -eq 'AA:BB:CC:DD:EE:FF')
    Command $settings 2
    StopApp
    SetValue TvMac ''   # Keep subsequent wake tests from sending a magic packet.
    $env:COUCHSWITCH_FAKE_TV_MODE = $null

    'TV control from the command line:'
    Control 'failNext=2'
    Check '--tv-on retries, turns the TV on and selects HDMI 3' ((Run '--tv-on') -eq 0 -and (State).power -and (State).hdmi -eq 3)
    Check '--tv-volume-up' ((Run '--tv-volume-up') -eq 0 -and (State).volume -eq 11)
    Check '--tv-volume-down' ((Run '--tv-volume-down') -eq 0 -and (State).volume -eq 10)
    Check '--tv-mute mutes' ((Run '--tv-mute') -eq 0 -and (State).mute)
    Check '--tv-mute again unmutes' ((Run '--tv-mute') -eq 0 -and -not (State).mute)
    Control 'volumeUnsupported=1'
    Check 'volume falls back to the remote-control key when the TV refuses' ((Run '--tv-volume-up') -eq 0 -and @((State).ircc)[-1] -eq 'AAAAAQAAAAEAAAASAw==')
    Check 'mute falls back to the remote-control key' ((Run '--tv-mute') -eq 0 -and @((State).ircc)[-1] -eq 'AAAAAQAAAAEAAAAUAw==')
    Control 'volumeUnsupported=0'
    Control 'hdmi=1'
    Check '--tv-input selects HDMI 3 again' ((Run '--tv-input') -eq 0 -and (State).hdmi -eq 3)
    Control 'psk=someone-elses-key'
    $before = (State).requests
    Check 'wrong key: --tv-off fails and the TV stays on' ((Run '--tv-off') -eq 1 -and (State).power)
    Check 'wrong key: --tv-on gives up at once instead of retrying' ((Run '--tv-on') -eq 1 -and (State).requests -eq $before + 2)
    Check 'wrong key: volume does not fall back to remote keys' ((Run '--tv-volume-up') -eq 1 -and @((State).ircc).Count -eq 2)
    Check 'the log says the key was rejected' ((Get-Content $Log -Raw) -match 'rejected the pre-shared key')
    Control 'psk=testkey'
    Check '--tv-off turns the TV off' ((Run '--tv-off') -eq 0 -and -not (State).power)

    ''
    'Stream hook with "stream on the TV output" switched off (the TV is only turned off):'
    SetValue TvOnlyInXboxTvMode 1
    SetValue TvStreamOnTv 0
    Control 'power=1&hdmi=3'
    $env:COUCHSWITCH_FAKE_TV_MODE = '0'
    Check 'condition not met: --stream-start leaves the TV on' ((Run '--stream-start') -eq 0 -and (State).power)
    Check '--stream-end' ((Run '--stream-end') -eq 0 -and -not (Test-Path "$Dir\stream.active"))
    $env:COUCHSWITCH_FAKE_TV_MODE = '1'
    Check 'condition met: --stream-start turns the TV off and sets the guard' ((Run '--stream-start') -eq 0 -and -not (State).power -and (Test-Path "$Dir\stream.active"))
    Check '--stream-end clears the guard' ((Run '--stream-end') -eq 0 -and -not (Test-Path "$Dir\stream.active"))

    ''
    'Stream on the TV output, starting from the monitor (screens are only simulated):'
    SetValue TvStreamOnTv 1
    Control 'power=0'
    $env:COUCHSWITCH_FAKE_TV_MODE = '0'
    Check '--stream-start succeeds' ((Run '--stream-start') -eq 0)
    $text = Get-Content $Log -Raw
    Check 'moves the picture to the TV output and enters Xbox Mode' ($text -match 'would show Windows on the TV only' -and $text -match 'would enter Xbox Mode')
    Check 'does not turn the TV on' (-not (State).power)
    Check '--stream-end succeeds and clears the guard' ((Run '--stream-end') -eq 0 -and -not (Test-Path "$Dir\stream.active"))
    $text = Get-Content $Log -Raw
    Check 'after the stream nothing is switched back' ($text -notmatch 'would show Windows on the monitor only' -and $text -notmatch 'would leave Xbox Mode')
    Check 'the TV is still off afterwards' (-not (State).power)
    Control 'power=1&hdmi=2'
    Run '--stream-start' | Out-Null
    Check 'a TV that is showing something else is left on' ((State).power)
    Run '--stream-end' | Out-Null
    Control 'power=1&hdmi=3'
    Run '--stream-start' | Out-Null
    Check 'a TV that is showing this PC is turned off' (-not (State).power)
    Run '--stream-end' | Out-Null

    ''
    'Sleep and wake in TV mode (condition met):'
    Control 'power=1'
    StartApp '1'
    Check 'app started' ($script:Window -ne [IntPtr]::Zero -and -not $script:App.HasExited)
    Power $ResumeAutomatic
    Power $ResumeUser
    Start-Sleep -Seconds 1
    Check 'stray wake messages without a sleep do nothing' ((State).power)
    Check '--sleep-check: sleep would turn the TV off, and the check itself does not' ((Run '--sleep-check') -eq 0 -and (State).power)
    $before = (State).requests
    Power $Suspend
    Check 'sleep turns the TV off' (-not (State).power)
    Check 'after a single question to the TV' ((State).requests -eq $before + 2)
    Check 'sleep auto-pauses the game' (IsSuspended $target)
    Power $Suspend
    Check 'the second notice of the same sleep does nothing' ((State).requests -eq $before + 2)
    Power $ResumeAutomatic
    Check 'the wake logs how fast the sleep was dealt with' (
        (Get-Content $Log -Raw) -match 'The sleep notice came at \d\d:\d\d:\d\d\.\d{3} as a window message; .+ The TV was dealt with \d+ ms after it\.')
    Start-Sleep -Seconds 3
    Check 'a wake without a person (Wake-on-LAN) leaves the TV off' (-not (State).power)
    Check 'the game is resumed all the same' (-not (IsSuspended $target))
    Power $ResumeUser
    Check 'once a person is there, the TV turns on and selects HDMI 3' (WaitUntil { (State).power -and (State).hdmi -eq 3 } 10)
    $before = (State).requests
    Power $ResumeUser
    Start-Sleep -Seconds 1
    Check 'further wake messages of the same wake do nothing' ((State).requests -eq $before)
    Control 'hdmi=1'
    Check '--sleep-check: a TV that is showing another input would be left alone' ((Run '--sleep-check') -eq 1)
    Power $Suspend
    Check 'sleep leaves a TV alone that is showing another input' ((State).power -and
        (Get-Content $Log -Raw) -match 'PC sleep: the TV is off, showing something else, or not answering')
    Power $ResumeAutomatic
    Power $ResumeUser
    Check 'and the wake brings it back to HDMI 3' (WaitUntil { (State).power -and (State).hdmi -eq 3 } 10)
    Power $Suspend
    Power $ResumeAutomatic
    Run '--stream-start' | Out-Null
    Power $ResumeUser
    Start-Sleep -Seconds 3
    Check 'Wake-on-LAN followed by a stream never turns the TV on' (-not (State).power)
    Run '--stream-end' | Out-Null
    StopApp

    ''
    'A stream that is resumed after a wake (the streaming host runs no hook then):'
    Check '--stream-check: no stream' ((Run '--stream-check') -eq 1)
    Control 'power=1'
    StartApp '1'
    Power $Suspend
    Power $ResumeAutomatic
    Set-Content -Path $streamClient -Value 'connected'
    Check '--stream-check: a connected client counts as a stream' ((Run '--stream-check') -eq 0)
    Power $ResumeUser
    Check 'input from the stream is not taken for a person: the TV stays off' (
        (WaitUntil { (Get-Content $Log -Raw) -match 'A game stream is running; leaving the TV off \(start hook has not run' } 30) -and -not (State).power)
    Power $Suspend
    Power $ResumeUser
    Start-Sleep -Seconds 3
    Check 'a client left over from before the sleep holds the TV back at first' (-not (State).power)
    Remove-Item $streamClient
    Check 'once the host has dropped that client, the TV turns on for the person' (WaitUntil { (State).power -and (State).hdmi -eq 3 } 10)
    StopApp

    ''
    'Sleep and wake in monitor mode (condition not met):'
    Control 'power=1'
    StartApp '0'
    Check 'app started' ($script:Window -ne [IntPtr]::Zero -and -not $script:App.HasExited)
    $before = (State).requests
    Power $Suspend
    Check 'sleep leaves the TV alone' ((State).power -and (State).requests -eq $before)
    Check 'sleep still auto-pauses the game' (IsSuspended $target)
    Power $ResumeAutomatic
    Power $ResumeUser
    Start-Sleep -Seconds 2
    Check 'wake leaves the TV alone' ((State).requests -eq $before)
    Check 'wake still resumes the game' (-not (IsSuspended $target))
    StopApp
    Check 'the log explains why the TV was left alone' ((Get-Content $Log -Raw) -match 'PC sleep: leaving the TV alone')

    ''
    'A controller that comes on after a wake without a person (the controller is simulated):'
    $wakePad = "$Dir\wakepad.txt"
    $env:COUCHSWITCH_FAKE_PAD = $wakePad
    Control 'power=1'
    StartApp '1'
    Power $Suspend
    Power $ResumeAutomatic
    Start-Sleep -Seconds 2
    Check 'the TV stays off while no controller is on' (-not (State).power)
    Set-Content -Path $wakePad -Value '0000'
    Check 'a controller coming on turns the TV on and selects HDMI 3' (WaitUntil { (State).power -and (State).hdmi -eq 3 } 10)
    Check 'the log says why' ((Get-Content $Log -Raw) -match 'A controller came on after the wake')
    Power $Suspend
    Power $ResumeAutomatic
    Start-Sleep -Seconds 3
    Check 'a controller that was on all along does not count as a person' (-not (State).power)
    StopApp
    Remove-Item $wakePad -ErrorAction SilentlyContinue
    $env:COUCHSWITCH_FAKE_PAD = $null

    ''
    'Hiding the resting mouse pointer in Xbox Mode (the pointer is simulated):'
    function Pointer { try { if (Test-Path "$pointer.state") { Get-Content "$pointer.state" -Raw } else { '' } } catch { '' } }
    function GamepadCursor([int]$Active) {
        $k = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($gamepadCursorKey)
        $k.SetValue('MouseModeActive', $Active, [Microsoft.Win32.RegistryValueKind]::DWord)
        $k.Dispose()
    }
    SetValue HideIdleCursor 1
    SetValue CursorIdleTimeoutMs 600
    Set-Content -Path $pointer -Value '100 100'
    Remove-Item "$pointer.state" -ErrorAction SilentlyContinue
    StartApp '1'
    Check 'in Xbox Mode the resting pointer is hidden' (WaitUntil { (Pointer) -eq 'hidden' } 5)
    Set-Content -Path $pointer -Value '140 100'
    Check 'moving it brings it back' (WaitUntil { (Pointer) -eq 'shown' } 3)
    Check 'it is hidden again once it rests' (WaitUntil { (Pointer) -eq 'hidden' } 5)
    GamepadCursor 1
    Check 'Gamepad Cursor switched on: the pointer comes back' (WaitUntil { (Pointer) -eq 'shown' } 4)
    Start-Sleep -Seconds 2
    Check 'and stays, however long it rests' ((Pointer) -eq 'shown')
    GamepadCursor 0
    Check 'Gamepad Cursor switched off: the pointer is hidden again' (WaitUntil { (Pointer) -eq 'hidden' } 4)
    Check 'the log says why each time' ((Get-Content $Log -Raw) -match 'The pointer is left alone \(.*Gamepad Cursor on\)' -and (Get-Content $Log -Raw) -match 'The pointer is hidden while it rests \(.*Gamepad Cursor off\)')
    StopApp
    Check 'exiting the app leaves a visible pointer' ((Pointer) -eq 'shown')
    Remove-Item "$pointer.state" -ErrorAction SilentlyContinue
    StartApp '0'
    Start-Sleep -Seconds 3
    Check 'on the desktop the pointer is left alone' (-not (Test-Path "$pointer.state"))
    StopApp
    SetValue HideIdleCursor 0
    StartApp '1'
    Start-Sleep -Seconds 3
    Check 'with the setting off the pointer is left alone in Xbox Mode too' (-not (Test-Path "$pointer.state"))
    StopApp
    SetValue HideIdleCursor 1
    Check '--cursor-check' ((Run '--cursor-check') -eq 0 -and (Get-Content $Log -Raw) -match 'Pointer check: hiding switched on; Xbox Mode on; Gamepad Cursor off')

    ''
    'PC start (the app behaves as if the PC had just booted):'
    SetValue TvOnAtStartup 1
    Control 'power=0'
    $before = (State).requests
    StartApp '0' -AsIfJustBooted
    Start-Sleep -Seconds 14
    Check 'picture on the monitor: the TV is not turned on' (-not (State).power -and (State).requests -eq $before)
    StopApp
    StartApp '1' -AsIfJustBooted
    Start-Sleep -Seconds 4
    Check 'TV mode: waits for the screens to settle before acting' (-not (State).power)
    Check 'TV mode: then turns the TV on and selects HDMI 3' (WaitUntil { (State).power -and (State).hdmi -eq 3 } 20)
    StopApp

    ''
    'TV volume from the Game Bar widget (its button presses are simulated):'
    SetValue WidgetPause 1
    Control 'power=1&psk=testkey&volumeUnsupported=0'
    StartApp '1'
    function Press([string]$Button, [int]$Times = 1) {
        $ok = $true
        for ($i = 0; $i -lt $Times; $i++) {
            $ok = [TvTestWindow]::Signal("Global\CouchSwitch$Button") -and $ok
            Start-Sleep -Milliseconds 60
        }
        $ok
    }
    # What the app tells the widget: the last two lines of its state file, which is only
    # there when the widget is installed.
    $widgetDir = Get-ChildItem (Join-Path $env:LOCALAPPDATA 'Packages') -Filter '49ea3fb1-1591-434f-99ae-afec90b1a17c_*' -Directory -ErrorAction SilentlyContinue | Select-Object -First 1
    $stateFile = if ($widgetDir) { Join-Path $widgetDir.FullName 'LocalState\state.dat' } else { $null }
    function Told([string]$Pattern) {
        if (-not $stateFile) { return $true }
        WaitUntil { try { $l = @(Get-Content $stateFile -Encoding Unicode -ErrorAction Stop); $l.Count -ge 6 -and $l[4] -eq '1' -and $l[5] -match $Pattern } catch { $false } } 5
    }
    $volume = (State).volume
    Check 'the app listens for the volume buttons' (Press VolumeUp)
    Check 'volume up raises the TV volume by one' (WaitUntil { (State).volume -eq $volume + 1 } 5)
    Check 'the widget is told the new volume' (Told "^\d+ 0 0 $($volume + 1) 0$")
    Press VolumeDown 4 | Out-Null
    Check 'four presses of volume down lower it by four' (WaitUntil { (State).volume -eq $volume - 3 } 5)
    Check 'the widget is told the volume after the last press' (Told "^\d+ 0 0 $($volume - 3) 0$")
    Press Mute | Out-Null
    Check 'mute mutes the TV' (WaitUntil { (State).mute } 5)
    Check 'the widget is told that the TV is muted' (Told '^\d+ 1 0 -?\d+ 1$')
    Press Mute | Out-Null
    Check 'mute again unmutes it' (WaitUntil { -not (State).mute } 5)
    Control 'volumeUnsupported=1'
    $keys = @((State).ircc).Count
    Press VolumeUp | Out-Null
    Check 'a TV that refuses gets the remote-control key instead' (WaitUntil { @((State).ircc).Count -eq $keys + 1 -and @((State).ircc)[-1] -eq 'AAAAAQAAAAEAAAASAw==' } 5)
    Check 'the widget is told that the volume is not known' (Told '^\d+ 0 0 -1 -1$')
    Control 'power=0'
    Press VolumeUp | Out-Null
    Check 'a TV in standby: the widget is told that the TV is off' (Told '^\d+ 0 -3 -1 -1$')
    Control 'power=1'
    Control 'volumeUnsupported=0&psk=other'
    $volume = (State).volume
    Press VolumeUp 3 | Out-Null
    Check 'wrong key: the widget is told about the failure' (Told '^\d+ 0 403 -1 -1$')
    Start-Sleep -Seconds 1
    Check 'wrong key: nothing reaches the TV' ((State).volume -eq $volume -and @((State).ircc).Count -eq $keys + 2)
    Control 'psk=testkey'
    Press VolumeUp | Out-Null
    Check 'the volume buttons work again once the key is right' (WaitUntil { (State).volume -eq $volume + 1 } 5)
    StopApp
    Check 'after the app exits the volume buttons have nothing to signal' (-not (Press VolumeUp))
    SetValue WidgetPause 0

    ''
    'Select button and Steam menus (controller and foreground window are simulated):'
    SetValue SteamSelectKeys 1
    $pad = "$Dir\pad.txt"
    $env:COUCHSWITCH_FAKE_PAD = $pad
    function Hold([int]$Milliseconds, [string]$Buttons = '0020') {
        Set-Content -Path $pad -Value $Buttons
        Start-Sleep -Milliseconds $Milliseconds
        Set-Content -Path $pad -Value '0000'
        Start-Sleep -Milliseconds 200
    }
    function Sent([string]$Pattern) { [regex]::Matches((Get-Content $Log -Raw), $Pattern).Count }
    $short1 = 'would send Ctrl\+1 \(short'; $long1 = 'would send Ctrl\+1 \(long'; $long2 = 'would send Ctrl\+2 \(long'

    $env:COUCHSWITCH_FAKE_FOREGROUND = 'bigpicture'
    Set-Content -Path $pad -Value '0000'
    StartApp '0'
    Start-Sleep -Milliseconds 500
    $a = Sent $short1; $b = Sent $long2
    Hold 120
    Check 'Big Picture in front: a short press sends Ctrl+1' ((Sent $short1) -eq $a + 1 -and (Sent $long2) -eq $b)
    Hold 800
    Check 'Big Picture in front: a long press sends Ctrl+2, and nothing more on release' ((Sent $long2) -eq $b + 1 -and (Sent $short1) -eq $a + 1)
    $all = Sent 'would send Ctrl'
    Hold 800 '1020'
    Check 'Select held together with another button is left alone' ((Sent 'would send Ctrl') -eq $all)
    StopApp

    $env:COUCHSWITCH_FAKE_FOREGROUND = 'game'
    StartApp '0'
    Start-Sleep -Milliseconds 500
    $all = Sent 'would send Ctrl'; $c = Sent $long1
    Hold 120
    Check 'a game in front: a short press is left to the game' ((Sent 'would send Ctrl') -eq $all)
    Hold 800
    Check 'a game in front: a long press sends Ctrl+1' ((Sent $long1) -eq $c + 1 -and (Sent 'would send Ctrl') -eq $all + 1)
    StopApp

    $env:COUCHSWITCH_FAKE_FOREGROUND = 'gamebar'
    StartApp '0'
    Start-Sleep -Milliseconds 500
    $all = Sent 'would send Ctrl'
    Hold 120
    Hold 800
    Check 'Game Bar in front: nothing is sent' ((Sent 'would send Ctrl') -eq $all)
    StopApp

    SetValue SteamSelectKeys 0
    $env:COUCHSWITCH_FAKE_FOREGROUND = 'bigpicture'
    StartApp '0'
    Start-Sleep -Milliseconds 500
    Hold 120
    Hold 800
    Check 'switched off in Settings: nothing is sent' ((Sent 'would send Ctrl') -eq $all)
    StopApp
    $env:COUCHSWITCH_FAKE_PAD = $null
    $env:COUCHSWITCH_FAKE_FOREGROUND = $null

    ''
    'app log:'
    Get-Content $Log -Encoding UTF8 | ForEach-Object { "  $_" }
}
finally {
    StopApp
    $env:COUCHSWITCH_FAKE_TV_MODE = $null
    $env:COUCHSWITCH_TEST_BOOT = $null
    $env:COUCHSWITCH_FAKE_PAD = $null
    $env:COUCHSWITCH_FAKE_FOREGROUND = $null
    $env:COUCHSWITCH_FAKE_STREAM = $null
    $env:COUCHSWITCH_FAKE_POINTER = $null
    $env:COUCHSWITCH_GAMEPAD_CURSOR_KEY = $null
    [Microsoft.Win32.Registry]::CurrentUser.DeleteSubKeyTree('Software\CouchSwitchTvTest', $false)
    $env:COUCHSWITCH_DATA_DIR = $null
    if ($target -and -not $target.HasExited) { Stop-Process -Id $target.Id -Force }
    if ($mock -and -not $mock.HasExited) { try { Control 'stop=1' } catch { }; Start-Sleep -Milliseconds 300; if (-not $mock.HasExited) { Stop-Process -Id $mock.Id -Force } }
    Get-Process CouchSwitch -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $Executable } | Stop-Process -Force -ErrorAction SilentlyContinue

    # Put the settings and the startup registration back exactly as they were.
    $item = Get-Item $Key
    foreach ($name in $item.GetValueNames()) { if (-not $Backup.ContainsKey($name)) { Remove-ItemProperty -Path $Key -Name $name } }
    foreach ($name in $Backup.Keys) { Set-ItemProperty -Path $Key -Name $name -Value $Backup[$name].Value -Type $Backup[$name].Kind }
    if ($null -ne $RunBackup) { Set-ItemProperty -Path $RunKey -Name CouchSwitch -Value $RunBackup }
    else { Remove-ItemProperty -Path $RunKey -Name CouchSwitch -ErrorAction SilentlyContinue }
    Start-Sleep -Milliseconds 500
    Remove-Item -Recurse -Force $Dir -ErrorAction SilentlyContinue
}
''
if ($script:Failed) { "$($script:Failed) check(s) failed"; exit 1 } else { 'all checks passed' }
