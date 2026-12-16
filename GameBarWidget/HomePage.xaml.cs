using System;
using Windows.Storage;
using Windows.System;
using Windows.UI.Core;
using Windows.UI.Xaml;
using Windows.UI.Xaml.Controls;

namespace CouchSwitch.Widget
{
    /// <summary>
    /// The page of the "Home" application: the home app Xbox Mode (the Windows full
    /// screen experience) starts when it is chosen under Settings > Gaming > Full screen
    /// experience. It asks Steam for Big Picture and closes itself once Steam covers it,
    /// so that Xbox Mode's home is Steam and this page is only seen for the moment in
    /// between.
    ///
    /// Xbox Mode shows one app at a time: when Steam comes to the front, Windows hides
    /// this page's window and suspends the app within a few hundredths of a second. The
    /// app closes itself at that point (see App.OnSuspending). It must not stay behind
    /// suspended: Windows wakes it up again when Xbox Mode is left, and a page that then
    /// asked Steam again would open Big Picture on the desktop.
    ///
    /// The steam: link is launched from here rather than by CouchSwitch.exe because
    /// Windows lets the window in front hand the front to what it starts; a background
    /// program cannot bring Steam forward. Steam starts itself if it is not running.
    ///
    /// Xbox Mode starts the home app again whenever the user goes "home", which simply
    /// brings Big Picture back. The start says where to: Game Bar's Home and Library
    /// buttons send windows.gaming:///home and windows.gaming:///library, and the page
    /// then also sends Big Picture to its home page or to the library.
    /// </summary>
    public sealed partial class HomePage : Page
    {
        private const string BigPictureUri = "steam://open/bigpicture";

        // Where Big Picture goes for Game Bar's two buttons (seen in Steam of November
        // 2026): "open/library" is its home page with the recent games; a collection
        // opens the library page, and "all-games" is the collection of every game.
        // Steam has no link to the library page's own "All games" tab.
        private const string HomePageUri = "steam://open/library";
        private const string LibraryPageUri = "steam://open/library/collection/all-games";

        // The page link follows the Big Picture link by this much rather than waiting
        // for Windows to report on the first: by then Steam is in front and this app is
        // being suspended. 300 ms apart worked also when Big Picture was not open yet.
        private const int PageLinkDelayMs = 300;

        // The page closes once it has been out of the front for this long after Steam
        // was asked. Not at once: while Steam starts, its updater window comes and goes.
        private const long CloseAfterMs = 2000;

        // A request this soon after the last one is not sent.
        private const long AskAgainGapMs = 3000;

        // Still not covered this long after the first request: ask again, twice at most.
        // Once Xbox Mode showed this page for 20 seconds after an accepted request
        // without Steam appearing; a second request a second after the first worked.
        private static readonly long[] RepeatAtMs = { 5000, 12000 };

        // Still not covered this long after the first request: offer Retry as well.
        private const long SlowMs = 20000;

        private readonly DispatcherTimer _timer = new DispatcherTimer();
        private readonly System.Diagnostics.Stopwatch _clock = System.Diagnostics.Stopwatch.StartNew();
        private readonly bool _chinese;
        private bool _asking;             // a launch request is in flight
        private bool _accepted;           // Windows accepted the last request
        private bool _away;               // Windows said the window was deactivated or hidden
        private string _pageUri;          // where Big Picture should go as well, or null
        private string _waitingRequest;   // a request that arrived while one was on its way
        private int _repeats;             // repeats sent for the current request
        private long _firstAskMs;         // when Steam was first asked for the current request
        private long _askedMs;            // when Steam was last asked
        private long _awaySinceMs;        // when the window went away

        /// <summary>Steam has been asked, so the page has nothing left to do once it is covered.</summary>
        public bool HasAskedSteam
        {
            get { return _accepted; }
        }

        /// <summary>A request to Steam is still on its way.</summary>
        public bool IsAsking
        {
            get { return _asking; }
        }

        protected override void OnNavigatedTo(Windows.UI.Xaml.Navigation.NavigationEventArgs e)
        {
            base.OnNavigatedTo(e);
            SetTarget(e.Parameter as string);
        }

        // target is the path of the windows.gaming: link the app was started with.
        private void SetTarget(string target)
        {
            if (string.Equals(target, "library", StringComparison.OrdinalIgnoreCase))
            {
                _pageUri = LibraryPageUri;
            }
            else if (string.Equals(target, "home", StringComparison.OrdinalIgnoreCase))
            {
                _pageUri = HomePageUri;
            }
            else
            {
                _pageUri = null;
            }
        }

        public HomePage()
        {
            this.InitializeComponent();

            try
            {
                var languages = Windows.System.UserProfile.GlobalizationPreferences.Languages;
                _chinese = languages.Count > 0 && languages[0].StartsWith("zh", StringComparison.OrdinalIgnoreCase);
            }
            catch
            {
                _chinese = false;
            }

            RetryButton.Content = T("Try again", "再试一次");
            ShowWaiting();

            _timer.Interval = TimeSpan.FromMilliseconds(500);
            _timer.Tick += Timer_Tick;
            this.Loaded += Page_Loaded;
            this.Unloaded += Page_Unloaded;
        }

        private string T(string english, string chinese)
        {
            return _chinese ? chinese : english;
        }

        private void Page_Loaded(object sender, RoutedEventArgs e)
        {
            Window.Current.Activated += Window_Activated;
            Window.Current.VisibilityChanged += Window_VisibilityChanged;
            _timer.Start();
            Log("page loaded");
            NewRequest("page loaded");
        }

        private void Page_Unloaded(object sender, RoutedEventArgs e)
        {
            Window.Current.Activated -= Window_Activated;
            Window.Current.VisibilityChanged -= Window_VisibilityChanged;
            _timer.Stop();
        }

        // What the page knows about being in front is what Windows tells it through
        // these two events. In Xbox Mode they are reliable. On the desktop they are not
        // the whole truth: a page that never really got the front (started by a program
        // in the background, with something else in front) is told it is active and is
        // not told when Steam covers it; such a page stays open behind Steam. Asking
        // Windows directly (GetForegroundWindow) is not possible here: .NET Native does
        // not resolve it. So the events only decide when to close and when to stop
        // repeating. They never make the page ask Steam: the window is also activated
        // when Xbox Mode is left, and Big Picture must not open on the desktop then.
        private void Window_Activated(object sender, WindowActivatedEventArgs e)
        {
            Log("window " + e.WindowActivationState);
            if (e.WindowActivationState == CoreWindowActivationState.Deactivated)
            {
                WentAway();
            }
            else
            {
                _away = false;
            }
        }

        private void Window_VisibilityChanged(object sender, VisibilityChangedEventArgs e)
        {
            Log(e.Visible ? "window visible" : "window hidden");
            if (e.Visible)
            {
                _away = false;
            }
            else
            {
                WentAway();
            }
        }

        private void WentAway()
        {
            if (!_away)
            {
                _away = true;
                _awaySinceMs = _clock.ElapsedMilliseconds;
            }
        }

        /// <summary>
        /// Called by the app when Xbox Mode starts the home app while this page is still
        /// open: the user asked for home again.
        /// </summary>
        public void OnHomeRequested(string reason, string target)
        {
            _away = false;
            SetTarget(target);
            NewRequest(reason);
        }

        private void RetryButton_Click(object sender, RoutedEventArgs e)
        {
            NewRequest("retry");
        }

        // The user (or Xbox Mode on their behalf) wants Big Picture now.
        private void NewRequest(string reason)
        {
            if (_asking)
            {
                // It may be for another page than the request on its way (Library pressed
                // right after Xbox Mode was entered): send it once that one is through.
                _waitingRequest = reason;
                return;
            }
            if (_accepted && _clock.ElapsedMilliseconds - _askedMs < AskAgainGapMs)
            {
                return;
            }
            _accepted = false;
            _repeats = 0;
            _firstAskMs = _clock.ElapsedMilliseconds;
            OpenBigPicture(reason, true);
        }

        // showWaiting is false for the repeats, which leave what the page shows alone.
        private async void OpenBigPicture(string reason, bool showWaiting)
        {
            if (_asking)
            {
                return;
            }

            _asking = true;
            if (showWaiting)
            {
                ShowWaiting();
            }

            bool accepted = false;
            string error = null;
            string pageUri = _pageUri;
            string pageResult = null;
            try
            {
                var bigPicture = Launcher.LaunchUriAsync(new Uri(BigPictureUri)).AsTask();
                if (pageUri != null)
                {
                    await System.Threading.Tasks.Task.Delay(PageLinkDelayMs);
                    var page = Launcher.LaunchUriAsync(new Uri(pageUri)).AsTask();
                    accepted = await bigPicture;
                    _accepted = accepted || (_accepted && !showWaiting);
                    try
                    {
                        pageResult = (await page) ? "accepted" : "refused";
                    }
                    catch (Exception ex)
                    {
                        pageResult = ex.Message;
                    }
                }
                else
                {
                    accepted = await bigPicture;
                }
            }
            catch (Exception ex)
            {
                error = ex.Message;
            }

            _asking = false;
            _accepted = accepted || (_accepted && !showWaiting);
            _askedMs = _clock.ElapsedMilliseconds;
            Log("asked Steam for Big Picture (" + reason + "): " + (accepted ? "accepted" : "refused") + (error != null ? ", " + error : "") +
                (pageUri != null ? "; then " + pageUri + ": " + pageResult : ""));

            if (!accepted && showWaiting)
            {
                ShowProblem(T("Steam did not open. Check that Steam is installed.", "没能打开 Steam，请确认已安装 Steam。"));
            }

            if (_waitingRequest != null)
            {
                string waiting = _waitingRequest;
                _waitingRequest = null;
                _accepted = false;   // Not held back as a repeat: it may name another page.
                NewRequest(waiting);
            }
        }

        private void Timer_Tick(object sender, object e)
        {
            if (_asking || !_accepted)
            {
                return;
            }

            long now = _clock.ElapsedMilliseconds;
            if (_away)
            {
                if (now - _awaySinceMs >= CloseAfterMs)
                {
                    Log("closing: something else is in front");
                    _timer.Stop();
                    Application.Current.Exit();
                }
                return;
            }

            long waited = now - _firstAskMs;
            if (_repeats < RepeatAtMs.Length && waited >= RepeatAtMs[_repeats])
            {
                _repeats++;
                OpenBigPicture("not covered after " + waited + " ms", false);
            }
            else if (waited >= SlowMs && RetryButton.Visibility != Visibility.Visible)
            {
                Log("not covered " + SlowMs + " ms after asking");
                ShowProblem(T("Steam has not come to the front yet.", "Steam 还没有显示出来。"));
            }
        }

        private void ShowWaiting()
        {
            StatusText.Text = T("Opening Steam Big Picture…", "正在打开 Steam 大屏幕模式…");
            Busy.IsActive = true;
            Busy.Visibility = Visibility.Visible;
            RetryButton.Visibility = Visibility.Collapsed;
        }

        private void ShowProblem(string text)
        {
            StatusText.Text = text;
            Busy.IsActive = false;
            Busy.Visibility = Visibility.Collapsed;
            RetryButton.Visibility = Visibility.Visible;
            RetryButton.Focus(FocusState.Programmatic);
        }

        private static void Log(string text)
        {
            HomeLog.Write(text);
        }
    }

    /// <summary>
    /// home.log in the package's LocalState folder: a few lines per start of the home app,
    /// for finding out why Steam did not come up. The file is started afresh once it has
    /// grown past MaxBytes.
    /// </summary>
    internal static class HomeLog
    {
        private const string FileName = "home.log";
        private const long MaxBytes = 64 * 1024;
        private static readonly object Gate = new object();
        private static string _path;

        public static void Write(string text)
        {
            try
            {
                lock (Gate)
                {
                    if (_path == null)
                    {
                        _path = System.IO.Path.Combine(ApplicationData.Current.LocalFolder.Path, FileName);
                    }
                    var info = new System.IO.FileInfo(_path);
                    if (info.Exists && info.Length > MaxBytes)
                    {
                        info.Delete();
                    }
                    System.IO.File.AppendAllText(_path, DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss.fff") + "  " + text + "\r\n");
                }
            }
            catch
            {
                // The log is only an aid.
            }
        }
    }
}
