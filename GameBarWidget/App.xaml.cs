using Microsoft.Gaming.XboxGameBar;
using Windows.ApplicationModel;
using Windows.ApplicationModel.Activation;
using Windows.UI.Xaml;
using Windows.UI.Xaml.Controls;
using Windows.UI.Xaml.Navigation;

namespace CouchSwitch.Widget
{
    /// <summary>
    /// The package holds two applications that share this class. "App" is the Xbox Game
    /// Bar widget: Game Bar activates it through the ms-gamebarwidget: protocol; we build
    /// a Frame and navigate to <see cref="MainWidget"/>. "Home" is the home app of Xbox
    /// Mode: Windows starts it with a protocol activation too (windows.gaming:), and it
    /// shows <see cref="HomePage"/>, which opens Steam's Big Picture. Each application
    /// runs in its own process; which one this process is, is read from its application
    /// ID.
    /// </summary>
    sealed partial class App : Application
    {
        private XboxGameBarWidget _widget;
        private readonly bool _isHome;

        public App()
        {
            this.InitializeComponent();
            this.Suspending += OnSuspending;
            _isHome = IsHomeApplication();
            if (_isHome)
            {
                HomeLog.Write("process started");
                this.UnhandledException += (sender, e) =>
                {
                    HomeLog.Write("unhandled: " + (e.Exception != null ? e.Exception.ToString() : e.Message));
                };
                this.Resuming += (sender, e) =>
                {
                    HomeLog.Write("resumed");
                };
            }
        }

        // The application ID is the part after "!" of the app user model ID, and also
        // starts the server name on the command line Windows starts the process with
        // ("-ServerName:Home.AppX...").
        private static bool IsHomeApplication()
        {
            try
            {
                string id = AppInfo.Current.AppUserModelId;
                if (!string.IsNullOrEmpty(id))
                {
                    return id.EndsWith("!Home", System.StringComparison.OrdinalIgnoreCase);
                }
            }
            catch
            {
            }
            try
            {
                return System.Environment.CommandLine.IndexOf("-ServerName:Home.", System.StringComparison.OrdinalIgnoreCase) >= 0;
            }
            catch
            {
                return false;
            }
        }

        protected override void OnLaunched(LaunchActivatedEventArgs args)
        {
            if (!_isHome)
            {
                return;
            }
            HomeLog.Write("launched: prelaunch " + args.PrelaunchActivated + ", previous state " + args.PreviousExecutionState +
                ", tile '" + args.TileId + "', arguments '" + args.Arguments + "'");
            ShowHome(null);
        }

        // However Windows starts the home app, it gets its page. Xbox Mode starts it
        // through OnActivated (kind Protocol, scheme windows.gaming:), a start from the
        // desktop comes through OnLaunched. A start that shows no page leaves Xbox Mode
        // on the app's splash screen.
        //
        // target is the path of the windows.gaming: link ("home", "library" or nothing),
        // which says where in Big Picture the user wants to be.
        private void ShowHome(string target)
        {
            var rootFrame = Window.Current.Content as Frame;
            var home = rootFrame != null ? rootFrame.Content as HomePage : null;
            if (home != null)
            {
                // Started again while the page is still open: the user asked for home.
                Window.Current.Activate();
                home.OnHomeRequested("home requested again", target);
                return;
            }

            rootFrame = new Frame();
            rootFrame.NavigationFailed += OnNavigationFailed;
            Window.Current.Content = rootFrame;
            rootFrame.Navigate(typeof(HomePage), target ?? "");
            Window.Current.Activate();
        }

        protected override void OnActivated(IActivatedEventArgs args)
        {
            if (_isHome)
            {
                string detail = "";
                string target = null;
                var protocol = args as IProtocolActivatedEventArgs;
                if (protocol != null && protocol.Uri != null)
                {
                    detail = ", " + protocol.Uri.AbsoluteUri;
                    if (protocol.Uri.Scheme.Equals("windows.gaming", System.StringComparison.OrdinalIgnoreCase))
                    {
                        target = protocol.Uri.AbsolutePath.Trim('/');
                    }
                }
                HomeLog.Write("activated: kind " + args.Kind + ", previous state " + args.PreviousExecutionState + detail);
                ShowHome(target);
                return;
            }

            XboxGameBarWidgetActivatedEventArgs widgetArgs = null;

            if (args.Kind == ActivationKind.Protocol)
            {
                var protocolArgs = args as IProtocolActivatedEventArgs;
                if (protocolArgs != null && protocolArgs.Uri.Scheme.Equals("ms-gamebarwidget"))
                {
                    widgetArgs = args as XboxGameBarWidgetActivatedEventArgs;
                }
            }

            if (widgetArgs == null)
            {
                return;
            }

            if (widgetArgs.IsLaunchActivation)
            {
                var rootFrame = new Frame();
                rootFrame.NavigationFailed += OnNavigationFailed;
                Window.Current.Content = rootFrame;

                _widget = new XboxGameBarWidget(
                    widgetArgs,
                    Window.Current.CoreWindow,
                    rootFrame);

                // The page takes its theme and background opacity from the widget object.
                rootFrame.Navigate(typeof(MainWidget), _widget);

                Window.Current.Closed += Window_Closed;
                Window.Current.Activate();
            }
        }

        private void Window_Closed(object sender, Windows.UI.Core.CoreWindowEventArgs e)
        {
            _widget = null;
            Window.Current.Closed -= Window_Closed;
        }

        private void OnNavigationFailed(object sender, NavigationFailedEventArgs e)
        {
            throw new System.Exception("Failed to load Page " + e.SourcePageType.FullName);
        }

        private async void OnSuspending(object sender, SuspendingEventArgs e)
        {
            var deferral = e.SuspendingOperation.GetDeferral();
            bool closeHome = false;
            if (_isHome)
            {
                // Xbox Mode suspends the home app as soon as another app covers it. Once
                // Steam has been asked the page is done, and it must not be woken up
                // later (see HomePage).
                var frame = Window.Current != null ? Window.Current.Content as Frame : null;
                var home = frame != null ? frame.Content as HomePage : null;
                // A link to a page of Big Picture may still be on its way to Steam.
                for (int i = 0; i < 30 && home != null && home.IsAsking; i++)
                {
                    await System.Threading.Tasks.Task.Delay(100);
                }
                closeHome = home != null && home.HasAskedSteam;
                HomeLog.Write(closeHome ? "suspending after asking Steam: closing" : "suspending");
            }
            _widget = null;
            deferral.Complete();
            if (closeHome)
            {
                Application.Current.Exit();
            }
        }
    }
}
