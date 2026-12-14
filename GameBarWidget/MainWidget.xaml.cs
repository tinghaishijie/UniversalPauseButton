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

            ApplyTheme(ElementTheme.Dark, 1.0);

            _timer.Interval = TimeSpan.FromMilliseconds(400);
            _timer.Tick += (s, e) => RefreshState();
            this.Loaded += (s, e) =>
            {
                RefreshState();
                _timer.Start();
                // Land keyboard focus on the first row so the controller starts on it and
                // the focus rectangle shows (Game Bar's first focus entry otherwise doesn't).
                FocusButtonKeyboard();
            };
            this.GettingFocus += OnGettingFocus;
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
        /// When focus enters the widget from outside, defer to the dispatcher and give the
        /// first row keyboard focus so the focus rectangle shows and gamepad A can invoke it.
        /// </summary>
        private void OnGettingFocus(UIElement sender, GettingFocusEventArgs args)
        {
            var old = args.OldFocusedElement as DependencyObject;
            bool fromOutside = old == null || !IsDescendant(old);
            if (fromOutside)
            {
                FocusButtonKeyboard();
            }
        }

        private void FocusButtonKeyboard()
        {
            var ignore = Dispatcher.RunAsync(CoreDispatcherPriority.Normal, () =>
            {
                try { PauseButton.Focus(FocusState.Keyboard); } catch { }
            });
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
