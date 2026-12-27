using System;
using System.Runtime.InteropServices;
using Microsoft.Gaming.XboxGameBar;
using Windows.Storage;
using Windows.System;
using Windows.UI;
using Windows.UI.Core;
using Windows.UI.Xaml;
using Windows.UI.Xaml.Controls;
using Windows.UI.Xaml.Input;
using Windows.UI.Xaml.Media;
using Windows.UI.Xaml.Navigation;

namespace CouchSwitch.Widget
{
    /// <summary>
    /// Frame generation (when installed), pause/resume, display, TV volume and SteamShelf.
    ///
    /// Widget -> app: each button signals a named event that CouchSwitch.exe creates
    /// (Global\CouchSwitchPause, Global\CouchSwitchDisplay, Global\CouchSwitchVolumeDown,
    /// Global\CouchSwitchVolumeUp, Global\CouchSwitchMute, Global\CouchSwitchFrameGen); the
    /// desktop app does the actual work, exactly as if the hotkey or tray menu were used.
    ///
    /// App -> widget: the desktop app writes a tiny file (state.dat) into this widget's
    /// own ApplicationData LocalState folder. A non-elevated desktop process can't create
    /// a Global\ shared-memory section (needs SeCreateGlobalPrivilege) but it can write to
    /// this per-user folder, and the sandboxed widget reads it with no capability.
    /// While loaded, check its timestamp before reading and updating the rows.
    ///
    /// This is how you pause or switch screens with a controller in the Xbox full-screen
    /// experience: a background app can't receive controller input while that shell is
    /// active, but a Game Bar widget still receives gamepad navigation.
    ///
    /// Looks: the page takes its theme and background opacity from Game Bar, like Game
    /// Bar's own widgets do, and shows Chinese text on a Chinese system.
    /// </summary>
    public sealed partial class MainWidget : Page
    {
        // Must match PAUSE_SIGNAL_EVENT_NAME / SWITCH_SIGNAL_EVENT_NAME / the three
        // volume event names / WIDGET_STATE_FILE_NAME / WIDGET_LAUNCH_PROTOCOL in Main.h.
        private const string EventName = "Global\\CouchSwitchPause";
        private const string SwitchEventName = "Global\\CouchSwitchDisplay";
        private const string VolumeDownEventName = "Global\\CouchSwitchVolumeDown";
        private const string VolumeUpEventName = "Global\\CouchSwitchVolumeUp";
        private const string MuteEventName = "Global\\CouchSwitchMute";
        private const string FrameGenEventName = "Global\\CouchSwitchFrameGen";
        private const string AspectEvent = "Global\\CouchSwitchAspect";
        private int _aspectMode = -1;
        private uint _aspectPid;
        private int _gameKind;
        private long _aspectSeen = -1;
        private const string StateFileName = "state.dat";
        private bool _syncPending;
        private const string LaunchUri = "couchswitch:launch";

        // Create this (empty) file in the widget's LocalState folder to have focus and key
        // events written to focus.log next to it. For diagnosing controller navigation.
        private const string FocusDebugFlagName = "focus-debug";
        private const string FocusLogName = "focus.log";

        // A focus move that follows a direction key press in this widget by no more than
        // this is the result of that key press.
        private const long KeyDrivenFocusMs = 150;

        // Game Bar forwards the key press that brought the controller into the widget; it
        // arrives a few milliseconds after the focus does (2 to 6 ms measured).
        private const long EntryKeyMs = 100;

        // How often the state file is read: normally, and for a moment after a volume
        // press, so that the TV's new volume shows up without a visible delay.
        private const int PollMs = 400;
        private const int FallbackTicks = 5;
        private const int FastPollMs = 100;
        private const int FastPollTicks = 30;

        // A volume button held down repeats. One hold sends at most this many steps, in
        // case the release never arrives (Game Bar closing mid-press): the volume must
        // not run away. Presses further apart than HoldGapMs are separate holds.
        private const int MaxStepsPerHold = 20;
        private const long HoldGapMs = 400;

        // Result codes of the desktop app (Tv.h).
        private const int TvErrNetwork = -1;
        private const int TvErrConfig = -2;
        private const int TvErrOff = -3;
        private const int TvErrAuth = 403;

        // The frame generation row: what Lossless Scaling allows right now, and how a press
        // ended (FrameGen.h).
        private const int FrameGenNone = 0;
        private const int FrameGenStopped = 1;
        private const int FrameGenOff = 2;
        private const int FrameGenOn = 3;
        private const int FrameGenWaiting = 4;
        private const int FrameGenSent = 0;
        private const int FrameGenErrStopped = 1;
        private const int FrameGenErrHotkey = 2;
        private const int FrameGenErrTimeout = 3;
        private const int FrameGenCancelled = 5;
        private const int FrameGenNoChange = 6;

        private const uint EVENT_MODIFY_STATE = 0x0002;

        // Segoe Fluent Icons / Segoe MDL2 Assets glyphs.
        private const string GlyphPause = "\uE769";    // pause bars
        private const string GlyphPlay = "\uE768";     // play triangle
        private const string GlyphLaunch = "\uE7B5";   // open
        private const string GlyphTv = "\uE7F4";       // TV
        private const string GlyphMonitor = "\uE977";  // PC

        // The panel colour Game Bar's own widgets sit on. Dark is measured from Game Bar
        // 7.326 (#25282C); light mirrors it.
        private static readonly SolidColorBrush DarkBackground = new SolidColorBrush(Color.FromArgb(255, 37, 40, 44));
        private static readonly SolidColorBrush LightBackground = new SolidColorBrush(Color.FromArgb(255, 241, 242, 244));

        [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
        private static extern IntPtr OpenEventW(uint dwDesiredAccess, bool bInheritHandle, string lpName);

        [DllImport("kernel32.dll", SetLastError = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        private static extern bool SetEvent(IntPtr hEvent);

        [DllImport("kernel32.dll", SetLastError = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        private static extern bool CloseHandle(IntPtr hObject);

        private readonly DispatcherTimer _timer = new DispatcherTimer();
        private DateTime? _lastStateWrite;
        private int _ticksUntilRead;
        private readonly string _stateFilePath;
        private readonly bool _chinese;
        private XboxGameBarWidget _widget;
        private bool _refreshing;
        private bool _paused;
        private string _transientStatus;      // An error to keep on screen for a moment.
        private DateTime _transientUntil;

        private readonly System.Diagnostics.Stopwatch _clock = System.Diagnostics.Stopwatch.StartNew();
        private readonly string _focusLogPath;   // null unless the debug flag file exists
        private long _lastKeyDownMs = -100000;   // when a direction key was last pressed here
        private long _enteredMs = -100000;       // when focus last came in from outside the page
        private int _fastTicksLeft;              // ticks left at the fast poll rate
        private long _volumeSeen = -1;           // number of the last volume result shown; -1: none read yet
        private long _lastStepMs = -100000;      // when a volume button last sent a step
        private int _stepsThisHold;              // steps sent by the hold in progress
        private bool _selfFocusing;              // true while this page moves focus itself
        private int _frameGenState = FrameGenNone;   // what the frame generation row can do right now
        private long _frameGenSeen = -1;         // number of the last frame generation result shown; -1: none read yet

        public MainWidget()
        {
            this.InitializeComponent();
            _stateFilePath = System.IO.Path.Combine(ApplicationData.Current.LocalFolder.Path, StateFileName);

            // The app's own UI language is fixed by its package, so ask Windows what the
            // user actually reads.
            try
            {
                var languages = Windows.System.UserProfile.GlobalizationPreferences.Languages;
                _chinese = languages.Count > 0 && languages[0].StartsWith("zh", StringComparison.OrdinalIgnoreCase);
            }
            catch
            {
                _chinese = false;
            }

            try
            {
                string folder = ApplicationData.Current.LocalFolder.Path;
                if (System.IO.File.Exists(System.IO.Path.Combine(folder, FocusDebugFlagName)))
                {
                    _focusLogPath = System.IO.Path.Combine(folder, FocusLogName);
                }
            }
            catch
            {
                _focusLogPath = null;
            }

            ApplyTheme(ElementTheme.Dark, 1.0);

            FrameGenButton.XYFocusDown = PauseButton;
            AspectTitle.Text = T("Game window", "游戏窗口");
            NativeText.Text = T("Native", "原生全屏");
            OriginalText.Text = T("Off", "不干预");
            MarkButton.Content = T("Mark as game", "标记为游戏");
            UnmarkButton.Content = T("Unmark", "取消标记");
            MarkButton.XYFocusUp = UnmarkButton.XYFocusUp = PauseButton;
            MarkButton.XYFocusDown = SwitchButton;
            NativeButton.XYFocusRight = OriginalButton;
            OriginalButton.XYFocusLeft = NativeButton;
            foreach (var button in new[] { NativeButton, OriginalButton })
            {
                button.XYFocusUp = PauseButton;
                button.XYFocusDown = SwitchButton;
            }
            SwitchButton.XYFocusUp = PauseButton;
            SwitchButton.XYFocusDown = MuteButton;
            VolumeDownButton.XYFocusDown = SyncButton;
            MuteButton.XYFocusDown = SyncButton;
            VolumeUpButton.XYFocusDown = SyncButton;
            SyncButton.XYFocusUp = MuteButton;
            SyncText.Text = T("Sync game library", "同步游戏库");
            Windows.UI.Xaml.Automation.AutomationProperties.SetName(SyncButton, SyncText.Text);
            // Older Game Bar sessions can retain the old widget height.
            SizeChanged += (s, e) =>
            {
                bool compact = e.NewSize.Height < 436;
                ActionRows.RowSpacing = FirstRows.Spacing = compact ? 6 : 14;
                ActionRows.Padding = new Thickness(24, 8, 24, compact ? 6 : 16);
                double h = e.NewSize.Height < 392 ? 40 : 48;
                FrameGenButton.Height = PauseButton.Height = SwitchButton.Height = SyncButton.Height = h;
                VolumeDownButton.Height = MuteButton.Height = VolumeUpButton.Height = h;
            };
            MuteText.Text = T("Mute TV", "电视静音");
            Windows.UI.Xaml.Automation.AutomationProperties.SetName(VolumeDownButton, T("TV volume down", "电视音量减"));
            Windows.UI.Xaml.Automation.AutomationProperties.SetName(VolumeUpButton, T("TV volume up", "电视音量加"));

            _timer.Interval = TimeSpan.FromMilliseconds(PollMs);
            _timer.Tick += (s, e) =>
            {
                RefreshState(false);
                if (_fastTicksLeft > 0 && --_fastTicksLeft == 0)
                {
                    _timer.Interval = TimeSpan.FromMilliseconds(PollMs);
                }
            };
            this.Loaded += (s, e) =>
            {
                RefreshState();
                _timer.Start();
                // No row is focused here: Game Bar gives the widget focus when the
                // controller moves into it, and OnGettingFocus puts it on the first row.
                LogFocus("loaded");
            };
            this.GettingFocus += OnGettingFocus;
            // Direction keys that reach this widget: to drop the one that brought the
            // controller in, and to tell the user's own moves between rows apart from
            // focus changes Game Bar makes.
            this.AddHandler(UIElement.PreviewKeyDownEvent, new KeyEventHandler(OnPreviewKeyDown), true);
            this.Unloaded += (s, e) =>
            {
                _timer.Stop();
                DetachWidget();
            };
        }

        private string T(string english, string chinese)
        {
            return _chinese ? chinese : english;
        }

        // ---- Game Bar theme and opacity ----------------------------------------

        protected override void OnNavigatedTo(NavigationEventArgs e)
        {
            base.OnNavigatedTo(e);
            // Determine the first visible action before Game Bar assigns focus.
            RefreshState();
            _widget = e.Parameter as XboxGameBarWidget;
            if (_widget != null)
            {
                _widget.RequestedThemeChanged += OnWidgetLookChanged;
                _widget.RequestedOpacityChanged += OnWidgetLookChanged;
                ApplyTheme(_widget.RequestedTheme, _widget.RequestedOpacity);
            }
        }

        private void DetachWidget()
        {
            if (_widget != null)
            {
                _widget.RequestedThemeChanged -= OnWidgetLookChanged;
                _widget.RequestedOpacityChanged -= OnWidgetLookChanged;
                _widget = null;
            }
        }

        // Raised by Game Bar on a background thread.
        private void OnWidgetLookChanged(XboxGameBarWidget sender, object args)
        {
            var ignore = Dispatcher.RunAsync(CoreDispatcherPriority.Normal, () =>
            {
                if (_widget != null)
                {
                    ApplyTheme(_widget.RequestedTheme, _widget.RequestedOpacity);
                }
            });
        }

        private void ApplyTheme(ElementTheme theme, double opacity)
        {
            this.RequestedTheme = theme;
            BackgroundLayer.Background = theme == ElementTheme.Light ? LightBackground : DarkBackground;
            BackgroundLayer.Opacity = opacity;
            ApplyPausedLook();
            ApplyAspectLook();
            ApplyOnLook(FrameGenButton, FrameGenOnPlate, FrameGenContent, _frameGenState == FrameGenOn);
        }

        // While something is paused the pause row is drawn inverted (light with dark text
        // in the dark theme), the way Game Bar draws a control that is "on".
        private void ApplyPausedLook()
        {
            ApplyOnLook(PauseButton, PauseOnPlate, PauseContent, _paused);
        }

        /// <summary>
        /// Draws a row "on" (light with dark text in the dark theme) or the usual way.
        ///
        /// The light fill is a plate inside the row, and the dark text is given to the
        /// icon and the label themselves. Neither is left to the row: the stock template
        /// swaps the row's own fill for its hover and pressed fills, keeps doing so after
        /// Game Bar has closed with the pointer on the row, and once the row has been
        /// under the pointer its Foreground no longer reaches the label (seen on Windows
        /// 11 build 26300: white text on the light fill).
        /// </summary>
        private void ApplyOnLook(Button row, Border plate, Panel content, bool on)
        {
            Brush text = null;
            if (on)
            {
                string theme = this.RequestedTheme == ElementTheme.Light ? "Light" : "Dark";
                var colours = (ResourceDictionary)this.Resources.ThemeDictionaries[theme];
                row.BorderBrush = (Brush)colours["RowOnStroke"];
                text = (Brush)colours["RowOnText"];
            }
            else
            {
                row.ClearValue(Control.BorderBrushProperty);
            }
            plate.Visibility = on ? Visibility.Visible : Visibility.Collapsed;

            foreach (UIElement child in content.Children)
            {
                var label = child as TextBlock;
                var icon = child as IconElement;
                if (label != null)
                {
                    if (text != null) { label.Foreground = text; } else { label.ClearValue(TextBlock.ForegroundProperty); }
                }
                else if (icon != null)
                {
                    if (text != null) { icon.Foreground = text; } else { icon.ClearValue(IconElement.ForegroundProperty); }
                }
            }
        }

        // ---- focus -------------------------------------------------------------

        private Button FirstAction => FrameGenButton.Visibility == Visibility.Visible
            && FrameGenButton.IsEnabled ? FrameGenButton : PauseButton;

        /// <summary>
        /// Keeps controller focus starting on the first row.
        ///
        /// When the controller moves from Game Bar's tab bar into the widget, Game Bar gives
        /// the widget focus (it lands on the row that had it last) and then forwards the
        /// very key press that caused the move, which would carry the focus one row further:
        /// "down" from the tab bar ended up on the second row. So a focus change that comes
        /// from outside the page is noted here and OnPreviewKeyDown drops the direction key
        /// that follows it. Any focus change that is not the user moving between the rows
        /// is also sent to the first row, with keyboard focus so the focus rectangle shows
        /// and gamepad A invokes it.
        /// </summary>
        private void OnGettingFocus(UIElement sender, GettingFocusEventArgs args)
        {
            long now = _clock.ElapsedMilliseconds;
            long sinceKey = now - _lastKeyDownMs;
            bool byKey = sinceKey <= KeyDrivenFocusMs;
            bool fromOutside = args.OldFocusedElement == null || !IsDescendant(args.OldFocusedElement);
            LogFocus("getting-focus old=" + Describe(args.OldFocusedElement)
                + " new=" + Describe(args.NewFocusedElement)
                + " dir=" + args.Direction + " state=" + args.FocusState + " device=" + args.InputDevice
                + " sinceKey=" + sinceKey + " outside=" + fromOutside + " self=" + _selfFocusing);

            if (_selfFocusing || args.FocusState == FocusState.Pointer)
            {
                return;
            }
            if (fromOutside)
            {
                _enteredMs = now;
            }
            else if (byKey)
            {
                // The user moved between the rows. One key press explains one focus move.
                _lastKeyDownMs = -100000;
                return;
            }

            var first = FirstAction;
            if (!ReferenceEquals(args.NewFocusedElement, first))
            {
                _selfFocusing = true;
                try
                {
                    bool redirected = ReferenceEquals(args.OldFocusedElement, first)
                        ? args.TryCancel()
                        : args.TrySetNewFocusedElement(first);
                    LogFocus("sent to first row: " + redirected);
                }
                catch (Exception ex)
                {
                    LogFocus("redirect failed: " + ex.Message);
                }
                finally
                {
                    _selfFocusing = false;
                }
            }
            FocusButtonKeyboard();
        }

        private void FocusButtonKeyboard()
        {
            var ignore = Dispatcher.RunAsync(CoreDispatcherPriority.Normal, () =>
            {
                _selfFocusing = true;
                try { FirstAction.Focus(FocusState.Keyboard); } catch { }
                finally { _selfFocusing = false; }
            });
        }

        private void OnPreviewKeyDown(object sender, KeyRoutedEventArgs e)
        {
            // The D-pad and the left stick arrive as the arrow keys. Other keys do not
            // move focus (and some controllers send trigger presses continuously).
            if (e.Key != VirtualKey.Up && e.Key != VirtualKey.Down &&
                e.Key != VirtualKey.Left && e.Key != VirtualKey.Right)
            {
                return;
            }

            long now = _clock.ElapsedMilliseconds;
            if (now - _enteredMs <= EntryKeyMs)
            {
                // The key press that brought the controller into the widget: it has done
                // its job, so it must not also move the focus on to the next row.
                _enteredMs = -100000;
                e.Handled = true;
                LogFocus("key " + e.Key + " (original " + e.OriginalKey + ") dropped: it brought the focus in");
                return;
            }
            _lastKeyDownMs = now;
            LogFocus("key " + e.Key + " (original " + e.OriginalKey + ")");
        }

        private static string Describe(DependencyObject element)
        {
            if (element == null)
            {
                return "(none)";
            }
            var named = element as FrameworkElement;
            return named != null && !string.IsNullOrEmpty(named.Name) ? named.Name : element.GetType().Name;
        }

        /// <summary>Appends a line to focus.log, only when the debug flag file exists.</summary>
        private void LogFocus(string message)
        {
            if (_focusLogPath == null)
            {
                return;
            }
            try
            {
                System.IO.File.AppendAllText(_focusLogPath,
                    DateTime.Now.ToString("HH:mm:ss.fff") + " " + message + "\r\n");
            }
            catch
            {
            }
        }

        private bool IsDescendant(DependencyObject node)
        {
            while (node != null)
            {
                if (ReferenceEquals(node, this)) { return true; }
                node = VisualTreeHelper.GetParent(node);
            }
            return false;
        }

        // ---- state -------------------------------------------------------------

        // A timestamp check keeps the same response time without reopening and
        // parsing the file on every tick. Re-read occasionally even if the timestamp
        // did not change, and always refresh when a temporary message expires.
        private bool ShouldReadState(DateTime? written)
        {
            return !written.HasValue || written != _lastStateWrite || --_ticksUntilRead <= 0 ||
                   (_transientStatus != null && DateTime.UtcNow >= _transientUntil);
        }

        private void RefreshState(bool force = true)
        {
            if (_refreshing)
            {
                return;
            }
            _refreshing = true;
            try
            {
                DateTime? written = null;
                try { written = System.IO.File.GetLastWriteTimeUtc(_stateFilePath); }
                catch (Exception) { } // If metadata is unavailable, try reading as usual.
                if (!force && !ShouldReadState(written)) return;

                bool exists;
                bool isPaused = false;
                string processName = string.Empty;
                // Lines 3 and 4 (app 1.3+): which screen is in use, and whether a
                // switch is still in progress. Older apps write only two lines.
                string screen = string.Empty;
                bool switching = false;
                // Line 5: 1 when a TV is set up. Line 6: the outcome of the last volume
                // request, "number kind result volume mute". An app that predates the
                // volume row writes neither, and the row is then disabled.
                bool tvReady = false;
                string volumeReport = string.Empty;
                // Line 7: the frame generation row, "state number result". An app that
                // predates the row does not write it, and the row is then not shown.
                string frameGenReport = string.Empty;
                string aspectReport = string.Empty, game = string.Empty;
                int gameKind = 1; // 1.8.0 only publishes recognized games.

                try
                {
                    string text = System.IO.File.ReadAllText(_stateFilePath);
                    if (text.Length == 0)
                    {
                        // Caught the app between emptying the file and writing it.
                        return;
                    }
                    exists = true;
                    string[] lines = text.Replace("\r", string.Empty).Split('\n');
                    if (lines.Length > 0)
                    {
                        isPaused = lines[0].Trim() == "1";
                    }
                    if (lines.Length > 1)
                    {
                        processName = lines[1].Trim();
                    }
                    if (lines.Length > 2)
                    {
                        screen = lines[2].Trim();
                    }
                    if (lines.Length > 3)
                    {
                        switching = lines[3].Trim() == "1";
                    }
                    if (lines.Length > 4)
                    {
                        tvReady = lines[4].Trim() == "1";
                    }
                    if (lines.Length > 5)
                    {
                        volumeReport = lines[5].Trim();
                    }
                    if (lines.Length > 6)
                    {
                        frameGenReport = lines[6].Trim();
                    }
                    if (lines.Length >= 9)
                    {
                        aspectReport = lines[7].Trim();
                        game = lines[8].Trim();
                        if (lines.Length >= 10) int.TryParse(lines[9], out gameKind);
                    }
                }
                catch (System.IO.FileNotFoundException)
                {
                    exists = false;
                }
                catch (System.IO.DirectoryNotFoundException)
                {
                    exists = false;
                }
                catch
                {
                    // Transient read (file being rewritten): keep the current UI this tick.
                    return;
                }

                string status;
                if (!exists)
                {
                    ButtonIcon.Glyph = GlyphLaunch;
                    ButtonText.Text = T("Start", "启动");
                    status = T("CouchSwitch is not running. Press to start it.",
                               "CouchSwitch 未运行，按下以启动。");
                }
                else if (isPaused)
                {
                    ButtonIcon.Glyph = GlyphPlay;
                    ButtonText.Text = T("Resume", "恢复游戏");
                    status = string.IsNullOrEmpty(processName)
                        ? T("Paused.", "已暂停。")
                        : T("Paused: ", "已暂停：") + processName;
                }
                else
                {
                    ButtonIcon.Glyph = GlyphPause;
                    ButtonText.Text = T("Pause", "暂停游戏");
                    status = T("Pauses the game that is in front.", "暂停当前在前台的游戏。");
                }

                if (_paused != (exists && isPaused))
                {
                    _paused = exists && isPaused;
                    ApplyPausedLook();
                }
                UpdateSwitchButton(exists, screen, switching);
                UpdateVolumeRow(exists && tvReady, volumeReport);
                UpdateFrameGenRow(exists ? frameGenReport : string.Empty);
                UpdateAspectRow(exists ? aspectReport : string.Empty, game, gameKind);

                if (_transientStatus != null && DateTime.UtcNow < _transientUntil)
                {
                    status = _transientStatus;
                }
                else
                {
                    _transientStatus = null;
                    if (_frameGenState == FrameGenWaiting)
                    {
                        status = T("Close Game Bar to apply. Press again to cancel.",
                                   "关闭 Game Bar 后生效，再按一次取消。");
                    }
                }
                StatusText.Text = status;
                _lastStateWrite = written;
                _ticksUntilRead = FallbackTicks;
            }
            finally
            {
                _refreshing = false;
            }
        }

        /// <summary>
        /// The display row offers whichever screen is not in use. It is disabled while a
        /// switch is running, and when the app is not running or too old.
        /// </summary>
        private void UpdateSwitchButton(bool appRunning, string screen, bool switching)
        {
            if (!appRunning || string.IsNullOrEmpty(screen))
            {
                SwitchButton.IsEnabled = false;
                SwitchIcon.Glyph = GlyphTv;
                SwitchText.Text = T("Switch display", "切换屏幕");
            }
            else if (switching)
            {
                SwitchButton.IsEnabled = false;
                SwitchText.Text = T("Switching…", "正在切换…");
            }
            else if (screen == "tv")
            {
                SwitchButton.IsEnabled = true;
                SwitchIcon.Glyph = GlyphMonitor;
                SwitchText.Text = T("Switch to monitor", "切到显示器");
            }
            else
            {
                SwitchButton.IsEnabled = true;
                SwitchIcon.Glyph = GlyphTv;
                SwitchText.Text = T("Switch to TV", "切到电视");
            }
        }

        /// <summary>
        /// The volume row needs the app running with a TV set up. A volume result that the
        /// app has published since the last look is shown in the status line for a moment.
        /// </summary>
        private void UpdateVolumeRow(bool available, string report)
        {
            VolumeDownButton.IsEnabled = available;
            MuteButton.IsEnabled = available;
            VolumeUpButton.IsEnabled = available;

            string[] parts = report.Split(' ');
            long number;
            int kind, result, level, muted;
            if (parts.Length < 5 ||
                !long.TryParse(parts[0], out number) || !int.TryParse(parts[1], out kind) ||
                !int.TryParse(parts[2], out result) || !int.TryParse(parts[3], out level) ||
                !int.TryParse(parts[4], out muted))
            {
                return;
            }
            bool first = _volumeSeen < 0;
            bool isNew = number != _volumeSeen;
            _volumeSeen = number;
            // The result found when the widget opens is old news, and so is the empty one
            // of an app that has just started.
            if (first || !isNew || number == 0)
            {
                return;
            }

            if (result != 0)
            {
                ShowError(result == TvErrNetwork ? T("Can't reach the TV.", "无法连接电视。")
                    : result == TvErrOff ? T("The TV is off.", "电视没有开机。")
                    : result == TvErrAuth ? T("The TV rejected the key. Check the TV settings in CouchSwitch.", "电视拒绝了密钥，请检查 CouchSwitch 的电视设置。")
                    : result == TvErrConfig ? T("No TV is set up in CouchSwitch.", "CouchSwitch 中尚未设置电视。")
                    : T("The TV refused the request (", "电视拒绝了请求（") + result + T(").", "）。"));
                return;
            }

            string message;
            if (kind == 1 && muted >= 0)
            {
                message = muted == 1 ? T("TV muted.", "电视已静音。") : T("TV sound on.", "电视已取消静音。");
            }
            else if (kind == 1)
            {
                message = T("TV mute switched.", "已切换电视静音。");
            }
            else if (level >= 0)
            {
                message = T("TV volume: ", "电视音量：") + level + (muted == 1 ? T(" (muted)", "（静音中）") : string.Empty);
            }
            else
            {
                message = T("TV volume changed.", "已调整电视音量。");
            }
            ShowStatus(message, 3);
        }

        /// <summary>
        /// The first row is there when Lossless Scaling is installed. It offers to start
        /// or stop scaling (which is where the generated frames come from), is drawn "on"
        /// while Lossless Scaling scales, and says how the last press ended.
        /// </summary>
        private void UpdateFrameGenRow(string report)
        {
            string[] parts = report.Split(' ');
            int state, result;
            long number;
            if (parts.Length < 3 || !int.TryParse(parts[0], out state) ||
                !long.TryParse(parts[1], out number) || !int.TryParse(parts[2], out result))
            {
                state = FrameGenNone;
                number = -1;
                result = 0;
            }

            if (state != _frameGenState)
            {
                _frameGenState = state;
                ApplyOnLook(FrameGenButton, FrameGenOnPlate, FrameGenContent, state == FrameGenOn);
            }
            FrameGenButton.Visibility = state == FrameGenNone ? Visibility.Collapsed : Visibility.Visible;
            PauseButton.XYFocusUp = state == FrameGenNone ? null : FrameGenButton;
            FrameGenText.Text =
                state == FrameGenOn ? T("Stop frame generation", "关闭补帧")
                : state == FrameGenWaiting ? T("Waiting for Game Bar…", "等待 Game Bar 关闭…")
                : T("Start frame generation", "开启补帧");

            if (number < 0)
            {
                return;
            }
            bool first = _frameGenSeen < 0;
            bool isNew = number != _frameGenSeen;
            _frameGenSeen = number;
            // The result found when the widget opens is old news.
            if (first || !isNew || number == 0)
            {
                return;
            }

            if (result == FrameGenSent)
            {
                ShowStatus(state == FrameGenOn ? T("Frame generation is on.", "补帧已开启。")
                    : state == FrameGenOff ? T("Frame generation is off.", "补帧已关闭。")
                    : T("Sent to Lossless Scaling.", "已发给 Lossless Scaling。"), 3);
            }
            else if (result == FrameGenCancelled)
            {
                ShowStatus(T("Cancelled.", "已取消。"), 3);
            }
            else
            {
                ShowError(result == FrameGenErrStopped ? T("Lossless Scaling is not running.", "Lossless Scaling 没有运行。")
                    : result == FrameGenErrHotkey ? T("Can't read Lossless Scaling's shortcut.", "读不到 Lossless Scaling 的快捷键。")
                    : result == FrameGenErrTimeout ? T("Game Bar stayed open; nothing was sent.", "Game Bar 一直开着，没有发送。")
                    : result == FrameGenNoChange ? T("Sent, but Lossless Scaling did not react.", "已发送，但 Lossless Scaling 没有反应。")
                    : T("The shortcut could not be sent.", "快捷键没有发出去。"));
            }
        }

        private void ShowError(string message)
        {
            ShowStatus(message, 5);
        }

        /// <summary>Keeps a message in the status line for a few seconds.</summary>
        private void ShowStatus(string message, int seconds)
        {
            _transientStatus = message;
            _transientUntil = DateTime.UtcNow.AddSeconds(seconds);
            StatusText.Text = message;
        }

        // ---- actions -----------------------------------------------------------

        // A file creation wakes SteamShelf directly. Only look for a reply while this
        // request is outstanding. No timer scans the library when the widget is idle.
        private async void SyncButton_Click(object sender, RoutedEventArgs e)
        {
            if (_syncPending) return;
            _syncPending = true;
            string id = Guid.NewGuid().ToString("N");
            string dir = ApplicationData.Current.LocalFolder.Path;
            string request = System.IO.Path.Combine(dir, "steamshelf-" + id + ".request");
            string result = System.IO.Path.Combine(dir, "steamshelf.result");
            try
            {
                SyncText.Text = T("Syncing…", "正在同步…");
                ShowStatus(T("Contacting SteamShelf…", "正在联系 SteamShelf…"), 6);
                System.IO.File.WriteAllText(request, "");
                bool accepted = false;
                for (int i = 0; i < 120; ++i)
                {
                    await System.Threading.Tasks.Task.Delay(250);
                    string reply = "";
                    try { reply = System.IO.File.ReadAllText(result); }
                    catch (System.IO.IOException) { }
                    if (!reply.StartsWith(id + " ", StringComparison.Ordinal))
                    {
                        if (!accepted && i >= 19) break;
                        continue;
                    }
                    string code = reply.Substring(id.Length + 1);
                    if (code == "working")
                    {
                        if (!accepted) ShowStatus(T("Updating the game library…", "正在更新游戏库…"), 30);
                        accepted = true;
                        continue;
                    }
                    if (code == "ok") ShowStatus(T("Game library synced.", "游戏库已同步。"), 4);
                    else if (code == "pending") ShowStatus(T("Library refreshed. Checking missing details.", "游戏库已刷新，正在查询缺失资料。"), 5);
                    else if (code == "restart") ShowStatus(T("Epic shortcuts changed. Restart Steam.", "Epic 快捷方式有变化，请重启 Steam。"), 6);
                    else if (code == "epic-error") ShowError(T("Epic sync failed. Check SteamShelf.", "Epic 同步失败，请查看 SteamShelf。"));
                    else ShowError(T("Library unavailable. Check Steam and SteamShelf.", "游戏库未刷新，请检查 Steam 和 SteamShelf。"));
                    return;
                }
                ShowError(accepted ? T("Sync is taking longer. Check SteamShelf.", "同步耗时较长，请查看 SteamShelf。")
                    : T("Start SteamShelf and try again.", "请先启动 SteamShelf，再试一次。"));
            }
            catch (Exception)
            {
                ShowError(T("Could not request library sync.", "无法发送游戏库同步请求。"));
            }
            finally
            {
                try { System.IO.File.Delete(request); } catch (Exception) { }
                SyncText.Text = T("Sync game library", "同步游戏库");
                _syncPending = false;
            }
        }

        /// <summary>Signals one of the desktop app's named events. False if the app isn't there.</summary>
        private bool Signal(string eventName, out int error)
        {
            error = 0;
            IntPtr handle = OpenEventW(EVENT_MODIFY_STATE, false, eventName);
            if (handle == IntPtr.Zero)
            {
                return false;
            }
            try
            {
                if (!SetEvent(handle))
                {
                    error = Marshal.GetLastWin32Error();
                }
            }
            finally
            {
                CloseHandle(handle);
            }
            return true;
        }

        private async void PauseButton_Click(object sender, RoutedEventArgs e)
        {
            int error;
            if (!Signal(EventName, out error))
            {
                // The app isn't running: start it via its registered launch protocol.
                await LaunchAppAsync();
                return;
            }
            if (error != 0)
            {
                ShowError(T("Could not send the request (error ", "发送失败（错误 ") + error + T(").", "）。"));
                return;
            }

            // Give the desktop app a moment to apply the toggle and rewrite the state file,
            // then reflect the new state immediately instead of waiting for the next tick.
            await System.Threading.Tasks.Task.Delay(150);
            RefreshState();
        }

        /// <summary>
        /// Asks the desktop app to move the picture to the other screen. To the TV: TV on,
        /// picture on the TV only, enter Xbox Mode. To the monitor: leave Xbox Mode,
        /// picture on the monitor only, TV off. The app does the work; this only signals.
        /// </summary>
        private void SwitchButton_Click(object sender, RoutedEventArgs e)
        {
            int error;
            if (!Signal(SwitchEventName, out error))
            {
                ShowError(T("Can't switch: CouchSwitch must be running.",
                            "无法切换：CouchSwitch 需要处于运行状态。"));
                return;
            }
            if (error != 0)
            {
                ShowError(T("Could not send the request (error ", "发送失败（错误 ") + error + T(").", "）。"));
                return;
            }

            // The app marks the switch as in progress in the state file; show it at once.
            SwitchButton.IsEnabled = false;
            SwitchText.Text = T("Switching…", "正在切换…");
            _ticksUntilRead = 1;
        }

        /// <summary>
        /// One step of TV volume. The app sends it to the TV and publishes the outcome in
        /// the state file, where UpdateVolumeRow picks it up.
        /// </summary>
        private void VolumeDownButton_Click(object sender, RoutedEventArgs e)
        {
            SendVolumeStep(VolumeDownEventName);
        }

        private void VolumeUpButton_Click(object sender, RoutedEventArgs e)
        {
            SendVolumeStep(VolumeUpEventName);
        }

        private void SendVolumeStep(string eventName)
        {
            long now = _clock.ElapsedMilliseconds;
            if (now - _lastStepMs > HoldGapMs)
            {
                _stepsThisHold = 0;
            }
            _lastStepMs = now;
            if (++_stepsThisHold > MaxStepsPerHold)
            {
                return;   // Held for too long: let go and press again to continue.
            }
            SendVolume(eventName);
        }

        private void MuteButton_Click(object sender, RoutedEventArgs e)
        {
            SendVolume(MuteEventName);
        }

        /// <summary>
        /// Asks the desktop app to press Lossless Scaling's shortcut for the game. On the
        /// desktop the app waits until Game Bar has closed, since Lossless Scaling acts on
        /// the window in front; a second press while it waits takes the request back.
        /// </summary>
        private void FrameGenButton_Click(object sender, RoutedEventArgs e)
        {
            if (_frameGenState == FrameGenStopped)
            {
                ShowError(T("Lossless Scaling is not running.", "Lossless Scaling 没有运行。"));
                return;
            }
            int error;
            if (!Signal(FrameGenEventName, out error))
            {
                ShowError(T("Can't reach CouchSwitch. Is it up to date and running?",
                            "联系不上 CouchSwitch，请确认它是新版并在运行。"));
                return;
            }
            if (error != 0)
            {
                ShowError(T("Could not send the request (error ", "发送失败（错误 ") + error + T(").", "）。"));
                return;
            }

            // Look for the outcome more often for the next few seconds.
            _fastTicksLeft = FastPollTicks;
            _timer.Interval = TimeSpan.FromMilliseconds(FastPollMs);
        }

        private void ApplyAspectLook()
        {
            ApplyOnLook(NativeButton, NativePlate, NativeContent, _aspectMode == 3 || _aspectMode == 1);
            ApplyOnLook(OriginalButton, OriginalPlate, OriginalContent, _aspectMode == 2 || _aspectMode == 0);
        }

        private void UpdateAspectRow(string report, string game, int gameKind)
        {
            string[] fields = report.Split(' ');
            uint pid = 0;
            int mode = 0, result = 0;
            long sequence = 0;
            bool valid = fields.Length == 4 && uint.TryParse(fields[0], out pid) &&
                int.TryParse(fields[1], out mode) && mode >= 0 && mode <= 3 &&
                long.TryParse(fields[2], out sequence) && int.TryParse(fields[3], out result);
            bool target = valid && pid != 0 && game.Length > 0 && gameKind >= 1 && gameKind <= 3;
            bool candidate = target && gameKind == 2;
            bool manual = target && gameKind == 3;
            bool enabled = target && !candidate;
            AspectRow.Visibility = valid ? Visibility.Visible : Visibility.Collapsed;
            _aspectPid = target ? pid : 0;
            _gameKind = gameKind;
            AspectGame.Text = target ? game : T("No game detected", "未识别到游戏");
            MarkButton.Visibility = candidate ? Visibility.Visible : Visibility.Collapsed;
            AspectChoices.Visibility = candidate ? Visibility.Collapsed : Visibility.Visible;
            UnmarkButton.Visibility = manual ? Visibility.Visible : Visibility.Collapsed;
            NativeButton.IsEnabled = OriginalButton.IsEnabled = enabled;
            _aspectMode = enabled ? mode : -1;
            ApplyAspectLook();
            Button selected = mode == 2 || mode == 0 ? OriginalButton : NativeButton;
            UnmarkButton.XYFocusDown = selected;
            NativeButton.XYFocusUp = OriginalButton.XYFocusUp =
                manual ? UnmarkButton : PauseButton;
            PauseButton.XYFocusDown = candidate ? MarkButton : enabled ? selected : SwitchButton;
            SwitchButton.XYFocusUp = candidate ? MarkButton : enabled ? selected : PauseButton;
            if (!valid) { _aspectSeen = -1; return; }
            if (_aspectSeen >= 0 && _aspectSeen != sequence && sequence > 0)
            {
                if (result == 1) ShowError(T("Game changed. Select again.", "前台游戏已变化，请重新选择。"));
                else if (result == 2) ShowError(T("Couldn't save this setting.", "无法保存窗口设置。"));
                else if (result == 3) ShowStatus(T("Saved. Use Windowed mode in the game.", "已保存，请在游戏内选择窗口模式。"), 6);
                else if (result == 4) ShowError(T("Window did not resize. Check Windowed mode.", "窗口调整失败，请检查游戏的窗口模式。"));
                else if (result == 5) ShowStatus(T("Game marked. Choose a window mode.", "已标记为游戏，可选择窗口模式。"), 4);
                else if (result == 6) ShowStatus(T("Game mark and custom mode removed.", "已取消标记并清除该程序的画面设置。"), 4);
                else ShowStatus(mode == 2 ? T("Saved. The game controls its window.", "已保存，由游戏管理窗口。")
                                          : T("Saved. Return to the game to apply.", "已保存，返回游戏后生效。"), 4);
            }
            _aspectSeen = sequence;
        }

        private void Aspect_Click(object sender, RoutedEventArgs e)
        {
            if (_aspectPid == 0) return;
            // Avoid applying a click made while a pinned widget still showed an old game.
            try
            {
                var lines = System.IO.File.ReadAllLines(_stateFilePath);
                uint pid;
                if (lines.Length < 9 || !uint.TryParse(lines[7].Split(' ')[0], out pid) ||
                    pid != _aspectPid || lines[8].Trim() != AspectGame.Text ||
                    (lines.Length >= 10 && lines[9].Trim() != _gameKind.ToString()))
                {
                    ShowError(T("Game changed. Select again.", "前台游戏已变化，请重新选择。"));
                    return;
                }
            }
            catch (Exception) { ShowError(T("Game unavailable. Try again.", "暂时无法确认游戏，请重试。")); return; }
            string choice = sender == MarkButton ? "Mark" : sender == UnmarkButton ? "Unmark" :
                sender == OriginalButton ? "Off" : "Native";
            int error;
            if (!Signal(AspectEvent + choice, out error) || error != 0)
            {
                ShowError(T("Can't reach CouchSwitch.", "无法联系 CouchSwitch。"));
                return;
            }
            _fastTicksLeft = FastPollTicks;
            _timer.Interval = TimeSpan.FromMilliseconds(FastPollMs);
        }

        private void SendVolume(string eventName)
        {
            int error;
            if (!Signal(eventName, out error))
            {
                ShowError(T("Can't control the TV: CouchSwitch must be running.",
                            "无法控制电视：CouchSwitch 需要处于运行状态。"));
                return;
            }
            if (error != 0)
            {
                ShowError(T("Could not send the request (error ", "发送失败（错误 ") + error + T(").", "）。"));
                return;
            }

            // Look for the result more often for the next few seconds.
            _fastTicksLeft = FastPollTicks;
            _timer.Interval = TimeSpan.FromMilliseconds(FastPollMs);
        }

        /// <summary>
        /// Starts CouchSwitch.exe through its registered "couchswitch:"
        /// URI scheme. The desktop app registers this scheme (pointing at its own exe) each
        /// time it runs, so it must have run at least once for this to succeed.
        ///
        /// The launch goes through Game Bar (XboxGameBarWidget.LaunchUriAsync). Windows'
        /// own Launcher only serves the app whose window is in front, and a widget's
        /// window is hosted by Game Bar, so that call can be turned down here even though
        /// the scheme is registered. It is kept as a second try.
        /// </summary>
        private async System.Threading.Tasks.Task LaunchAppAsync()
        {
            StatusText.Text = T("Starting CouchSwitch…", "正在启动 CouchSwitch…");
            var uri = new Uri(LaunchUri);

            bool launched = false;
            if (_widget != null)
            {
                try
                {
                    launched = await _widget.LaunchUriAsync(uri);
                    LogFocus("launch via Game Bar: " + launched);
                }
                catch (Exception ex)
                {
                    LogFocus("launch via Game Bar failed: 0x" + ex.HResult.ToString("X8"));
                }
            }
            if (!launched)
            {
                try
                {
                    launched = await Launcher.LaunchUriAsync(uri);
                    LogFocus("launch via Windows: " + launched);
                }
                catch (Exception ex)
                {
                    LogFocus("launch via Windows failed: 0x" + ex.HResult.ToString("X8"));
                }
            }

            if (!launched)
            {
                ShowError(T("Couldn't start CouchSwitch. Start it from the desktop.",
                            "无法启动 CouchSwitch，请在桌面上启动它。"));
            }
            _ticksUntilRead = 1;
        }
    }
}
