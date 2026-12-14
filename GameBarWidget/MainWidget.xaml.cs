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
    /// The widget page: a Pause/Resume row and a Switch display row.
    ///
    /// Widget -> app: each row signals a named event that CouchSwitch.exe creates
    /// (Global\CouchSwitchPause, Global\CouchSwitchDisplay); the
    /// desktop app does the actual work, exactly as if the hotkey or tray menu were used.
    ///
    /// App -> widget: the desktop app writes a tiny file (state.dat) into this widget's
    /// own ApplicationData LocalState folder. A non-elevated desktop process can't create
    /// a Global\ shared-memory section (needs SeCreateGlobalPrivilege) but it can write to
    /// this per-user folder, and the sandboxed widget reads it with no capability. It is
    /// polled so the rows always show the current state.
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
        // Must match PAUSE_SIGNAL_EVENT_NAME / SWITCH_SIGNAL_EVENT_NAME /
        // WIDGET_STATE_FILE_NAME / WIDGET_LAUNCH_PROTOCOL in Main.h.
        private const string EventName = "Global\\CouchSwitchPause";
        private const string SwitchEventName = "Global\\CouchSwitchDisplay";
        private const string StateFileName = "state.dat";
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
        private bool _selfFocusing;              // true while this page moves focus itself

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

            _timer.Interval = TimeSpan.FromMilliseconds(400);
            _timer.Tick += (s, e) => RefreshState();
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
        }

        // While something is paused the first row is drawn inverted (light with dark text
        // in the dark theme), the way Game Bar draws a control that is "on".
        private void ApplyPausedLook()
        {
            if (_paused)
            {
                string theme = this.RequestedTheme == ElementTheme.Light ? "Light" : "Dark";
                var colours = (ResourceDictionary)this.Resources.ThemeDictionaries[theme];
                PauseButton.Background = (Brush)colours["RowOnFill"];
                PauseButton.BorderBrush = (Brush)colours["RowOnStroke"];
                PauseButton.Foreground = (Brush)colours["RowOnText"];
            }
            else
            {
                PauseButton.ClearValue(Control.BackgroundProperty);
                PauseButton.ClearValue(Control.BorderBrushProperty);
                PauseButton.ClearValue(Control.ForegroundProperty);
            }
        }

        // ---- focus -------------------------------------------------------------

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

            if (!ReferenceEquals(args.NewFocusedElement, PauseButton))
            {
                _selfFocusing = true;
                try
                {
                    bool redirected = ReferenceEquals(args.OldFocusedElement, PauseButton)
                        ? args.TryCancel()
                        : args.TrySetNewFocusedElement(PauseButton);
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
                try { PauseButton.Focus(FocusState.Keyboard); } catch { }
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

        /// <summary>
        /// Reads the state file the desktop app writes and updates both rows and the status.
        /// </summary>
        private void RefreshState()
        {
            if (_refreshing)
            {
                return;
            }
            _refreshing = true;
            try
            {
                bool exists;
                bool isPaused = false;
                string processName = string.Empty;
                // Lines 3 and 4 (app 1.3+): which screen is in use, and whether a
                // switch is still in progress. Older apps write only two lines.
                string screen = string.Empty;
                bool switching = false;

                try
                {
                    string text = System.IO.File.ReadAllText(_stateFilePath);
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

                if (_transientStatus != null && DateTime.UtcNow < _transientUntil)
                {
                    status = _transientStatus;
                }
                else
                {
                    _transientStatus = null;
                }
                StatusText.Text = status;
            }
            finally
            {
                _refreshing = false;
            }
        }

        /// <summary>
        /// The second row offers whichever screen is not in use. It is disabled while a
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

        private void ShowError(string message)
        {
            _transientStatus = message;
            _transientUntil = DateTime.UtcNow.AddSeconds(5);
            StatusText.Text = message;
        }

        // ---- actions -----------------------------------------------------------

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
        }

        /// <summary>
        /// Starts CouchSwitch.exe through its registered "couchswitch:"
        /// URI scheme. The desktop app registers this scheme (pointing at its own exe) each
        /// time it runs, so it must have run at least once for this to succeed.
        /// </summary>
        private async System.Threading.Tasks.Task LaunchAppAsync()
        {
            string failed = T("Couldn't start CouchSwitch. Run it once on the desktop first.",
                              "无法启动 CouchSwitch，请先在桌面上运行一次。");
            StatusText.Text = T("Starting CouchSwitch…", "正在启动 CouchSwitch…");
            try
            {
                bool launched = await Launcher.LaunchUriAsync(new Uri(LaunchUri));
                if (!launched)
                {
                    ShowError(failed);
                }
                // If it launched, the app writes the state file and the timer will flip the
                // first row to Pause on the next tick.
            }
            catch (Exception)
            {
                ShowError(failed);
            }
        }
    }
}
