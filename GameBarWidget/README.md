# CouchSwitch — Xbox Game Bar widget

The [Xbox Game Bar](https://learn.microsoft.com/gaming/game-bar/) widget puts frame
generation first, followed by Pause / Resume, game window, the display switch, TV volume and Sync game library.
If Lossless Scaling is not installed, Pause becomes the first button. Game Bar
widgets receive controller navigation in Xbox Mode. The keyboard pause hotkey
also works independently of the widget.

## How it talks to the main app

The main `CouchSwitch.exe` creates a named auto-reset event
`Global\CouchSwitchPause` with a security descriptor that grants
`EVENT_MODIFY_STATE` to the signed-in user and to this widget's package, so this
sandboxed UWP widget can open and signal it and other packaged apps cannot (see
`CreateWidgetSignalEvent` in `Main.c` and the `WidgetPause` registry setting). The
package's SID follows from its family name; if the widget is installed while the app is
already running, the app makes its events again within five seconds. When the button is pressed, the widget calls `OpenEventW` + `SetEvent`, and the
main app's message loop toggles the pause state — exactly as if you had pressed the pause
hotkey.

**The main CouchSwitch app must be running** (with `WidgetPause` enabled, which
is the default) for the pause, game window, display, volume and frame generation actions.

## Game window

Choose Native to fill the active TV or tablet exactly or Off to keep the game's own window. Start with Windowed mode. Mark as game saves a rule by path. Unmark removes it. Known launchers and shell windows are excluded.

The widget sends Global\CouchSwitchAspectNative or Global\CouchSwitchAspectOff after checking the target. The resident app validates the current process and window. Existing rules under HKCU\Software\CouchSwitch\StreamWindow16x9 and MarkedGames remain readable. A legacy 1 maps to Native (3). The default (0) and Off (2) leave the window alone. The widget reads the PID, mode, response sequence and result on line 8 of state.dat, followed by the executable name and detection kind.

## Sync game library

The last button asks [SteamShelf](../SteamShelf/README.md) to check Epic installations,
Chinese titles and automatic categories for both stores. SteamShelf must be running.
It watches the widget's LocalState folder for the creation of an empty
`steamshelf-<32 hex digits>.request` file and replies in `steamshelf.result` with
the matching request ID and a status code. The widget checks for that reply only
while a request is pending. No paths or commands are accepted from the request.
The default sync is incremental. A separate confirmed full refresh is available
from the SteamShelf tray menu.

## Prerequisites

Xbox Game Bar widgets must be **classic UWP** apps (they rely on a `CoreWindow`); WinUI 3 /
Windows App SDK is **not** supported by the Xbox Game Bar SDK. You therefore need a Visual
Studio with the classic **Universal Windows Platform development** tooling.

> **Note:** Recent Visual Studio 2022 builds (2026 / 17.14+) have **removed** the classic
> UWP C# workload. If your VS 2022 no longer offers "Universal Windows Platform tools",
> build this project with **Visual Studio 2019** (Community is free and installs
> side-by-side with VS 2022) using its **Universal Windows Platform development** workload.
> This project has been built successfully with VS 2019 + Windows SDK 10.0.19041.0.

- Visual Studio 2019 (or an older VS 2022 that still has the UWP workload) with the
  **Universal Windows Platform development** workload.
- Windows 10 SDK **10.0.19041.0** (the project targets it; installed automatically with the
  UWP workload). Adjust `TargetPlatformVersion` in the `.csproj` if you use a different SDK.
- NuGet packages restore automatically:
  - `Microsoft.Gaming.XboxGameBar`
  - `Microsoft.NETCore.UniversalWindowsPlatform`

The images in `Assets\` and `GameBar\Icons\` (and the app icon) are drawn by `..\tools\MakeIcons.ps1`; edit and
rerun that script to change them.

## Build and sideload (command line)

The following was verified with VS 2019. Adjust the MSBuild path to your install.

1. Enable **Developer Mode** in Windows Settings → Privacy & security → For developers.

2. Restore and build a **signed** package. A self-signed test certificate whose subject
   matches the package `Publisher` (`CN=UniversalPauseButton`) is required for sideloading:

   ```powershell
   $msbuild = "C:\Program Files (x86)\Microsoft Visual Studio\2019\Community\MSBuild\Current\Bin\MSBuild.exe"
   $proj    = "CouchSwitch.Widget.csproj"

   # Restore NuGet packages (first run can take several minutes).
   & $msbuild $proj /t:Restore /p:Configuration=Release /p:Platform=x64

   # Create a self-signed test cert (once). Subject MUST match the manifest Publisher.
   $cert = New-SelfSignedCertificate -Type Custom -Subject "CN=UniversalPauseButton" `
       -KeyUsage DigitalSignature -CertStoreLocation "Cert:\CurrentUser\My" `
       -TextExtension @("2.5.29.37={text}1.3.6.1.5.5.7.3.3")
   $pwd = ConvertTo-SecureString -String "upbwidget" -Force -AsPlainText
   Export-PfxCertificate -Cert "Cert:\CurrentUser\My\$($cert.Thumbprint)" `
       -FilePath "UniversalPauseButton.Widget_TemporaryKey.pfx" -Password $pwd

   # Build the signed .msix (use Platform=ARM64 on a handheld running Windows on ARM).
   & $msbuild $proj /t:Build /p:Configuration=Release /p:Platform=x64 `
       /p:AppxPackageSigningEnabled=true `
       /p:PackageCertificateKeyFile=UniversalPauseButton.Widget_TemporaryKey.pfx `
       /p:PackageCertificatePassword=upbwidget
   ```

3. The signed package and its dependencies are produced under:

   ```
   AppPackages\CouchSwitch.Widget_1.1.7.0_x64_Test\
   ```

4. Copy that whole `..._Test` folder to the target PC/handheld and run
   **`Add-AppDevPackage.ps1`** from inside it in an **elevated** PowerShell. It trusts the
   test certificate and installs the widget together with the .NET Native / VCLibs
   dependencies. (Alternatively, import the `.cer` into
   `Cert:\LocalMachine\TrustedPeople` and run `Add-AppxPackage` on the `.msix`.)

## Enable the widget in Game Bar

1. Open Game Bar (**Xbox button** on the controller, or **Win + G**).
2. Open the **Widget menu** and enable **CouchSwitch**.
3. Pin/favorite it so it is easy to reach in the Xbox full-screen experience.
4. Enter the widget and press **A** for frame generation, or **Down** then **A** to pause or resume. Without Lossless Scaling, Pause is first.

## Notes

- The event name `Global\CouchSwitchPause` and the state file name `state.dat`
  in `MainWidget.xaml.cs` must stay in sync with `PAUSE_SIGNAL_EVENT_NAME` and
  `WIDGET_STATE_FILE_NAME` in `..\Main.h`.
- The button reflects live state published by the app: it shows **Pause** while running,
  **Resume** (with the paused process name) while paused, and **Start** when the app isn't
  running.
- **Start button:** when the app isn't running, pressing the button launches it through the
  private `couchswitch:` URI scheme the app registers under
  `HKCU\Software\Classes`. Because the app registers that scheme on startup, the app must
  have run at least once on the desktop before the widget can relaunch it. The widget asks
  Game Bar to launch it (`XboxGameBarWidget.LaunchUriAsync`): Windows' own
  `Launcher.LaunchUriAsync` only serves the app whose window is in front, which a widget
  hosted by Game Bar is not, so it is only a second try.
- **How state is shared:** a non-elevated desktop process cannot create a `Global\`
  shared-memory section (that needs `SeCreateGlobalPrivilege`), so instead the app writes
  the state to `state.dat` inside this widget package's own `LocalState` folder
  (`%LOCALAPPDATA%\Packages\<PackageFamilyName>\LocalState\`), which the current user can
  write and the sandboxed widget reads with no capability. The widget package name prefix
  is referenced by `WIDGET_PACKAGE_NAME_PREFIX` in `..\Main.h`; if you change the widget's
  `Package.appxmanifest` Identity Name, update that constant too.
- This widget only sends a *toggle*; the main app owns the actual pause/resume logic and
  the current paused/unpaused state.

## Switch display button

The display switch button moves the picture between the desk monitor and the TV. It signals a
second named event, `Global\CouchSwitchDisplay`
(`SWITCH_SIGNAL_EVENT_NAME` in `..\Main.h`), and the main app does the work: to the TV it
turns the TV on, shows Windows on the TV only and enters Xbox Mode; to the monitor it leaves
Xbox Mode, shows Windows on the monitor only and turns the TV off. See "TV and display
switching" in the main README.

The app publishes two more lines in `state.dat` for it: line 3 is `tv` or `monitor` (the
screen in use, so the button can offer the other one) and line 4 is `1` while a switch is
still running. With an app older than 1.3 those lines are missing and the button is disabled.

## TV volume row

The bottom row sets the volume of the TV: volume down, mute, volume up. Each press signals
one of three more named events (`Global\CouchSwitchVolumeDown`, `Global\CouchSwitchVolumeUp`,
`Global\CouchSwitchMute`; see `Main.h`), and the main app sends the request to the TV over
the network, the same way `--tv-volume-up`, `--tv-volume-down` and `--tv-mute` do. The app
sends one request at a time, so presses that arrive faster than the TV answers are queued
(at most 10) and a press in the other direction cancels a queued one.

Volume down and up repeat while held. One hold sends at most 20 steps, so that the volume
cannot run away if the release is lost; let go and press again to continue.

The app publishes two more lines in `state.dat` for the row. Line 5 is `1` when a TV is
set up; otherwise, or with an app that does not write the line, the row is disabled.
Line 6 is the outcome of the last volume request, as five numbers: a counter that tells a
new result from the one already shown, `0` for a volume step or `1` for mute, the result
(`0` is success, `-1` the TV could not be reached, `-3` the TV is off, `403` it rejected
the key), then the
TV's volume and whether it is muted (`-1` each when the TV does not say, as with a
soundbar). The widget shows a new result in its status line for a few seconds.

## Frame generation row

The top row switches Lossless Scaling on and off for the game: its scaling, which is
where its generated frames come from. It is only there when Lossless Scaling is installed.
The press signals `Global\CouchSwitchFrameGen` (see `Main.h`), and the main app presses
Lossless Scaling's own keyboard shortcut, read from Lossless Scaling's settings. Lossless
Scaling acts on the window in front. When that is Game Bar itself, as it can be on the
desktop, the app waits until Game Bar has closed; a second press while it waits takes the
request back. See "Frame generation from the controller" in the main README.

The app publishes one more line in `state.dat` for the row, line 7, as three numbers. The
first is what Lossless Scaling allows right now: `0` not installed (the row is not shown,
as with an app that does not write the line), `1` not running, `2` running, `3` scaling
(the row is drawn "on"), `4` a press is waiting for Game Bar to close. The second counts
the presses that have ended, and the third says how the last one ended (`0` sent; the
other values are in `..\FrameGen.h`). The widget shows a new result in its status line for
a few seconds.

## Icon in Game Bar

Game Bar shows a widget's icon in its bar, its widget list and the widget's title bar. It
takes the icon from the `Icons` folder of the widget's public folder (`GameBar`, the
`PublicFolder` in `Package.appxmanifest`): `icon.targetsize-N.png` on dark surfaces and
`icon.light.targetsize-N.png` on light ones, for N = 16, 20, 24, 32, 44 and 256. The first
set is the couch in white, the second the same in black. Both are needed: the bar draws
the widget that is open on a light tile, and with only a white icon (or none, when Game
Bar falls back to the package's logo) the couch stays white there while the icons around
it turn black.

## Home app for Xbox Mode

The package holds a second application, `Home`, shown in Windows as **Steam Big Picture
(CouchSwitch)**. It can be chosen under Windows Settings → Gaming → Full screen
experience as the home app of Xbox Mode, where Windows otherwise only offers the Xbox app.

What makes Windows offer it (both in `Package.appxmanifest`):

- an app extension named `windows.gamingApp` on the application; the Settings page lists
  the apps that have one;
- the custom capability `Microsoft.appCategory.gamingHome_8wekyb3d8bbwe`, backed by
  `CustomCapability.SCCD` in the package root. The descriptor is not signed
  (`<Catalog>FFFF</Catalog>`), which Windows accepts with Developer Mode on. Keep the file
  in exactly this form: a version with an XML comment and a `DeveloperModeOnly` element
  failed to install (`0xC00CE020`, "cannot register the windows.capability extension").

What it does (`App.xaml.cs`, `HomePage.xaml.cs`):

- Xbox Mode starts the home app when the mode is entered and whenever the user goes home.
  It does not start it the ordinary way but with a protocol activation, scheme
  `windows.gaming:` (`OnActivated`, kind `Protocol`). An app that only shows its page in
  `OnLaunched` stays on its splash screen in Xbox Mode. The app therefore shows the page
  for every kind of start.
- The page launches `steam://open/bigpicture`, which opens Big Picture and starts Steam
  first if needed. The link is launched from this app rather than by `CouchSwitch.exe`
  because the app in front may hand the front to what it starts, and a background
  program may not.
- The `windows.gaming:` link says where the user wants to be. Entering Xbox Mode and
  Game Bar's **Home** button send `windows.gaming:///home`; Game Bar's **Library** button
  sends `windows.gaming:///library`. The page follows the Big Picture link, 300 ms later,
  with `steam://open/library` (Big Picture's home page with the recent games) or
  `steam://open/library/collection/all-games` (the library page, showing every game).
  Steam has no link to the library page's own "All games" tab. The second link is not
  held back until Windows reports on the first, because by then the app is being
  suspended; 300 ms apart also worked when Big Picture was not open yet.
- Xbox Mode shows one app at a time. When Steam comes to the front (about a second
  later), Windows hides the page's window and suspends the app at once. The app closes
  itself right then, in `OnSuspending`. It must not stay behind suspended: Windows wakes
  it when Xbox Mode is left, and a page that then asked Steam again would open Big Picture
  on the desktop. For the same reason the page never asks Steam because its window was
  activated or the app resumed, only when it is started or started again.
- While the page is still showing it asks again 5 and 12 seconds after the first request,
  and after 20 seconds it shows a **Try again** button; if Windows refuses the link it
  shows the button at once.
- Out of Xbox Mode nothing suspends the app, so there it closes two seconds after its
  window was deactivated.

`Home` is an application of its own rather than a second role of the widget, so that it
runs in its own process: the widget's process lives inside Game Bar and has no window to
show. Neither application has a Start menu entry. Both use the same `App` class, which
reads from its application ID (`...!Home` or `...!App`) which of the two the process is.

The page cannot ask Windows which window is in front: the package is built with .NET
Native, which refuses P/Invokes outside the UWP API set (`user32.dll!GetForegroundWindow`
throws `TypeLoadException` at run time). It goes by its window's `Activated` and
`VisibilityChanged` events, which are reliable in Xbox Mode. On the desktop a page started
by a background program, with another window in front, is told it is active and is not
told when Steam covers it, so there it can stay open behind Steam.

Each start writes a few lines to `home.log` in the package's `LocalState` folder: how
Windows started the app, the window events, whether Windows accepted the link, and when
the app closed.

The Settings page reads the list of home apps when it opens. A Settings window that was
already showing the page when the package was installed keeps the old list; close
Settings and open the page again.

## Looks

The widget is matched against Game Bar's own widgets as measured on Game Bar 7.326 in
compact mode with the dark theme: 464 wide, panel colour `#25282C`, 24px side margins,
full-width 48px buttons with a centred icon and label, 6px corners, 18px text and a
`#3E434B` fill with a `#6B7584` outline. The volume row is three such buttons side by
side, 8px apart, the middle one twice as wide. It takes its theme and background opacity from
Game Bar (`RequestedTheme`, `RequestedOpacity`); the light theme colours mirror the dark
ones and have not been compared against Game Bar. The Pause and frame generation buttons use an inverted fill when active. The light fill is a plate inside the row and
the dark text is set on the icon and the label themselves, not on the row: the stock button
template swaps the row's own fill for its hover and pressed fills, and after the row has
been under the pointer its text colour no longer reaches the label. The optional frame generation row uses 64 px including its spacing. On a Chinese system the texts are shown in Chinese.

## Controller focus

Moving down from the Game Bar tabs lands on frame generation when available, otherwise on Pause.
Down from frame generation moves to Pause, followed by the display switch, then Mute.
Left and right move along the volume row. Down from any volume control moves
to Sync game library. Up returns to Mute. Game Bar gives the widget
focus and then forwards the key press that caused the move (2 to 6 ms later), which
used to carry the focus on to the second row; the widget drops that one key press.

To see what the widget receives, create an empty file named `focus-debug` in the widget's
`LocalState` folder and restart the widget: focus changes and direction keys are then
written to `focus.log` next to it. Delete the file to stop.

## Updating

Game Bar reads a widget's name, icon and size when Game Bar itself starts. After
installing a new version of the widget, restart Game Bar (end `GameBar.exe`, or sign out
and in) or it keeps showing the old name, icon and width.
