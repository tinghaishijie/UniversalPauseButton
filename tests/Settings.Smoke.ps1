param(
    [string]$Executable = (Join-Path $PSScriptRoot '..\build\x64\Release\CouchSwitch.exe')
)

$ErrorActionPreference = 'Stop'
$Executable = (Resolve-Path $Executable).Path
if (Get-Process CouchSwitch -ErrorAction SilentlyContinue) {
    throw 'Exit CouchSwitch before running this interactive smoke test.'
}

Add-Type @'
using System;
using System.Text;
using System.Threading;
using System.Runtime.InteropServices;
public static class SettingsTestWindow {
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    public static extern IntPtr FindWindow(string cls, string title);
    [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr w, int id);
    [DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr w);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr w);
    [DllImport("user32.dll")]
    public static extern bool PostMessage(IntPtr w, uint m, IntPtr p, IntPtr l);
    [DllImport("user32.dll", SetLastError=true)]
    static extern IntPtr SendMessageTimeout(IntPtr w, uint m, IntPtr p, IntPtr l,
        uint flags, uint timeout, out IntPtr result);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    static extern IntPtr SendMessageTimeout(IntPtr w, uint m, IntPtr p, string text,
        uint flags, uint timeout, out IntPtr result);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    static extern IntPtr SendMessageTimeout(IntPtr w, uint m, IntPtr p, StringBuilder text,
        uint flags, uint timeout, out IntPtr result);
    [DllImport("user32.dll", SetLastError=true)]
    static extern bool RegisterHotKey(IntPtr w, int id, uint mods, uint key);
    [DllImport("user32.dll")] static extern bool UnregisterHotKey(IntPtr w, int id);
    static Thread hotkeyThread;
    static ManualResetEvent release;
    public static bool ReserveHotkey(uint mods, uint key) {
        bool registered = false;
        var ready = new ManualResetEvent(false);
        release = new ManualResetEvent(false);
        hotkeyThread = new Thread(() => {
            registered = RegisterHotKey(IntPtr.Zero, 900, mods, key);
            ready.Set();
            release.WaitOne();
            if (registered) UnregisterHotKey(IntPtr.Zero, 900);
        });
        hotkeyThread.Start();
        ready.WaitOne();
        ready.Dispose();
        return registered;
    }
    public static void ReleaseHotkey() {
        if (hotkeyThread == null) return;
        release.Set();
        hotkeyThread.Join();
        release.Dispose();
        hotkeyThread = null;
    }
    public static long Send(IntPtr w, uint m, long p, long l) {
        IntPtr result;
        if (w == IntPtr.Zero || SendMessageTimeout(w, m, (IntPtr)p, (IntPtr)l,
                2, 3000, out result) == IntPtr.Zero)
            throw new InvalidOperationException("Window missing or unresponsive");
        return result.ToInt64();
    }
    public static string Text(IntPtr w) {
        var text = new StringBuilder(512);
        IntPtr result;
        if (SendMessageTimeout(w, 13, (IntPtr)text.Capacity, text, 2, 3000, out result) == IntPtr.Zero)
            throw new InvalidOperationException("Cannot read control text");
        return text.ToString();
    }
    public static bool SetText(IntPtr w, string text) {
        IntPtr result;
        return SendMessageTimeout(w, 12, IntPtr.Zero, text, 2, 3000, out result) != IntPtr.Zero
            && result != IntPtr.Zero;
    }
}
'@

$configPath = 'Software\CouchSwitch'
$runPath = 'Software\Microsoft\Windows\CurrentVersion\Run'
# The Xbox button setting writes a user environment variable. Send it to a throwaway key
# so the real environment (and the real Steam) is not affected by the test.
$envPath = 'Software\CouchSwitchTest\Environment'
$env:COUCHSWITCH_ENV_KEY = $envPath
[Microsoft.Win32.Registry]::CurrentUser.DeleteSubKeyTree('Software\CouchSwitchTest', $false)
# Bluetooth controller wake changes Windows itself, with administrator rights. This file
# stands in for all of that, so the test neither asks for those rights nor touches Windows.
# The restart prompt setting stores an answer where Windows keeps them. Use a throwaway key.
$dialogPath = 'Software\CouchSwitchTest\SystemDialogResults'
$env:COUCHSWITCH_XBOX_DIALOG_KEY = $dialogPath
$btWake = Join-Path ([IO.Path]::GetTempPath()) ("UPBSettingsTest-btwake-" + [Guid]::NewGuid().ToString('N') + '.txt')
$env:COUCHSWITCH_FAKE_BT_WAKE = $btWake
# Hiding the mouse pointer would act on the real pointer if this ran in Xbox Mode. This
# file stands in for the pointer, and Gamepad Cursor is read from the throwaway key.
$pointer = Join-Path ([IO.Path]::GetTempPath()) ("UPBSettingsTest-pointer-" + [Guid]::NewGuid().ToString('N') + '.txt')
$env:COUCHSWITCH_FAKE_POINTER = $pointer
$env:COUCHSWITCH_GAMEPAD_CURSOR_KEY = 'Software\CouchSwitchTest\GameInput'
$configKey = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey($configPath)
$hadConfigKey = $null -ne $configKey
$backup = @{}
if ($configKey) {
    foreach ($name in $configKey.GetValueNames()) {
        $backup[$name] = @($configKey.GetValue($name), $configKey.GetValueKind($name))
    }
    $configKey.Dispose()
}
$runKey = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey($runPath)
$runBackup = $null
if ($runKey) {
    if ($runKey.GetValueNames() -contains 'CouchSwitch') {
        $runBackup = @($runKey.GetValue('CouchSwitch'), $runKey.GetValueKind('CouchSwitch'))
    }
    $runKey.Dispose()
}
# The Autostart setting also switches the app on in Xbox Mode's own startup list.
$xboxRunPath = 'Software\Microsoft\Windows\CurrentVersion\GamingConfiguration\Startup\Run'
$xboxRunKey = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey($xboxRunPath)
$hadXboxRunKey = $null -ne $xboxRunKey
$xboxRunBackup = $null
if ($xboxRunKey) {
    if ($xboxRunKey.GetValueNames() -contains 'CouchSwitch') {
        $xboxRunBackup = @($xboxRunKey.GetValue('CouchSwitch'), $xboxRunKey.GetValueKind('CouchSwitch'))
    }
    $xboxRunKey.Dispose()
}
$app = $null
$target = $null
$targetPath = Join-Path ([IO.Path]::GetTempPath()) ("UPBSettingsTest-" + [Guid]::NewGuid().ToString('N') + '.exe')
$dialog = [IntPtr]::Zero

function Assert($Condition, [string]$Message) {
    if (-not $Condition) { throw $Message }
}
function Wait-Window([string]$Title) {
    for ($i = 0; $i -lt 60; $i++) {
        $w = [SettingsTestWindow]::FindWindow('#32770', $Title)
        if ($w -ne [IntPtr]::Zero -and [SettingsTestWindow]::IsWindowVisible($w) -and
            ($Title -ne 'CouchSwitch Settings' -or
                [SettingsTestWindow]::GetDlgItem($w, 227) -ne [IntPtr]::Zero)) { return $w }
        Start-Sleep -Milliseconds 100
    }
    throw "Window not ready: $Title (handle=$w, visible=$([SettingsTestWindow]::IsWindowVisible($w)), OK=$([SettingsTestWindow]::GetDlgItem($w, 1)))"
}
function Control([int]$Id) { [SettingsTestWindow]::GetDlgItem($script:dialog, $Id) }
function Set-Check([int]$Id, [bool]$Checked) {
    [void][SettingsTestWindow]::Send((Control $Id), 241, [int]$Checked, 0)
    [void][SettingsTestWindow]::Send($script:dialog, 273, $Id, 0)
}
function Set-Text([int]$Id, [string]$Text) {
    Assert ([SettingsTestWindow]::SetText((Control $Id), $Text)) "Set text failed: $Id"
}
function Command([int]$Id) {
    [void][SettingsTestWindow]::PostMessage($script:dialog, 273, [IntPtr]$Id, [IntPtr]::Zero)
}
function Apply {
    Command 226
    for ($i = 0; $i -lt 60; $i++) {
        if ([SettingsTestWindow]::Text((Control 227)) -eq 'Saved. All changes are active.') { return }
        Start-Sleep -Milliseconds 100
    }
    throw 'Settings were not applied'
}
function Reject {
    Command 226
    $errorWindow = Wait-Window 'CouchSwitch - Settings'
    Dismiss-Message $errorWindow
}
function Dismiss-Message([IntPtr]$Window) {
    [void][SettingsTestWindow]::PostMessage($Window, 16, [IntPtr]::Zero, [IntPtr]::Zero)
    for ($i = 0; $i -lt 60; $i++) {
        if (-not [SettingsTestWindow]::IsWindowVisible($Window)) { return }
        Start-Sleep -Milliseconds 100
    }
    throw 'Message box did not close'
}
function Read-Config {
    Get-ItemProperty 'HKCU:\Software\CouchSwitch'
}
function Read-Mapping {
    $key = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey($envPath)
    if (-not $key) { return $null }
    $value = $key.GetValue('SDL_GAMECONTROLLERCONFIG')
    $key.Dispose()
    return $value
}
function Read-RestartAnswer([string]$Suffix = '') {
    $key = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey($dialogPath)
    if (-not $key) { return $null }
    $value = $key.GetValue('EnterGamingPostureConfirmation' + $Suffix)
    $key.Dispose()
    return $value
}
function Read-XboxStartup {
    $key = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey($xboxRunPath)
    if (-not $key) { return $null }
    $value = $key.GetValue('CouchSwitch')
    $key.Dispose()
    return $value
}
function Close-App {
    if ($script:app -and -not $script:app.HasExited) {
        $main = [SettingsTestWindow]::FindWindow('CouchSwitch_WndClass', 'CouchSwitch_Systray_Window')
        [void][SettingsTestWindow]::PostMessage($main, 16, [IntPtr]::Zero, [IntPtr]::Zero)
        Assert ($script:app.WaitForExit(5000)) 'App did not exit gracefully'
    }
}
function Assert-TargetPaused([bool]$Paused) {
    for ($i = 0; $i -lt 30; $i++) {
        $script:target.Refresh()
        $suspended = @($script:target.Threads | Where-Object {
            $_.ThreadState -eq 'Wait' -and $_.WaitReason -eq 'Suspended'
        }).Count -gt 0
        if ($suspended -eq $Paused) { return }
        Start-Sleep -Milliseconds 100
    }
    throw "Test target paused state did not become $Paused"
}

try {
    $compiler = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
    if (-not (Test-Path $compiler)) {
        $compiler = Join-Path $env:WINDIR 'Microsoft.NET\Framework\v4.0.30319\csc.exe'
    }
    & $compiler /nologo /target:winexe "/out:$targetPath" (Join-Path $PSScriptRoot 'PauseTarget.cs')
    Assert ($LASTEXITCODE -eq 0) 'Could not build isolated pause test target'
    $target = Start-Process $targetPath -PassThru

    # Use known settings, and restore the exact original values in finally.
    $key = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($configPath)
    foreach ($name in $key.GetValueNames()) { $key.DeleteValue($name) }
    $key.Dispose()
    $app = Start-Process $Executable -ArgumentList '--settings' -PassThru
    $dialog = Wait-Window 'CouchSwitch Settings'
    Assert ([SettingsTestWindow]::Send((Control 215), 326, 0, 0) -eq 254) 'Not all virtual keys are available'
    Assert ([SettingsTestWindow]::Send((Control 210), 240, 0, 0) -eq 1) 'Sleep pause default missing'
    Assert ([SettingsTestWindow]::Send((Control 234), 240, 0, 0) -eq 1) 'Pointer hiding default missing'

    Set-Check 211 $true
    Set-Check 212 $false
    Set-Check 213 $false
    Set-Check 214 $true
    Set-Check 210 $false
    Set-Check 216 $true
    Set-Check 217 $false
    Set-Check 218 $true
    Set-Check 219 $true
    [void][SettingsTestWindow]::Send((Control 215), 334, 0x79 - 1, 0)
    Set-Text 220 'CouchSwitch.exe'
    Apply
    $expected = @{
        Debug=1; TrayIcon=0; PauseOnSleep=0; WidgetPause=0; Autostart=1; SteamSelectKeys=0
        SteamHideXboxButton=0; BtControllerWake=0; XboxModeSkipRestartPrompt=0
        HideIdleCursor=1; CursorIdleTimeoutMs=2000; HideCursorOnlyInXboxMode=1
        PauseKey=0x79; PauseKeyModifiers=11; ProcessNameToPause='CouchSwitch.exe'
    }
    $saved = Read-Config
    foreach ($name in $expected.Keys) {
        Assert ($saved.$name -eq $expected[$name]) "Round-trip mismatch: $name (actual=$($saved.$name), expected=$($expected[$name]))"
    }
    $startup = Get-ItemPropertyValue 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run' CouchSwitch
    Assert ($startup -eq "`"$Executable`" --background") 'Startup command not registered correctly'
    Assert ((Read-XboxStartup) -eq 1) 'App was not switched on in the Xbox Mode startup list'
    $registered = [SettingsTestWindow]::ReserveHotkey(11, 0x79)
    [SettingsTestWindow]::ReleaseHotkey()
    Assert (-not $registered) 'New hotkey was not registered live'
    $widgetOpen = $false
    try {
        $event = [Threading.EventWaitHandle]::OpenExisting('Global\CouchSwitchPause')
        $event.Dispose()
        $widgetOpen = $true
    } catch [Threading.WaitHandleCannotBeOpenedException] {}
    Assert (-not $widgetOpen) 'Widget event still exists after disabling it'
    Write-Output 'PASS: all 12 settings, live hotkey, widget disable, startup registration'

    $main = [SettingsTestWindow]::FindWindow('CouchSwitch_WndClass', 'CouchSwitch_Systray_Window')
    [void][SettingsTestWindow]::PostMessage($main, 786, [IntPtr]2, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 200
    [void][SettingsTestWindow]::Send($dialog, 0, 0, 0)
    Write-Output 'PASS: shortcut cannot suspend its own settings process'

    $reserved = [SettingsTestWindow]::ReserveHotkey(6, 0x78)
    Assert $reserved 'Unable to reserve conflict-test shortcut'
    Set-Check 217 $true
    Set-Check 218 $false
    Set-Check 219 $false
    [void][SettingsTestWindow]::Send((Control 215), 334, 0x78 - 1, 0)
    Reject
    Assert ((Read-Config).PauseKey -eq 0x79) 'Conflicting shortcut was saved'
    [SettingsTestWindow]::ReleaseHotkey()
    Write-Output 'PASS: hotkey conflict rollback'

    Assert ([SettingsTestWindow]::Send((Control 230), 240, 0, 0) -eq 0) 'Xbox button setting should start off'
    Set-Check 230 $true
    Apply
    $mapping = Read-Mapping
    Assert ($mapping -and $mapping.StartsWith('xinput,*,') -and $mapping -notmatch 'guide') 'Xbox button mapping was not written'
    Assert ((Read-Config).SteamHideXboxButton -eq 1) 'Xbox button setting was not saved'
    Set-Check 230 $false
    Apply
    Assert ($null -eq (Read-Mapping)) 'Xbox button mapping was not removed'
    $key = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($envPath)
    $key.SetValue('SDL_GAMECONTROLLERCONFIG', 'foreign,Test Pad,a:b0,')
    $key.Dispose()
    Set-Check 230 $true
    Reject
    Assert ((Read-Mapping) -eq 'foreign,Test Pad,a:b0,') 'Mappings of another program were changed'
    Assert ((Read-Config).SteamHideXboxButton -eq 0) 'Refused Xbox button setting was saved'
    Set-Check 230 $false
    Apply
    Assert ((Read-Mapping) -eq 'foreign,Test Pad,a:b0,') 'Turning the setting off touched the mappings of another program'
    [Microsoft.Win32.Registry]::CurrentUser.DeleteSubKeyTree('Software\CouchSwitchTest', $false)
    Write-Output 'PASS: Xbox button mapping written, removed, and mappings of another program left alone'

    Assert ([SettingsTestWindow]::Send((Control 233), 240, 0, 0) -eq 0) 'Restart prompt setting should start off'
    $key = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($dialogPath)
    $key.SetValue('EnterGamingPostureConfirmation', 1, [Microsoft.Win32.RegistryValueKind]::DWord)
    $key.Dispose()
    Apply
    Assert ((Read-RestartAnswer) -eq 1) 'Leaving the setting off removed an answer that is not ours'
    Set-Check 233 $true
    Apply
    Assert ((Read-RestartAnswer) -eq 2) 'The answer "enter without restarting" was not stored'
    Assert ((Read-RestartAnswer '_Config') -eq 2) 'Desktop startup entry prompt was missed'
    Assert ((Read-RestartAnswer '_NoReboot') -eq 2) 'No-reboot entry prompt was missed'
    Assert ((Read-Config).XboxModeSkipRestartPrompt -eq 1) 'Restart prompt setting was not saved'
    Set-Check 233 $false
    Apply
    Assert ($null -eq (Read-RestartAnswer)) 'The stored answer was not removed'
    Assert ($null -eq (Read-RestartAnswer '_Config')) 'Desktop startup answer stayed on'
    Assert ($null -eq (Read-RestartAnswer '_NoReboot')) 'No-reboot answer stayed on'
    Assert ((Read-Config).XboxModeSkipRestartPrompt -eq 0) 'Restart prompt setting stayed on'
    Write-Output 'PASS: restart prompt answer stored, removed, and another answer left alone'

    Set-Check 234 $false
    Apply
    Assert ((Read-Config).HideIdleCursor -eq 0) 'Pointer hiding was not switched off'
    Set-Check 234 $true
    Apply
    Assert ((Read-Config).HideIdleCursor -eq 1) 'Pointer hiding was not switched back on'
    Write-Output 'PASS: pointer hiding setting saved both ways'

    Assert ([SettingsTestWindow]::Send((Control 231), 240, 0, 0) -eq 0) 'Bluetooth controller wake should start off'
    Assert ([SettingsTestWindow]::Text((Control 232)) -eq '') 'Bluetooth status should be empty while the setting is off'
    Set-Check 231 $true
    Apply
    Assert ((Get-Content $btWake -Raw) -eq 'on') 'Bluetooth controller wake was not turned on'
    Assert ((Read-Config).BtControllerWake -eq 1) 'Bluetooth controller wake setting was not saved'
    Assert ([SettingsTestWindow]::Text((Control 232)) -like 'Ready:*') 'Bluetooth controller wake state is not shown'
    Set-Check 231 $false
    Apply
    Assert ((Get-Content $btWake -Raw) -eq 'off') 'Bluetooth controller wake was not turned off'
    Assert ((Read-Config).BtControllerWake -eq 0) 'Bluetooth controller wake setting stayed on'
    Assert ([SettingsTestWindow]::Text((Control 232)) -eq '') 'Bluetooth status should be empty again'
    Write-Output 'PASS: Bluetooth controller wake turned on and off (the Windows side is simulated)'

    Set-Check 211 $false
    Set-Check 214 $false
    Set-Check 213 $true
    Set-Text 220 ''
    Apply
    $event = [Threading.EventWaitHandle]::OpenExisting('Global\CouchSwitchPause')
    $event.Dispose()
    $key = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey($runPath)
    Assert ($null -eq $key.GetValue('CouchSwitch')) 'Startup was not disabled'
    $key.Dispose()
    Assert ($null -eq (Read-XboxStartup)) 'App was not taken out of the Xbox Mode startup list'
    Assert ((Read-Config).ProcessNameToPause -eq '') 'Empty target was not saved'
    Set-Check 213 $false
    Apply
    Set-Text 220 'unsaved.exe'
    Command 2
    Start-Sleep -Milliseconds 200
    Assert ((Read-Config).ProcessNameToPause -eq '') 'Cancel saved changes'
    $second = Start-Process $Executable -PassThru
    Assert ($second.WaitForExit(5000)) 'Second instance did not exit'
    $dialog = Wait-Window 'CouchSwitch Settings'
    Assert ([SettingsTestWindow]::Text((Control 220)) -eq '') 'Reopened settings contain cancelled edits'
    Assert (@(Get-Process CouchSwitch).Count -eq 1) 'More than one app instance exists'
    Write-Output 'PASS: cancel, startup removal, widget re-enable, hidden-tray single-instance access'

    # Switched off in Xbox Mode's own list while Autostart stays on: starting the app must
    # leave that alone, and turning Autostart off must still take the entry out.
    Set-Check 211 $true
    Apply
    Assert ((Read-XboxStartup) -eq 1) 'Turning Autostart on did not switch the app on in the Xbox Mode startup list'
    $key = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($xboxRunPath)
    $key.SetValue('CouchSwitch', 0, [Microsoft.Win32.RegistryValueKind]::DWord)
    $key.Dispose()
    # An answer that Windows already holds shows the restart prompt setting as on.
    $key = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($dialogPath)
    $key.SetValue('EnterGamingPostureConfirmation', 2, [Microsoft.Win32.RegistryValueKind]::DWord)
    $key.Dispose()

    Close-App
    $app = Start-Process $Executable -ArgumentList '--settings' -PassThru
    $dialog = Wait-Window 'CouchSwitch Settings'
    Assert ([SettingsTestWindow]::Send((Control 233), 240, 0, 0) -eq 1) 'An answer stored in Windows did not show the restart prompt setting as on'
    Assert ((Read-RestartAnswer '_Config') -eq 2 -and (Read-RestartAnswer '_NoReboot') -eq 2) 'Legacy answer was not upgraded'
    Assert ((Read-XboxStartup) -eq 0) 'Starting the app undid a switch-off made in the Xbox Mode startup list'
    Set-Check 211 $false
    Assert ([SettingsTestWindow]::Send((Control 210), 240, 0, 0) -eq 0) 'Auto-pause did not survive restart'
    Set-Check 212 $true
    Set-Check 210 $true
    Set-Check 213 $true
    Apply
    Command 1
    Start-Sleep -Milliseconds 200
    Assert ([SettingsTestWindow]::FindWindow('#32770', 'CouchSwitch Settings') -eq [IntPtr]::Zero) 'Save & close did not close'
    $main = [SettingsTestWindow]::FindWindow('CouchSwitch_WndClass', 'CouchSwitch_Systray_Window')
    [void][SettingsTestWindow]::PostMessage($main, 1025, [IntPtr]::Zero, [IntPtr]514)
    $dialog = Wait-Window 'CouchSwitch Settings'
    Assert ($null -eq (Read-XboxStartup)) 'Turning Autostart off left the app in the Xbox Mode startup list'
    Write-Output 'PASS: persistence after restart, feature re-enable, save & close, tray settings entry, Xbox Mode startup list'

    Set-Text 220 ([IO.Path]::GetFileName($targetPath))
    Apply
    [void][SettingsTestWindow]::Send($main, 536, 4, 0)
    Assert-TargetPaused $true
    [void][SettingsTestWindow]::Send($main, 536, 18, 0)
    Assert-TargetPaused $false
    Set-Check 210 $false
    Apply
    [void][SettingsTestWindow]::Send($main, 536, 4, 0)
    Assert-TargetPaused $false
    $event = [Threading.EventWaitHandle]::OpenExisting('Global\CouchSwitchPause')
    [void]$event.Set()
    Assert-TargetPaused $true
    Set-Check 210 $true
    Apply
    [void][SettingsTestWindow]::Send($main, 536, 4, 0)
    [void][SettingsTestWindow]::Send($main, 536, 18, 0)
    Assert-TargetPaused $true
    [void]$event.Set()
    Assert-TargetPaused $false
    $event.Dispose()
    [void][SettingsTestWindow]::Send($main, 536, 4, 0)
    Assert-TargetPaused $true
    Set-Check 210 $false
    Set-Check 213 $false
    Apply
    Assert-TargetPaused $false
    Write-Output 'PASS: sleep/wake auto-pause, disabled auto-pause, manual-pause ownership, disabling while auto-paused'

    Set-Check 213 $true
    Apply
    $event = [Threading.EventWaitHandle]::OpenExisting('Global\CouchSwitchPause')
    [void]$event.Set()
    Assert-TargetPaused $true
    $event.Dispose()
    Close-App
    Assert-TargetPaused $false
    Write-Output 'PASS: exit resumes the paused test process'

    Assert ([SettingsTestWindow]::ReserveHotkey(6, 0x78)) 'Unable to reserve startup-conflict shortcut'
    $app = Start-Process $Executable -ArgumentList '--background' -PassThru
    $warning = Wait-Window 'CouchSwitch Error'
    Dismiss-Message $warning
    $dialog = Wait-Window 'CouchSwitch Settings'
    [SettingsTestWindow]::ReleaseHotkey()
    Apply
    $registered = [SettingsTestWindow]::ReserveHotkey(6, 0x78)
    [SettingsTestWindow]::ReleaseHotkey()
    Assert (-not $registered) 'Unavailable startup hotkey was not recovered'
    Close-App
    Write-Output 'PASS: startup hotkey conflict opens settings and can be repaired'
}
finally {
    [SettingsTestWindow]::ReleaseHotkey()
    [Microsoft.Win32.Registry]::CurrentUser.DeleteSubKeyTree('Software\CouchSwitchTest', $false)
    Remove-Item Env:COUCHSWITCH_ENV_KEY -ErrorAction SilentlyContinue
    Remove-Item Env:COUCHSWITCH_FAKE_BT_WAKE -ErrorAction SilentlyContinue
    Remove-Item Env:COUCHSWITCH_XBOX_DIALOG_KEY -ErrorAction SilentlyContinue
    Remove-Item Env:COUCHSWITCH_FAKE_POINTER -ErrorAction SilentlyContinue
    Remove-Item Env:COUCHSWITCH_GAMEPAD_CURSOR_KEY -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $pointer, "$pointer.state" -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $btWake -ErrorAction SilentlyContinue
    if ($app -and -not $app.HasExited) {
        try { Close-App } catch {
            Stop-Process -Id $app.Id -Force
            Write-Warning "Test app required forced cleanup: $_"
        }
        if ($target -and -not $target.HasExited) {
            Stop-Process -Id $target.Id -Force
            $target.WaitForExit()
        }
        if (Test-Path -LiteralPath $targetPath) { Remove-Item -LiteralPath $targetPath }
    }
    $key = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($configPath)
    foreach ($name in $key.GetValueNames()) { $key.DeleteValue($name) }
    foreach ($name in $backup.Keys) { $key.SetValue($name, $backup[$name][0], $backup[$name][1]) }
    $key.Dispose()
    if (-not $hadConfigKey) { [Microsoft.Win32.Registry]::CurrentUser.DeleteSubKey($configPath, $false) }
    $key = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($runPath)
    if ($runBackup) { $key.SetValue('CouchSwitch', $runBackup[0], $runBackup[1]) }
    else { $key.DeleteValue('CouchSwitch', $false) }
    $key.Dispose()
    if ($xboxRunBackup) {
        $key = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($xboxRunPath)
        $key.SetValue('CouchSwitch', $xboxRunBackup[0], $xboxRunBackup[1])
        $key.Dispose()
    } elseif ($hadXboxRunKey) {
        $key = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($xboxRunPath)
        $key.DeleteValue('CouchSwitch', $false)
        $key.Dispose()
    } else {
        [Microsoft.Win32.Registry]::CurrentUser.DeleteSubKey($xboxRunPath, $false)
    }
}
