# CouchSwitch

<img src="CouchSwitch.png" width="128" height="128" alt="CouchSwitch">

A small Windows tray app for a PC that is both a desk machine and a console on the TV.

Build the native app from a VS 2022 developer prompt with `msbuild CouchSwitch.vcxproj /p:Configuration=Release /p:Platform=x64`. The executable and symbols go to `build\x64\Release`. Building does not replace the running installation. See [Game Bar widget](GameBarWidget/README.md) for the separate UWP package.

- **Switch screens** in one step: desk monitor ↔ TV, entering or leaving Xbox Mode and turning the TV on or off along with it.
- **The TV follows the PC**: off when the PC sleeps, on and set to the right input when it wakes or starts.
- **Pause any game**, even during "un-pausable" cutscenes, with **Ctrl+Shift+P**, and automatically while the PC sleeps.
- **Stream games** on the TV output or an optional dedicated tablet display. Pause and resume within the same profile.
- **Steam's menus on the Select button**, so the Xbox button can stay with Game Bar.
- **Steam's Big Picture as the home of Xbox Mode**, in place of the Xbox app.
- **No stray mouse pointer** on the TV: it is hidden in Xbox Mode while nobody moves it.
- **Frame generation from the controller**: Lossless Scaling on and off for the game in front, without a keyboard.
- A **Game Bar widget** to pause, to switch screens, to set the TV volume and to switch frame generation with a controller.

CouchSwitch grew out of [Universal Pause Button](https://github.com/ryanries/UniversalPauseButton) by Ryan Ries. Its pause feature, which suspends the foreground window's process (or a named process) with `NtSuspendProcess` and resumes it later, is still at the core.

**Upgrading from Epic sync in CouchSwitch?** Install [SteamShelf](SteamShelf/README.md) and migrate your shortcuts before replacing the old executable. The new CouchSwitch no longer handles Epic launches. The Game Bar widget's **Sync game library** button now sends an incremental refresh to SteamShelf.

## Usage

1. Run `CouchSwitch.exe`. It lives in the system tray (couch icon).
2. Focus your game and press **Ctrl+Shift+P** to freeze it; press again to un-freeze.
3. Left-click the tray icon to open **Settings**. Right-click for **Settings / Exit**.

Other ways to toggle pause: a custom hotkey, automatically on sleep/wake, or via the Xbox Game Bar widget. The app can also switch the picture between your monitor and a TV — see [TV and display switching](#tv-and-display-switching).

> ⚠️ Best for **single-player** games. Pausing a multiplayer game will get you kicked. Since suspending a process is something only debuggers normally do, results vary by app — test before relying on it.

## Settings

The Settings window edits **all 11 options** listed below, including automatic pause on sleep/wake, Windows startup, the shortcut (key plus Ctrl/Shift/Alt/Win), target process, Game Bar integration, tray icon, and debug console. **Apply** saves immediately; **Save & close** also closes the window; **Cancel** discards edits made since the last save. No restart is required, except for Bluetooth controller wake (see below). An unavailable hotkey is reported without applying the changes.

Run `CouchSwitch.exe --settings` to open Settings directly. Running the executable again while it is already running also opens its existing Settings window, even with the tray icon disabled. Normal startup remains in the background.

Windows startup uses the current user's Run key (no administrator rights needed). Xbox Mode (the full screen experience) starts such an entry at sign-in only if it is switched on in its own startup list, and otherwise waits until you leave for the desktop, so this option switches CouchSwitch on in that list as well (and takes it out again when turned off). If you later switch CouchSwitch off in Xbox Mode's list yourself, that is left alone until you turn this option off and on again.

To run the interactive settings smoke test, first exit the app, then run `powershell -NoProfile -File .\tests\Settings.Smoke.ps1`. It exercises saving all options, validation, live hotkey/widget/startup changes, cancel, persistence, and reopening without a tray icon. A temporary isolated test process (built with Windows' .NET Framework compiler) checks simulated sleep/wake and manual pause/resume without suspending your apps or putting the PC to sleep. The test restores the original app settings and startup registration afterward.

### Registry settings

All values live under `HKCU\Software\CouchSwitch`. Out-of-range values fall back to the default.

| Setting | Type | Default | Range / values | Description |
| --- | --- | --- | --- | --- |
| `Debug` | DWORD | `0` | 0–1 | Spawn a console showing internal debug messages. |
| `TrayIcon` | DWORD | `1` | 0–1 | Show the tray icon. `0` runs fully invisibly (for shells with no tray). |
| `PauseKey` | DWORD | `0x50` | 0x1–0xFE | [Virtual-key code](https://learn.microsoft.com/en-us/windows/win32/inputdev/virtual-key-codes) of the hotkey (default = `P`). |
| `PauseKeyModifiers` | DWORD | `0x6` | 0–0xF | Modifier bitmask: ALT=1, CTRL=2, SHIFT=4, WIN=8 (combine as needed). Default = CTRL+SHIFT. |
| `ProcessNameToPause` | String | `""` | — | Always pause this process by name (e.g. `game.exe`), ignoring the foreground window. First match only. |
| `PauseOnSleep` | DWORD | `1` | 0–1 | Auto-pause when the PC sleeps and auto-resume on wake. |
| `WidgetPause` | DWORD | `1` | 0–1 | Create the shared event (`Global\CouchSwitchPause`) the Game Bar widget uses. |
| `Autostart` | DWORD | `0` | 0–1 | Register in the per-user Run key, and in Xbox Mode's startup list, to launch at sign-in. |
| `SteamSelectKeys` | DWORD | `0` | 0–1 | The controller's Select button opens Steam's Big Picture menus (see below). |
| `SteamHideXboxButton` | DWORD | `0` | 0–1 | Steam does not see the Xbox button, so it only opens Game Bar (see below). |
| `BtControllerWake` | DWORD | `0` | 0–1 | A controller paired over Bluetooth may wake the PC from sleep (see below). |
| `XboxModeSkipRestartPrompt` | DWORD | `0` | 0–1 | Windows enters Xbox Mode without asking to restart first (see below). |
| `HideIdleCursor` | DWORD | `1` | 0–1 | Hide the mouse pointer in Xbox Mode while nobody moves it (see below). |
| `CursorIdleTimeoutMs` | DWORD | `2000` | 200–60000 | How long the pointer rests before it is hidden, in milliseconds. |
| `HideCursorOnlyInXboxMode` | DWORD | `1` | 0–1 | `0` hides the resting pointer on the desktop as well, for Windows versions without Xbox Mode. |
| `LsTargetFollowsScreen` | DWORD | `0` | 0–1 | Lossless Scaling's target frame rate follows the screen in use (see below). |
| `LsTargetOnTv` | DWORD | `60` | 10–1000 | That rate, in frames per second, while the picture is on the TV. |
| `LsTargetOnMonitor` | DWORD | `144` | 10–1000 | The rate while the picture is on the monitor. |
| `TvStreamOnTv` | DWORD | `1` | 0/1 | Route regular streams to the physical TV and keep it selected on exit. |
| `TabletWidth` / `TabletHeight` / `TabletHz` / `TabletHdr` | DWORD | 3040 / 1904 / 165 / 1 | Display modes supported by the driver | Used only by the tablet hooks. |
| `LsTargetOnTablet` / `LsHdrOnTablet` | DWORD | 165 / 1 | 10–1000 / 0–1 | Tablet Lossless Scaling targets. |

![Registry](https://github.com/ryanries/UniversalPauseButton/blob/master/registry.png)

Notes: if `ProcessNameToPause` is set, that named process is paused (never `svchost.exe`, `lsass.exe`, etc.). On sleep, if it's unset, the last foreground process is paused; a process you paused manually is left untouched. The Xbox Game Bar overlay is excluded from foreground tracking. Automatic sleep pause skips the Steam client, WebHelper, Steam service and both overlay executables, even when named explicitly. Manual pause is unchanged.

## Xbox full-screen experience / Game Bar widget

The keyboard hotkey keeps working in the Xbox full-screen experience (FSE) because it's a system-level global hotkey. If you play with a controller, use the **Game Bar widget** in the [`GameBarWidget`](GameBarWidget) folder: it adds a Pause/Resume button to the Xbox Game Bar that you can focus and press A on (Game Bar stays controller-navigable in FSE). It signals the main app through the shared event, so the main app must be running. See [`GameBarWidget/README.md`](GameBarWidget/README.md) to build and sideload it.


## TV and display switching

For a PC that is used both at a desk and as a console on the TV. Windows has no API for HDMI-CEC, so the TV is controlled over the network instead; this needs a **Sony BRAVIA** TV with IP control. Everything here is off until you set it up under **Settings → TV and display...** (also in the tray menu).

**Switching screens.** One action moves the picture between the desk monitor and the TV:

| Direction | What happens |
| --- | --- |
| To the TV | TV on and set to the PC's HDMI input → Windows shows on the TV only → enter Xbox Mode |
| To the monitor | Leave Xbox Mode → Windows shows on the monitor only → TV off |

Trigger it from the Game Bar widget's display switch button (so it works with a controller), from the tray menu, or with `CouchSwitch.exe --switch-display`. Xbox Mode is entered and left with Win+F11, the shortcut Windows provides for it. The display settings Windows remembers for each screen (resolution, refresh rate, HDR) are restored.

**The TV follows the PC.** With the TV configured, it turns off when the PC sleeps, and turns on and selects the PC's input when the PC wakes or starts. By default this only happens in **Xbox Mode with the TV as the only display**, so sleeping the PC at your desk never touches a TV someone else is watching. Even then the TV is only turned off, on sleep or shutdown, when it is on and showing this PC's HDMI input: a TV that is showing another input or one of its own apps is left on. Whether the TV takes part is decided when the PC goes to sleep and remembered for the wake-up. Windows leaves an app only a moment between the sleep notice and the sleep itself, so CouchSwitch listens for that notice in two ways (a window message and the power manager's own callback) and acts on whichever comes first; after the wake, the log has a line saying when the notice came and how long the TV took, and `--sleep-check` shows the same without sleeping. Automatic pause on sleep is separate and works in both situations. "Starts" means that the app is started within five minutes of the user signing in. On wake the TV is turned on only once a person is at the PC (keyboard, mouse or power button); a wake by the network or a timer, such as Wake-on-LAN for a stream, leaves it off. Windows does not count a controller as a person, so CouchSwitch also watches for a controller that comes on within two minutes of such a wake, and then turns the TV on as well.

**Setup on the TV:** Settings → Network → Home network → IP control → Authentication: *Normal and Pre-Shared Key*, and set a key; also turn on *Remote start*, or the TV cannot be woken from standby. Then in **TV and display...** use **Find**, enter the key, the HDMI input the PC is on, and **Test connection**. The key is stored encrypted for your Windows account (DPAPI).

**Game streaming (Sunshine / Apollo).** Set the global preparation commands to "<path>\CouchSwitch.exe" --stream-start and "<path>\CouchSwitch.exe" --stream-end. Run both without elevation. Keep the host capture output on automatic and disable any host display, resolution, refresh and HDR overrides.

Leave the Desktop launch command empty and keep CouchSwitch running. The first entry, **Desktop · 电视模式**, uses the global hooks above. If the TV is already active, its resolution, refresh rate and HDR remain unchanged. Otherwise CouchSwitch selects the TV and leaves it selected. Other applications using the global commands retain that behavior.

For **Desktop · 平板模式**, enable `exclude-global-prep-cmd` and set the per-app preparation commands to `--stream-tablet-start` and `--stream-tablet-end` on the same executable. Keep the launch command empty. The tablet entry requires the Zako driver and a connected TV for the return path. It defaults to 3040 × 1904, 165 Hz and HDR. Choose supported modes under **TV and display**. Set the client resolution, frame rate and HDR separately.

[Install-StreamDesktops.ps1](tools/Install-StreamDesktops.ps1) can configure the two Desktop entries and add the tablet mode to the Zako XML. Supply `-AppsPath`, `-CouchSwitch`, `-DriverSettings` and a new `-BackupDirectory`. It preserves the other applications. Restart Sunshine while idle and refresh the client list. If Windows still lacks the new resolution, restart the idle Zako adapter or reboot before using the tablet entry. Restarting Sunshine alone may leave the driver’s mode list cached. The installer adds a blue TV cover and an orange tablet cover when an entry still uses the default wallpaper. Sunshine can assign new app IDs after a name or cover change. Refresh Moonlight and update any pinned shortcuts if needed.

Pause preserves the selected output. Quit the current session before choosing the other entry. Ending the tablet session, sleep cleanup or host loss returns to the TV and releases the temporary display. If HDMI is unavailable the watcher retries instead of removing the last working screen. An existing Zako panel is left alone.

CouchSwitch checks the Sunshine process ID and start time to detect a quick restart. A pause has no time limit. At startup and after wake, the resident app checks whether Windows is showing only a Zako display. If it finds no active or resumable session, it tries to restore TV output without powering on the panel. If the session record is missing or truncated, a separate tablet record can identify the temporary display. CouchSwitch skips driver removal if it cannot verify ownership.

**Emergency return to TV**. While only the Zako display is active, hold **LB + RB + Start (Menu)** on one controller for **5 seconds**, or run `CouchSwitch.exe --recover-tv`. The shortcut works with the Select feature disabled. This overrides the tablet session, requests TV power and the PC HDMI input, and restores the TV profile. It may interrupt capture. Sunshine and the game stay running.

**Game window.** In a windowed game, open Game Bar → CouchSwitch and check the detected program. Native fills the TV or tablet using its exact bounds. Off gives the game control. Previously saved widescreen choices use Native. A program with no saved choice keeps its existing window. Mark as game and Unmark still manage manual rules.

- During streaming the TV power guard can turn off the panel if it is showing this PC. Pause, disconnect and client timeout leave the panel off. For either profile, an explicit exit (Sunshine Undo) wakes the configured TV and selects the PC input when the TV is selected or being restored, even if you started at the desk. Panel power and Windows output selection are separate.
- Sleep defers clearing the session guard until wake. The watcher keeps the Desktop session resumable. It never reapplies a desktop layout.
- On a local wake, both profiles follow the TV and Xbox Mode settings for the wake destination, regardless of the display used at launch. With user-only wake enabled, an unattended wake leaves the TV off. If Windows also reports user presence, an incoming stream gets a short head start. A successful connection keeps the TV off. A failed request allows normal TV wake and HDMI selection.
- For a portable installation, set the optional string `SunshinePortablePath` under `HKCU\Software\CouchSwitch` to the absolute path of `sunshine.exe`. The resident app checks for new launch and resume requests in the local Sunshine log. During a session and for up to one minute after cleanup it can start the configured host once if that process exits with a Windows exception. It ignores normal exits, a replacement instance and other Windows sessions.
- If Sunshine exits unexpectedly, the watcher clears the stream guard without turning on the TV. Lossless Scaling follows the active display when enabled.

Use --stream-check to log the connection state. The client request is for diagnostics only. It does not override the Windows output mode.

**Command line.** Each of these does its one thing and exits; the app does not need to be running.

| Argument | Action |
| --- | --- |
| `--switch-display` / `--switch-tv` / `--switch-monitor` | Switch screens (toggle, or a specific direction) |
| `--tv-on` / `--tv-off` / `--tv-input` | TV power; select the PC's HDMI input |
| `--tv-volume-up` / `--tv-volume-down` / `--tv-mute` | TV volume (falls back to remote-control keys if the TV refuses, e.g. with a soundbar). The Game Bar widget's volume row does the same with a controller |
| `--stream-start` / `--stream-end` | Default TV hooks |
| `--stream-tablet-start` / `--stream-tablet-end` | Tablet-only preparation and cleanup |
| `--recover-tv` | Emergency return from Zako-only output to the TV |
| `--stream-check` | Logs whether a stream is seen right now (start hook, connected client); exit code 0 if so |
| `--cursor-check` | Logs what decides whether the resting pointer is hidden: the setting, Xbox Mode, Game Bar's Gamepad Cursor |
| `--sleep-check` | Logs what going to sleep would do about the TV right now and how long the TV takes to answer; changes nothing; exit code 0 if the TV would be turned off |
| `--display-check` | Dry run: logs which screens are connected and whether Windows would accept each switch |
| `--tv-import <config.json>` | Take over the settings of the earlier standalone tool, cec-mote-win |

TV actions are logged to `%LOCALAPPDATA%\CouchSwitch\CouchSwitch.log`. The TV settings are registry values starting with `Tv` in the same key as the others (`TvWakeOnlyForUser` and `TvStreamOnTv` control user-only wake and TV routing respectively, both default to 1); `TvMonitorId` (default `SNY`) is the start of the model ID Windows reports for the TV, used to tell it from the monitor.

To test without a TV, exit the app and run `powershell -NoProfile -ExecutionPolicy Bypass -File .\tests\Tv.Smoke.ps1`. It runs with a private registry tree, a mock TV and simulated sleep and wake events. The physical display stays in use.


### Returning to a DisplayPort monitor

A monitor waking from standby can briefly disappear from Windows. After a switch back to a single desk monitor, CouchSwitch watches for 10 seconds, requiring four stable seconds after a dropout. If Windows remains on the TV after the monitor returns, it retries the monitor output up to three times in a 45-second window. The check stops on a new switch, a stream or sleep. It does not send TV power commands. Window layout and Game Bar scale checks resume once the output settles.

### Window layout

**Settings → Windows...** controls automatic window adjustment. The master switch and the borderless option are on by default. Enter an executable name such as `MyGame.exe` on each line to exclude an app, then select **Save**. The change takes effect at the next switch. The independent Steam Big Picture fix still works.

- CouchSwitch remembers the positions of up to 256 eligible windows per output (monitor and TV) in the resident app's memory. When returning, it matches windows by handle, class and process lifetime. Restarting CouchSwitch clears the layouts.
- Ordinary windows stay at their current size if they fit. Resizable windows can shrink to the work area. Fixed windows and inaccessible dialogs are only moved. Maximized windows use the work area and are checked again when the taskbar changes it. Borderless windows are fitted only if they covered the old screen and still have its size.
- The app checks after switching and twice more while the display settles. A cloaked Xbox Mode app can be checked once when it returns to the foreground. Changes made outside CouchSwitch trigger visibility checks without a guaranteed pre-switch snapshot.
- The app skips minimized windows, system surfaces, always-on-top and transparent overlays, Game Bar, Lossless Scaling and recognized exclusive fullscreen windows. Games can manage their own sizes or reject requests. Exclude specific executables or turn off borderless fitting if needed.

`CouchSwitch.exe --windows-check` writes read-only counts to the log. The settings are `WindowAutoFit` and `WindowFitBorderless` (DWORD) and `WindowFitExclude` (string).

### Steam after returning to the monitor

When the TV and monitor use different scale settings, the Steam Store can leave black space on the right and bottom. With automatic window adjustment enabled, CouchSwitch waits for the monitor to stabilize, then asks the maximized Steam desktop window to restore and maximize once. If Steam is in the background, this waits until you bring that same window forward. You may see it briefly change size. To skip this step, add `steamwebhelper.exe` or `steam.exe` to the Windows exclusion list.

### Edge after waking the PC

With automatic adjustment enabled, if Windows reports a display change near wake, CouchSwitch checks the first eligible maximized Edge window in the foreground within two minutes. It waits for the output to settle, requests a fresh layout once and checks the resulting bounds. If the window already fits, the refresh briefly changes the height by two physical pixels and restores it. This does not change page zoom or send keyboard input. The rule skips minimized, F11 and excluded windows. Add `msedge.exe` to the Windows exclusion list to opt out for Edge.

### Game Bar display scaling

**Settings → Windows... → Xbox Game Bar** has a separate refresh option, off by default. When CouchSwitch switches between single active screens with different Windows scaling, it waits for a stable DPI. If the same Game Bar UI process is still running and idle, the option closes it so the next open starts with the new scale. It waits up to 45 seconds for the overlay to close. **Refresh now** requests the same action manually.

The check skips detectable Game DVR activity, pinned widgets, unknown pin state and a replacement Game Bar process. Game Bar owns the layout of its widgets. CouchSwitch does not resize their surfaces or change Windows DPI. The next opening can take longer. Use `--gamebar-check` for read-only diagnostics. The opt-in setting is `GameBarRefreshOnScaleChange` (DWORD).

## Steam Big Picture as the home of Xbox Mode

Windows only offers the Xbox app as the home app of Xbox Mode, because Steam does not register itself as one. The Game Bar widget's package (version 1.5 and later) adds a second, tiny app that does: **Steam Big Picture (CouchSwitch)**. Choose it under Windows Settings → Gaming → Full screen experience → home app. From then on, entering Xbox Mode and going "home" in it open Steam's Big Picture (starting Steam if it is not running) instead of the Xbox app. Game Bar's **Home** button takes Big Picture to its home page and its **Library** button to the library.

The home app shows one line of text for the moment Steam needs (about a second), and closes itself as soon as Steam is in front. It needs Steam to be installed and Developer Mode to be on (as sideloading the widget does); the main CouchSwitch app does not have to be running for it. To go back, choose Xbox as the home app again. See [`GameBarWidget/README.md`](GameBarWidget/README.md#home-app-for-xbox-mode) for how it works.

### Big Picture fills the screen

CouchSwitch compares the four edges of the Steam Big Picture client area with the screen in physical pixels after a display switch. During a transition the resident worker checks the Steam window even in the background, corrects stale physical bounds and verifies entry or exit with at most two requests. In Xbox Mode it also checks the foreground Big Picture window every half second. This handles both a small borderless window and an oversized window left over from a higher-resolution display. Use `--steam-check` to inspect the bounds or `--steam-fit` to realign an open Big Picture window without activating it.

## Steam menus on the Select button

Turn on **Select opens menus in Big Picture only** in Settings (`SteamSelectKeys`, off by default) to open Steam's menus with the controller's View (Select) button while Big Picture is in front. The Xbox button stays available to Windows.

| In front | Short press | Long press (half a second) |
| --- | --- | --- |
| Steam Big Picture's own screens | Steam menu (Ctrl+1) | Quick Access Menu (Ctrl+2) |
| Games, desktop, Game Bar or other windows | No shortcut | No shortcut |

Steam still reads the Xbox button itself and opens its own menu or overlay on top of Game Bar, and it has no setting to stop that. Turn on **Xbox button opens Game Bar only** (`SteamHideXboxButton`, off by default) to hide the button from Steam. CouchSwitch then sets the user environment variable `SDL_GAMECONTROLLERCONFIG` to a button mapping for XInput (Xbox-type) controllers that has no guide button; Steam's controller library reads it when Steam starts, so restart Steam after changing the setting. PlayStation controllers keep their PS button, which does not clash with Game Bar. Two side effects: Steam's Xbox-button chords stop working, and other programs built on the same library (SDL) no longer see the Xbox button of those controllers either. If the variable already holds mappings from another program, they are left alone and the setting cannot be turned on.

After `Ctrl+1` or `Ctrl+2` Steam shows keyboard glyphs in its footer until the next controller press. To turn that off, open `steam://devmode/enable`, then in Steam go to Settings → Developer → Steam Input and switch off *Keyboard Glyphs*.

CouchSwitch listens for Select through XInput and Raw Input while Big Picture is in front. Changing focus cancels any press in progress. Outside Big Picture the listener unregisters Raw Input and waits for a foreground change without polling the controller. Release Select before using it again after switching back. Button combinations are ignored. Run `CouchSwitch.exe --steam-check` to log controller visibility and window detection.

### Hide the Xbox Controller Issue warning in Steam

If Steam warns that Game Bar is using the Xbox button, exit Steam from its menu. Right-click the CouchSwitch tray icon, open **Steam Xbox warning...** and click **Mute warning**. If the dialog was already open, click **Refresh** first. Restart Steam. This hides the warning and its sound without changing Game Bar, controller mappings or long-press app switching.

This optional action edits a Steam UI file and saves a backup for that build. **Restore** checks that the backup matches the current file before undoing the change. A Steam update may bring the warning back. Repeat the steps if needed. CouchSwitch only checks on demand and leaves unrecognized versions untouched.

## Frame generation from the controller

[Lossless Scaling](https://store.steampowered.com/app/993090/Lossless_Scaling/) adds generated frames and scaling to any game, but it is switched on and off with a keyboard shortcut, and on the couch there is no keyboard. When Lossless Scaling is installed, the Game Bar widget starts with **Start frame generation** or **Stop frame generation**. The controller lands on this button first. Press Down once for Pause. The row is drawn "on" while Lossless Scaling is scaling.

A press has CouchSwitch press Lossless Scaling's own shortcut, which it reads from Lossless Scaling's settings each time (Ctrl+Alt+S unless you changed it). What Lossless Scaling then does (which scaling, how many frames) is up to the profile it picks for the game, as with the keyboard. Lossless Scaling acts on the window that is in front. As a rule that is the game even while Game Bar is open (always in Xbox Mode), and the press takes effect at once. On the desktop Game Bar can itself be the window in front; then CouchSwitch waits, for up to a minute, until Game Bar has closed and the game is in front again, and a second press on the row takes the request back. The widget's status line says what came of it.

This needs the main CouchSwitch app and Lossless Scaling to be running; it has no setting. Lossless Scaling may run as administrator. Whether it is scaling is told by its full-screen window (class `LosslessScaling`), and its settings file is `%LOCALAPPDATA%\Lossless Scaling\Settings.xml`; neither is documented, so an update of Lossless Scaling may change them. A shortcut on a key CouchSwitch does not know (letters, digits, function keys, the numeric pad, the navigation keys and the punctuation keys are known) is reported and not sent.

| Argument | Action |
| --- | --- |
| `--framegen-toggle` | Presses Lossless Scaling's shortcut now, for whatever is in front |
| `--framegen-check` | Logs whether Lossless Scaling is installed, running and scaling, its shortcut and its target frame rate; exit code 0 if a press would go out |
| `--framegen-tray` | In Xbox Mode, put away an already visible Lossless Scaling settings panel without changing the target or restarting it. |
| `--framegen-target tv` / `monitor` / `tablet` / `<number>` | Sets Lossless Scaling's target frame rate to the rate for that screen, or to that many frames per second, whatever the setting says; exit code 0 changed, 1 nothing to change, 2 failed |

To test without Lossless Scaling, run `powershell -NoProfile -ExecutionPolicy Bypass -File .\tests\FrameGen.Smoke.ps1`. It works on a made-up settings folder, presses no key and restarts nothing, and the app may keep running.

### The target frame rate follows the screen

Lossless Scaling can follow the active display. Its default FPS and HDR targets are **TV 60/on**, **monitor 144/off** and **tablet 165/on**. Both settings can be configured independently under **TV and display**.

Lossless Scaling has no way to take a new rate while it runs: it reads its settings file when it starts. So when the rate has to change, CouchSwitch ends Lossless Scaling, writes the rate into the file and starts it again, minimized to the tray. That takes a moment, during which it cannot scale, and a game that is being scaled at that moment is no longer scaled: switch it on again. When every profile has the rate already, nothing is touched, and when Lossless Scaling is not running only the file is changed.

- Lossless Scaling is ended by force, because on a normal exit it writes its own settings back over the file. The file as it was before the last change is kept next to it (`Settings.xml.couchswitch.bak`).
- When Lossless Scaling runs as administrator, ending it needs administrator rights, so CouchSwitch runs a copy of itself with them for this. With Windows set to ask before a program gets those rights, **it asks on every switch that changes the rate**; in that case either run Lossless Scaling without its *Start as administrator* option or leave this setting off.
- When CouchSwitch restarts Lossless Scaling on the desktop or in Xbox Mode, it watches the settings panel for six seconds from its first appearance and puts it away if it opens. To change settings manually, open the panel after that interval. The helper runs elevated if Lossless Scaling is elevated and logs the final window state. The game and the scaling overlay are left alone.
- The rate is not checked when the PC starts or wakes, or when the screens are changed by other means than CouchSwitch.
- Every profile gets the rate, also one you gave a rate of its own. A profile in a fixed-multiplier mode does not use the rate.

## Entering Xbox Mode without the restart prompt

Turn on **Enter Xbox Mode right away** in Settings (`XboxModeSkipRestartPrompt`, off by default) to enter Xbox Mode without confirmation or restart. This leaves the Windows startup mode and exit prompts unchanged.

Windows 11 build 26300 stores these answers under `HKCU\Software\Microsoft\Windows\CurrentVersion\GamingConfiguration\SystemDialogResults`. CouchSwitch saves 2 for `EnterGamingPostureConfirmation` and its `_Config` and `_NoReboot` variants. It fills in missing answers on startup and removes only direct-entry answers when disabled. Windows selects the dialog according to startup settings and entry path. These values are undocumented.

## Hiding the mouse pointer

On the TV nobody holds a mouse, and a pointer left in the middle of the picture is in the way. With **Hide the resting mouse pointer in Xbox Mode** turned on in Settings (`HideIdleCursor`, on by default), the pointer disappears in Xbox Mode once it has rested for two seconds (`CursorIdleTimeoutMs`) and comes back the moment it is moved, by a mouse or by anything else that moves it. On the desktop the pointer is left alone.

The pointer is also shown for as long as the lock screen or an elevation prompt is up: its position cannot be read there, so a hidden pointer would not come back when moved.

Nothing is hidden while Game Bar's **Gamepad Cursor** is on, since steering the pointer with the left stick needs a pointer that stays visible. Game Bar keeps that state in `HKCU\Volatile Environment\GameInput` (`MouseModeActive`); the value is not documented and may change with a Game Bar update, in which case Gamepad Cursor counts as off. `--cursor-check` logs what the app sees.

The pointer is hidden by putting an empty shape in place of the system's pointer shapes, so a program that draws a pointer of its own still shows it. The shapes are put back when the app exits, and the next start repairs a pointer left hidden by a run that was ended by force.

## Waking the PC with a Bluetooth controller

Windows lets a paired Bluetooth keyboard or mouse wake the PC from sleep, but not a game controller: the controller gets no "Allow this device to wake the computer" switch at all. Turn on **Bluetooth controllers can wake the PC from sleep** in Settings (`BtControllerWake`, off by default) to change that. Then:

1. Confirm the administrator prompt. CouchSwitch adds game controllers to the list of Bluetooth device classes that Windows lets wake the PC.
2. Restart Windows, so that the Bluetooth driver reads the list.
3. Connect the controller, open Settings and save once more. This turns the controller's wake switch on, and the line under the option then reads *Ready*.

After that, switching the controller on wakes the sleeping PC. Turning the option off takes the entry out of the list again and turns the switch off.

This is for controllers on classic Bluetooth (it was worked out with a Flydigi Vader 3 in its Bluetooth mode, which Windows sees as an Xbox Wireless Controller); Bluetooth LE controllers have the switch already. The Bluetooth adapter has to be able to wake the PC, and the firmware has to keep USB powered during sleep. A controller on its own 2.4 GHz receiver is a different matter: such a receiver typically leaves the USB bus while the controller is off and cannot wake anything.

The list is the registry value `WaitWake Capable COD Masks` under `HKLM\SYSTEM\CurrentControlSet\Services\BTHPORT\Parameters`. Windows does not document it; a Windows update may stop honouring it, and pairing the controller again can reset its wake switch. CouchSwitch notes in its log at startup when the option is on but no controller can wake the PC. `CouchSwitch.exe --bt-wake-status` logs the current state.

---

# 中文使用说明

从 VS 2022 开发者命令行运行 `msbuild CouchSwitch.vcxproj /p:Configuration=Release /p:Platform=x64`。主程序及调试符号输出到 `build\x64\Release`，编译不会覆盖正在使用的安装目录。小组件单独打包，见 [Game Bar 小组件](GameBarWidget/README.md)。

一个小巧的 Windows 托盘程序，适合既在书桌前用、又接电视当主机用的电脑。

- **一键切换屏幕**：在显示器和电视之间切换，同时进入或退出 Xbox 模式，并开关电视。
- **电视跟随电脑**：电脑睡眠时关电视，唤醒或开机时开电视并切到对应输入。
- **暂停任意游戏**：即便是无法暂停的过场动画，按 **Ctrl+Shift+P** 即可；电脑睡眠时也会自动暂停。
- **游戏串流**可选电视或平板模式，暂停后继续使用同一模式。
- **用 Select 键打开 Steam 菜单**：把 Xbox 键留给 Game Bar。
- **把 Steam 大屏幕模式设为 Xbox 模式的主页**：代替 Xbox 应用。
- **电视上不留鼠标指针**：在 Xbox 模式下，没人动鼠标时自动隐藏指针。
- **用手柄开关补帧**：不用键盘，就能给前台的游戏打开或关闭 Lossless Scaling。
- **Game Bar 小组件**：用手柄暂停游戏、切换屏幕、调电视音量、开关补帧。

CouchSwitch 源自 Ryan Ries 的 [Universal Pause Button](https://github.com/ryanries/UniversalPauseButton)。它的暂停功能仍是核心：用 `NtSuspendProcess` 挂起当前前台窗口对应的进程（或指定名字的进程），之后再恢复。


**旧版用户请先迁移 Epic 快捷方式。** 新版 CouchSwitch 已移除 Epic 启动和同步功能。替换旧程序前，先按 [SteamShelf 使用说明](SteamShelf/README.md) 迁移。Game Bar 小组件底部的“同步游戏库”按钮会通知 SteamShelf 执行增量同步。

## 使用方法

1. 运行 `CouchSwitch.exe`，程序常驻系统托盘（沙发图标）。
2. 切到游戏窗口，按 **Ctrl+Shift+P** 冻结它；再按一次解冻。
3. 左键点击托盘图标打开 **Settings（设置）**；右键菜单可打开设置或退出。

其他触发方式：自定义热键、睡眠/唤醒时自动暂停、或使用 Xbox Game Bar 小组件。程序还可以把画面在显示器和电视之间切换，见下文“电视与屏幕切换”。

> ⚠️ 仅适合**单人游戏**。暂停多人游戏会被踢出房间。挂起进程通常只有调试器才会做，效果因程序而异，请先测试再依赖。

## 设置页面

设置窗口覆盖下表中的 **全部 11 项设置**，包括睡眠/唤醒时自动暂停和恢复、开机登录启动、快捷键（按键及 Ctrl/Shift/Alt/Win）、指定进程、Game Bar 集成、托盘图标和调试控制台。点击 **Apply（应用）** 立即保存生效；**Save & close（保存并关闭）** 同时关闭窗口；**Cancel（取消）** 放弃上次保存后的修改。除蓝牙手柄唤醒（见下文）外无需重启；热键已被占用时，会提示错误且不应用修改。

运行 `CouchSwitch.exe --settings` 可以直接打开设置。程序已运行时，再次运行 exe 会打开已有实例的设置窗口，即使关闭了托盘图标也可以找回设置。普通启动仍为后台运行。

开机启动使用当前用户的 Run 注册表项，不需要管理员权限。Xbox 模式（全屏体验）只会在登录时启动它自己的启动列表里开着的项目，其余的要等你退回桌面才启动，所以这个选项会同时把 CouchSwitch 在那个列表里打开（关闭选项时再移除）。之后如果你自己在 Xbox 模式的列表里把 CouchSwitch 关掉，程序不会再去改它，除非你把这个选项关掉再重新打开。

### 注册表设置

所有设置位于 `HKCU\Software\CouchSwitch`，超出范围的值会回退到默认值。

| 设置项 | 类型 | 默认 | 取值范围 | 说明 |
| --- | --- | --- | --- | --- |
| `Debug` | DWORD | `0` | 0–1 | 弹出控制台显示内部调试信息。 |
| `TrayIcon` | DWORD | `1` | 0–1 | 是否显示托盘图标；`0` 表示完全隐藏运行（适合无托盘的 shell）。 |
| `PauseKey` | DWORD | `0x50` | 0x1–0xFE | 热键的[虚拟键码](https://learn.microsoft.com/en-us/windows/win32/inputdev/virtual-key-codes)（默认为 `P`）。 |
| `PauseKeyModifiers` | DWORD | `0x6` | 0–0xF | 修饰键位掩码：ALT=1、CTRL=2、SHIFT=4、WIN=8（可组合相加）。默认为 CTRL+SHIFT。 |
| `ProcessNameToPause` | 字符串 | `""` | — | 始终按名字暂停该进程（如 `game.exe`），忽略前台窗口；只匹配第一个。 |
| `PauseOnSleep` | DWORD | `1` | 0–1 | 睡眠时自动暂停、唤醒时自动恢复。 |
| `WidgetPause` | DWORD | `1` | 0–1 | 创建 Game Bar 小组件所用的共享事件（`Global\CouchSwitchPause`）。 |
| `Autostart` | DWORD | `0` | 0–1 | 写入当前用户的 Run 键和 Xbox 模式的启动列表，登录时自动启动。 |
| `SteamSelectKeys` | DWORD | `0` | 0–1 | 用手柄的 Select 键打开 Steam 大屏幕模式的菜单（见下文）。 |
| `SteamHideXboxButton` | DWORD | `0` | 0–1 | 让 Steam 读不到 Xbox 键，Xbox 键只打开 Game Bar（见下文）。 |
| `BtControllerWake` | DWORD | `0` | 0–1 | 允许用蓝牙配对的手柄把电脑从睡眠中唤醒（见下文）。 |
| `XboxModeSkipRestartPrompt` | DWORD | `0` | 0–1 | 进入 Xbox 模式时 Windows 不再询问是否先重启（见下文）。 |
| `HideIdleCursor` | DWORD | `1` | 0–1 | 在 Xbox 模式下，没人动鼠标时隐藏指针（见下文）。 |
| `CursorIdleTimeoutMs` | DWORD | `2000` | 200–60000 | 指针静止多久后隐藏，单位毫秒。 |
| `HideCursorOnlyInXboxMode` | DWORD | `1` | 0–1 | 设为 `0` 时在桌面上也隐藏静止的指针，供没有 Xbox 模式的 Windows 版本使用。 |
| `LsTargetFollowsScreen` | DWORD | `0` | 0–1 | Lossless Scaling 的目标帧率跟随当前使用的屏幕（见下文）。 |
| `LsTargetOnTv` | DWORD | `60` | 10–1000 | 画面在电视上时的目标帧率（帧/秒）。 |
| `LsTargetOnMonitor` | DWORD | `144` | 10–1000 | 画面在显示器上时的目标帧率。 |
| `TvStreamOnTv` | DWORD | `1` | 0/1 | 普通串流使用实体电视，退出后保留电视输出。 |
| `TabletWidth` / `TabletHeight` / `TabletHz` / `TabletHdr` | DWORD | 3040 / 1904 / 165 / 1 | 驱动支持的显示模式 | 仅供平板入口使用。 |
| `LsTargetOnTablet` / `LsHdrOnTablet` | DWORD | 165 / 1 | 10–1000 / 0–1 | 平板独立的小黄鸭目标帧率与 HDR。 |

说明：设置了 `ProcessNameToPause` 时只暂停该进程（切勿填 `svchost.exe`、`lsass.exe` 等系统进程）。睡眠时若未设置该项，则暂停最后的前台进程；你手动暂停的进程不会被自动处理。Xbox Game Bar 覆盖层已从前台跟踪中排除。睡眠时自动暂停会跳过 Steam 客户端、WebHelper、Steam 服务及 32/64 位遮盖层，即使指定了这些进程名也会跳过。手动暂停不受影响。

## Xbox 全屏体验 / Game Bar 小组件

键盘热键在 Xbox 全屏体验（FSE）下仍然有效（它是系统级全局热键）。如果你用手柄游玩，请使用 [`GameBarWidget`](GameBarWidget) 文件夹中的 **Game Bar 小组件**：它在 Xbox Game Bar 中加一个"暂停/恢复"按钮，可用手柄聚焦并按 A 触发（Game Bar 在 FSE 下仍支持手柄导航）。它通过共享事件通知主程序，因此主程序必须处于运行状态。构建与旁加载方法见 [`GameBarWidget/README.md`](GameBarWidget/README.md)。

## 电视与屏幕切换

适合既在书桌前用、又接电视当主机用的电脑。Windows 没有 HDMI-CEC 的接口，所以改为通过网络控制电视，需要带 IP 控制的**索尼 BRAVIA** 电视。这部分功能默认关闭，在 **Settings → TV and display...**（托盘菜单里也有）里配置后才生效。

**切换屏幕。** 一个动作就把画面在显示器和电视之间来回切换：

| 方向 | 做了什么 |
| --- | --- |
| 切到电视 | 打开电视并切到电脑所在的 HDMI 输入 → Windows 只在电视上显示 → 进入 Xbox 模式 |
| 切到显示器 | 退出 Xbox 模式 → Windows 只在显示器上显示 → 关闭电视 |

可以从 Game Bar 小组件的切屏按钮触发（手柄可操作），也可以用托盘菜单，或运行 `CouchSwitch.exe --switch-display`。进出 Xbox 模式用的是 Windows 提供的快捷键 Win+F11。每块屏幕上 Windows 记住的显示设置（分辨率、刷新率、HDR）会被恢复。

**电视跟随电脑。** 配置好电视后，电脑睡眠时关电视，唤醒或开机时开电视并切到电脑的输入。默认只在 **Xbox 模式且电视是唯一显示器**时才这样做，所以在书桌前让电脑睡眠不会影响别人正在看的电视。即便满足这个条件，睡眠或关机时也只在电视开着并且正显示这台电脑的 HDMI 输入时才关它：电视在显示别的输入或它自带的应用时保持不动。是否联动在电脑进入睡眠那一刻判断，并记到唤醒时使用。从收到睡眠通知到电脑真正睡着，Windows 只留给程序很短的时间，所以 CouchSwitch 同时用两种方式等这个通知（窗口消息和电源管理器的直接回调），哪个先到就用哪个；唤醒后日志里会有一行，写明通知何时到达、电视处理用了多久，`--sleep-check` 则不必睡眠就能看到同样的信息。睡眠时自动暂停是独立的功能，两种情况下都生效。“开机”指的是程序在用户登录后五分钟内启动。唤醒时只有确认有人在电脑前（键盘、鼠标或电源键）才开电视；由网络或定时器唤醒（例如为串流做的网络唤醒）不会开电视。Windows 不把手柄算作“有人”，所以这类唤醒之后的两分钟内如果有手柄开机连上，CouchSwitch 也会开电视。

**电视上的设置：** 设置 → 网络 → 家庭网络 → IP 控制 → 认证选“普通和预共享密钥”并设一个密钥；同时打开“远程启动”，否则电视待机后叫不醒。然后在 **TV and display...** 里点 **Find**，填密钥和电脑所接的 HDMI 口，点 **Test connection**。密钥用 Windows 的 DPAPI 按当前账户加密保存。

**游戏串流（Sunshine / Apollo）**。在全局“命令准备”中填入开始命令 "<路径>\CouchSwitch.exe" --stream-start 和结束命令 "<路径>\CouchSwitch.exe" --stream-end，两个命令都不勾选提权。采集显示器留空，关闭串流主机自动切屏以及分辨率、刷新率、HDR 覆盖。

保持 CouchSwitch 常驻，两个 Desktop 的应用启动命令都留空。默认入口 **Desktop · 电视模式** 沿用全局命令。当前已是电视单屏时保持分辨率、刷新率和 HDR。若在显示器上则切到电视，退出后仍留在电视。其他沿用全局命令的应用保持原有行为。

**Desktop · 平板模式** 跳过全局准备命令（`exclude-global-prep-cmd`），仅在这个入口配置 `--stream-tablet-start` 和 `--stream-tablet-end`。需要 Zako 驱动和已连接的电视。平板默认使用 3040 × 1904、165 Hz、HDR，可在 **TV and display** 中改为驱动支持的其他模式。客户端的视频分辨率、帧率和 HDR 需独立设置。

可用 [Install-StreamDesktops.ps1](tools/Install-StreamDesktops.ps1) 配置两个 Desktop 入口和驱动支持的平板模式。传入 `-AppsPath`、`-CouchSwitch`、`-DriverSettings` 和新的备份目录 `-BackupDirectory`。在没有串流时重启 Sunshine，并刷新客户端应用列表。若 Windows 仍未列出新分辨率，可能是 Zako 驱动缓存了旧模式。可在虚拟屏未使用时重启 Zako 适配器或重启电脑，再使用平板入口。安装脚本会将默认壁纸替换为蓝色电视和橙色平板封面。改名或更换封面可能改变应用 ID，刷新 Moonlight 列表后，旧快捷方式如有失效可重新固定。

暂停保留当前屏幕，切换模式前请先结束会话。退出平板串流、睡眠后清理或主机异常退出时，程序切回电视，再释放临时屏幕。若电视无法连接，常驻程序会保留可用画面并重试。若已有其他程序创建的 Zako 屏幕，平板入口会停止准备。

暂停没有超时限制。CouchSwitch 通过进程号和启动时间识别 Sunshine 快速重启。常驻程序启动或电脑唤醒后，如果 Windows 仅在 Zako 虚拟屏上输出，且没有正在串流或可继续的会话，程序会尝试恢复电视输出。这项清理操作不会主动开电视。主记录丢失或被截断时，程序会读取平板备份记录。无法确认虚拟屏归属时会保留该设备。

**紧急切回电视**。仅在 Zako 是唯一输出时生效。在同一个手柄上同时按住 **LB + RB + Start（菜单键）5 秒**，或运行 `CouchSwitch.exe --recover-tv`。无需启用 Select 功能。程序会接管当前平板会话，尝试打开电视、选择电脑的 HDMI 输入并恢复电视配置。串流画面可能中断，游戏和 Sunshine 会继续运行。

**游戏窗口。** 在游戏内使用窗口模式，打开 Game Bar → CouchSwitch 并确认程序名。“原生全屏”将窗口铺满电视或平板，“不干预”由游戏管理窗口。旧的宽屏规则按原生全屏处理。未选择过的游戏保留其原有窗口。仍可手动标记和取消标记游戏。

- 串流期间只有电视正在显示本机画面时才会关闭面板。暂停、普通断开和掉线都不会自动打开电视。两种模式都支持从桌面显示器或电视开始。主动退出（Sunshine 执行 Undo）时，若电脑未进入睡眠，且当前为电视输出或正从平板返回电视，程序会打开已配置的电视并选择电脑的 HDMI 输入。面板电源与 Windows 输出选择分开管理。
- 串流中睡眠时，常驻程序在唤醒后清理会话标记，保留电视输出和 Desktop 续连能力。
- 本地唤醒时，程序按唤醒后使用的屏幕和 Xbox 模式设置判断电视是否跟随电脑。平板模式按返回电视处理，串流前使用的屏幕不影响判断。启用「仅有人在场时唤醒」时，无人操作的网络或定时唤醒会保持电视关闭。如果 Windows 还发来了有人操作的通知，程序会先给串流留出连接时间。串流正常建立就保持电视关闭。若请求失败，则允许按原有设置开电视并选择电脑的 HDMI 输入。
- 使用便携版时，可将 `HKCU\Software\CouchSwitch` 下的字符串 `SunshinePortablePath` 设为 `sunshine.exe` 的完整路径。程序会在本地 Sunshine 日志中检查睡眠之后新到达的连接请求。串流期间和屏幕恢复后的一分钟内，若该进程因 Windows 异常退出，可自动启动一次。正常退出、已有新实例或属于其他 Windows 会话时不会重启。
- 主机异常退出后，常驻程序会确认主机状态并清理会话标记，不打开电视。

使用 --stream-check 查看连接状态。日志中的分辨率、帧率和 HDR 是客户端请求值，仅供诊断，不会用于更改电视输出。

**命令行。** 下面每个参数都是做完一件事就退出，不要求程序正在运行。

| 参数 | 作用 |
| --- | --- |
| `--switch-display` / `--switch-tv` / `--switch-monitor` | 切换屏幕（来回切，或指定方向） |
| `--tv-on` / `--tv-off` / `--tv-input` | 电视开关机；切到电脑的 HDMI 输入 |
| `--tv-volume-up` / `--tv-volume-down` / `--tv-mute` | 电视音量（电视拒绝时改发遥控器按键，例如接了回音壁）。Game Bar 小组件的音量行可以用手柄控制 |
| `--stream-start` / `--stream-end` | 默认电视入口 |
| `--stream-tablet-start` / `--stream-tablet-end` | 平板入口的准备和清理命令 |
| `--recover-tv` | 仅在 Zako 虚拟屏上输出时紧急切回电视 |
| `--stream-check` | 记录此刻是否检测到串流（开始钩子、已连接的客户端）；检测到时退出码为 0 |
| `--cursor-check` | 记录决定是否隐藏静止指针的几个条件：设置、Xbox 模式、Game Bar 的手柄光标 |
| `--sleep-check` | 记录此刻睡眠会怎样处理电视，以及电视应答要多久；不做任何改动；会关电视时退出码为 0 |
| `--display-check` | 只检查不执行：记录连接了哪些屏幕、Windows 是否接受每个方向的切换 |
| `--tv-import <config.json>` | 接管之前的独立工具 cec-mote-win 的设置 |

电视相关的操作记录在 `%LOCALAPPDATA%\CouchSwitch\CouchSwitch.log`。电视设置是注册表里以 `Tv` 开头的值，和其它设置在同一个键下；`TvMonitorId`（默认 `SNY`）是 Windows 报告的电视型号 ID 的开头，用来区分电视和显示器。

没有电视也能测试：先退出程序，再运行 `powershell -NoProfile -ExecutionPolicy Bypass -File .\tests\Tv.Smoke.ps1`。它用独立的注册表目录、模拟电视和模拟睡眠与唤醒事件测试程序，不会切换实际屏幕。

### 切回 DisplayPort 显示器

显示器从待机唤醒时可能短暂从 Windows 消失。切回单台显示器后，常驻程序会在后台观察 10 秒，掉线后要求连续稳定 4 秒。如果显示器已重新出现但画面还在电视上，程序会在 45 秒内最多重试 3 次，不重复发送电视电源命令。再次切屏、开始串流或睡眠时会取消上一次检查。输出稳定后再处理窗口布局和 Game Bar 缩放。

### 全局窗口自适应

在 **Settings → Windows...** 中设置。总开关与无边框全屏适配默认开启。需要排除某个应用时，每行填写一个进程名，例如 `MyGame.exe`，点击 **Save** 后在下次切屏时生效。Steam 大屏幕的专用修正仍独立工作。

- 在显示器和电视之间切换时，常驻程序在内存中为每类屏幕记录最多 256 个符合条件的窗口。切回时按窗口句柄、窗口类和进程创建时间等匹配。退出或重启程序后重新记录。
- 普通窗口能放下就保留尺寸，超出工作区时先移回，必要时缩小可调整大小的窗口。固定大小窗口和无法操作的对话框只移动。最大化窗口按实际工作区适配，任务栏重新出现时也会复核可用区域，避免底部被遮挡。无边框窗口只有在原来铺满屏幕且仍保留原尺寸时才会跟随新屏幕调整。
- 切屏后检查三次。Xbox 模式下被系统暂时隐藏的应用，回到前台后可以补查一次。通过 Windows 自行切屏也会触发越界检查，但可能没有切屏前的布局记录。
- 跳过最小化窗口、系统界面、置顶或透明浮层、Game Bar、小黄鸭和系统识别出的独占全屏窗口。部分游戏会自行管理窗口尺寸或拒绝调整，可单独排除或关闭无边框适配。

`CouchSwitch.exe --windows-check` 可只读检查并在日志中查看统计。注册表设置为 `WindowAutoFit`、`WindowFitBorderless`（DWORD）和 `WindowFitExclude`（字符串）。

### 从电视切回显示器时刷新 Steam

电视和显示器的缩放比例不同时，Steam 商店右侧和底部可能出现黑边。开启窗口自适应后，CouchSwitch 会等显示器稳定，再将已最大化的 Steam 桌面主窗口还原并重新最大化一次。窗口可能会短暂变小。如果 Steam 在后台，程序会等你把同一个窗口切到前台再执行。在窗口排除名单中加入 `steamwebhelper.exe` 或 `steam.exe` 即可跳过此操作。

### Edge 睡眠唤醒适配

开启窗口自适应后，如果 Windows 在唤醒前后报告显示变化，程序会等画面稳定，在两分钟内对第一个符合条件且位于前台的最大化 Edge 窗口请求一次重新布局，随后检查窗口尺寸。窗口边界正确时，会将高度临时缩小两个物理像素再恢复。这个操作不会修改网页缩放，也不会发送快捷键。最小化、F11 全屏和排除名单内的窗口会跳过。在 Windows 设置页的排除名单中加入 `msedge.exe` 可对 Edge 关闭此功能。

### Game Bar 显示缩放

在 **Settings → Windows... → Xbox Game Bar** 下可以独立开启自动刷新，默认关闭。通过 CouchSwitch 在不同缩放比例的单屏输出间切换时，程序会等待新屏幕的 DPI 稳定。若切屏前的 Game Bar 界面进程仍在运行且已空闲，会结束该进程，下次打开时由 Windows 按新屏幕比例加载。若正在操作 Game Bar，最多等待 45 秒。点击 **Refresh now** 可以手动刷新。

检测到 Game DVR 录制、固定小组件、无法确认固定状态或 Game Bar 进程已更换时会跳过。程序不会修改系统缩放或直接拉伸小组件。刷新后首次打开可能稍慢。可用 `--gamebar-check` 只读检查。自动刷新对应注册表项 `GameBarRefreshOnScaleChange`（DWORD）。

## 把 Steam 大屏幕模式设为 Xbox 模式的主页

Windows 的 Xbox 模式只能选 Xbox 应用做主应用，因为 Steam 没有把自己注册成主应用。Game Bar 小组件的安装包（1.5 及以后的版本）里多了一个很小的应用来做这件事：**Steam Big Picture (CouchSwitch)**。在 Windows 设置 → 游戏 → 全屏体验 → 主应用里选中它，之后进入 Xbox 模式、或在其中回到“主页”时，打开的就是 Steam 大屏幕模式（Steam 没运行时会先启动它），而不是 Xbox 应用。Game Bar 里的“主页”按钮会让大屏幕回到它的主页，“库”按钮会打开游戏库。

这个主应用只在 Steam 出现前显示一行提示（大约一秒），Steam 一到前台它就自己关闭。它需要已安装 Steam，并且打开了开发者模式（旁加载小组件本来就需要）；不要求 CouchSwitch 主程序在运行。想恢复原样，把主应用改回 Xbox 即可。工作原理见 [`GameBarWidget/README.md`](GameBarWidget/README.md#home-app-for-xbox-mode)。

### 让大屏幕铺满屏幕

切屏后，CouchSwitch 会用实际像素检查 Steam 大屏幕内容区域的四条边，修正窗口过小、偏移和沿用上一个屏幕尺寸导致的裁切。切换时也会检查后台的大屏幕窗口，修正残留尺寸，并确认进入或退出结果，最多发起两次请求。Xbox 模式下，常驻程序还会每半秒检查一次前台的大屏幕窗口。使用 `--steam-check` 查看窗口和屏幕坐标，使用 `--steam-fit` 手动对齐已打开的大屏幕窗口，不会抢占前台。

## 用 Select 键打开 Steam 菜单

在 Settings 中启用 **Select opens menus in Big Picture only**（`SteamSelectKeys`，默认关闭），就可以在 Steam 大屏幕位于前台时用手柄的 View（Select）键打开菜单。Xbox 键仍可用于 Game Bar。

| 前台是什么 | 短按 | 长按（半秒） |
| --- | --- | --- |
| Steam 大屏幕模式自己的界面 | Steam 菜单（Ctrl+1） | 快捷菜单（Ctrl+2） |
| 游戏、桌面、Game Bar 或其他窗口 | 不发送快捷键 | 不发送快捷键 |

Steam 自己仍然会读 Xbox 键，并在 Game Bar 之上弹出它的菜单或叠加界面，而且 Steam 没有关掉这一点的设置。在 Settings 里打开 **Xbox button opens Game Bar only**（`SteamHideXboxButton`，默认关闭），就能让 Steam 读不到这个键。做法是把用户环境变量 `SDL_GAMECONTROLLERCONFIG` 设成一条不含 guide 键的 XInput（Xbox 类）手柄按键映射；Steam 的手柄库在 Steam 启动时读取它，所以改完要重启 Steam。PlayStation 手柄的 PS 键不受影响，它本来就不和 Game Bar 冲突。两个副作用：Steam 里“Xbox 键 + 其它键”的组合键会失效；其它使用同一个手柄库（SDL）的程序也读不到这些手柄的 Xbox 键。如果这个环境变量里已经有别的程序写的映射，CouchSwitch 不会动它，这个开关也打不开。

发出 `Ctrl+1` 或 `Ctrl+2` 之后，Steam 底栏会显示键盘图标，直到下一次按手柄键。想关掉的话，先打开 `steam://devmode/enable`，再到 Steam 的 设置 → 开发者 → Steam 输入 里关闭“键盘图标”。

CouchSwitch 仅在 Steam 大屏幕位于前台时通过 XInput 和 Raw Input 监听 Select 键。切换窗口会取消当前按压，离开大屏幕后会注销 Raw Input、停止轮询手柄，等待前台窗口变化。如果切回大屏幕时仍按着 Select，需要松开后再按。组合键不会触发菜单。运行 `CouchSwitch.exe --steam-check` 可在日志中查看手柄和窗口的识别情况。

### 隐藏 Steam 的「Xbox 控制器问题」提示

如果 Steam 提示 Game Bar 正在使用 Xbox 键，先从 Steam 菜单退出客户端。右键点击 CouchSwitch 托盘图标，打开 **Steam Xbox warning...**，点击 **Mute warning**，然后重新启动 Steam。如果窗口已经打开，先点 **Refresh**。这个操作只隐藏该提示并关闭提示音，保留 Game Bar、手柄映射和长按 Xbox 键切换程序的功能。

此操作会修改 Steam 界面文件，并按版本保存备份。需要撤销时，退出 Steam 后点击 **Restore**，程序会先核对备份与当前文件是否匹配。Steam 更新后如果提示再次出现，手动重复上述操作即可。CouchSwitch 只在手动操作时检查，遇到无法识别的版本会停止修改。

## 用手柄开关补帧

[Lossless Scaling](https://store.steampowered.com/app/993090/Lossless_Scaling/) 可以给任何游戏补帧和放大，但它要用键盘快捷键来开关，而坐在沙发上手边没有键盘。装了 Lossless Scaling 之后，Game Bar 小组件的第一行是 **开启补帧** / **关闭补帧**。手柄进入小组件后首先选中补帧，向下按一次选中暂停游戏。Lossless Scaling 正在工作时，这一行会显示成“已开启”的样子。

按下这一行，CouchSwitch 会替你按 Lossless Scaling 自己的快捷键；快捷键每次都从 Lossless Scaling 的设置里读取（没改过的话是 Ctrl+Alt+S）。之后具体怎么放大、补多少帧，由 Lossless Scaling 为这个游戏选中的配置决定，和用键盘按是一样的。Lossless Scaling 作用于当时在最前面的窗口。通常即使 Game Bar 开着，最前面的仍是游戏（Xbox 模式下总是如此），所以按下立即生效。在桌面上 Game Bar 有时自己会成为最前面的窗口，这时 CouchSwitch 会等 Game Bar 关闭、游戏回到前台后再按（最多等一分钟），等待期间再按一次这一行就是取消。结果会显示在小组件的状态行里。

这需要 CouchSwitch 主程序和 Lossless Scaling 都在运行，没有对应的设置项。Lossless Scaling 以管理员身份运行也可以。是否正在补帧是看它的全屏窗口（窗口类名 `LosslessScaling`）来判断的，它的设置文件是 `%LOCALAPPDATA%\Lossless Scaling\Settings.xml`；这两点都没有公开文档，Lossless Scaling 更新后可能会变。快捷键如果用了 CouchSwitch 不认识的按键（认识字母、数字、功能键、小键盘、导航键和标点键），会提示出来而不会发送。

| 参数 | 作用 |
| --- | --- |
| `--framegen-toggle` | 立刻按一次 Lossless Scaling 的快捷键，作用于当前在前台的窗口 |
| `--framegen-check` | 在日志里记录 Lossless Scaling 是否已安装、在运行、正在补帧，以及它的快捷键和目标帧率；按下去会发送时退出码为 0 |
| `--framegen-tray` | 在 Xbox 模式下收起已经弹出的小黄鸭设置窗口，保留当前进程和目标帧率。 |
| `--framegen-target tv` / `monitor` / `tablet` / `<数字>` | 不管设置如何，把 Lossless Scaling 的目标帧率设成对应屏幕的那一档，或指定的帧数；退出码 0 表示已修改，1 表示无需修改，2 表示失败 |

没有 Lossless Scaling 也能测试：运行 `powershell -NoProfile -ExecutionPolicy Bypass -File .\tests\FrameGen.Smoke.ps1`。它只用一个临时生成的设置文件夹，不会按任何键，也不会重启任何程序，CouchSwitch 可以保持运行。

### 目标帧率跟随屏幕

在 **TV and display** 中可独立设置小黄鸭跟随显示设备的目标帧率与 HDR。默认值为电视 60 FPS、HDR 开，显示器 144 FPS、HDR 关，平板 165 FPS、HDR 开。

Lossless Scaling 运行中无法接收新的帧率，它只在启动时读设置文件。所以需要改帧率时，CouchSwitch 会结束 Lossless Scaling，把帧率写进文件，再把它启动起来并最小化到托盘。这需要一小会儿，期间不能补帧；如果当时有游戏正在补帧，补帧会停掉，需要再开一次。所有配置档已经是目标帧率时什么都不会动；Lossless Scaling 没在运行时只改文件。

- Lossless Scaling 是被强制结束的，因为它正常退出时会把自己的设置写回文件，覆盖掉修改。上一次修改前的文件会保留在旁边（`Settings.xml.couchswitch.bak`）。
- Lossless Scaling 以管理员身份运行时，结束它需要管理员权限，所以 CouchSwitch 会用管理员权限运行自己的一个副本来做这件事。如果 Windows 设置为程序提权前要询问，**每次改帧率的切换都会弹出询问**；这种情况下要么关掉 Lossless Scaling 的“以管理员身份启动”，要么不要打开这个选项。
- 在桌面和 Xbox 模式下，CouchSwitch 重启小黄鸭后，都会从检测到设置窗口起观察六秒，自动收起弹出的设置窗口并记录最终状态。需要手动调整设置时，请等这六秒结束后再打开窗口。若小黄鸭以管理员身份运行，临时辅助进程也会以相应权限运行。这个操作不影响游戏窗口和补帧画面。
- 开机、唤醒时不会检查帧率；不是通过 CouchSwitch 切换的屏幕变化也不会触发。
- 每个配置档都会被设成这一档，包括你单独设过帧率的配置档。固定倍数模式的配置档不使用这个值。

## 进入 Xbox 模式时不弹重启提示

在 Settings 里打开 **Enter Xbox Mode right away**（`XboxModeSkipRestartPrompt`，默认关闭），即可直接进入 Xbox 模式，跳过确认和重启提示。此选项不改变 Windows 的开机模式和退出确认设置。

Windows 11 版本 26300 根据开机设置和进入方式选择不同提示。CouchSwitch 在 `HKCU\Software\Microsoft\Windows\CurrentVersion\GamingConfiguration\SystemDialogResults` 下将 `EnterGamingPostureConfirmation` 和它的 `_Config`、`_NoReboot` 两个变体设为 2。启用时会在程序启动时补齐缺少的答案，关闭时只移除直接进入的答案。这些取值没有公开文档。

## 隐藏鼠标指针

在电视上没人拿着鼠标，停在画面中间的指针很碍眼。在 Settings 里打开 **Hide the resting mouse pointer in Xbox Mode**（`HideIdleCursor`，默认开启）后，在 Xbox 模式下指针静止两秒（`CursorIdleTimeoutMs`）就会消失，一移动就立刻回来，不管是鼠标还是别的东西移动了它。在桌面上不会动指针。

锁屏或提权确认框显示期间指针也会保持可见：在那里读不到指针的位置，隐藏的指针移动了也回不来。

Game Bar 的**手柄光标**（Gamepad Cursor）打开时不会隐藏，因为用左摇杆操控指针需要指针一直可见。Game Bar 把这个状态存在 `HKCU\Volatile Environment\GameInput`（`MouseModeActive`）里；这个值没有公开文档，Game Bar 更新后可能变化，读不到时按手柄光标关闭处理。`--cursor-check` 会把程序看到的情况写进日志。

隐藏的做法是用一个空白形状替换系统的指针形状，所以自己绘制指针的程序仍会显示它的指针。程序退出时会把形状换回来；如果程序被强行结束而指针还藏着，下次启动时会自动修复。

## 用蓝牙手柄唤醒电脑

Windows 允许已配对的蓝牙键盘和鼠标把电脑从睡眠中唤醒，但手柄不行：手柄连“允许此设备唤醒计算机”这个开关都没有。在 Settings 里打开 **Bluetooth controllers can wake the PC from sleep**（`BtControllerWake`，默认关闭）可以改变这一点。步骤：

1. 确认管理员权限提示。CouchSwitch 会把手柄加进 Windows 允许唤醒电脑的蓝牙设备类别名单。
2. 重启 Windows，让蓝牙驱动读到新名单。
3. 连上手柄，打开 Settings 再保存一次。这一步打开手柄的唤醒开关，选项下面那行会显示 *Ready*。

之后给手柄开机就能唤醒睡眠中的电脑。关闭该选项会把名单里的这一项去掉，并关掉唤醒开关。

这只针对经典蓝牙的手柄（是用飞智黑武士 3 的蓝牙模式摸索出来的，Windows 把它认成 Xbox Wireless Controller）；蓝牙 LE 手柄本来就有唤醒开关。蓝牙适配器本身要能唤醒电脑，主板固件也要在睡眠时保持 USB 供电。用自带 2.4G 接收器连接的手柄是另一回事：这类接收器在手柄关机时通常会从 USB 上断开，什么也唤不醒。

名单是注册表 `HKLM\SYSTEM\CurrentControlSet\Services\BTHPORT\Parameters` 下的 `WaitWake Capable COD Masks` 值。微软没有公开说明它；Windows 更新后它可能失效，重新配对手柄也可能把唤醒开关复位。选项开着但没有手柄能唤醒电脑时，CouchSwitch 启动时会在日志里记一行。`CouchSwitch.exe --bt-wake-status` 会在日志里记录当前状态。
