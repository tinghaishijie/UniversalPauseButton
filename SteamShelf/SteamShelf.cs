using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Net.Http;
using System.Net.WebSockets;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Web.Script.Serialization;
using System.Windows.Forms;
using Microsoft.Win32;
using Microsoft.Win32.SafeHandles;

sealed partial class SteamShelf : ApplicationContext
{
    const string Key = @"HKEY_CURRENT_USER\Software\SteamShelf";
    const string RunKey = @"Software\Microsoft\Windows\CurrentVersion\Run";
    static readonly string Base = AppDomain.CurrentDomain.BaseDirectory;
    static readonly string Titles = Path.Combine(Base, "titles.json");
    static readonly JavaScriptSerializer Json = new JavaScriptSerializer();
    readonly NotifyIcon tray = new NotifyIcon();
    readonly ContextMenuStrip menu = new ContextMenuStrip();
    readonly ToolStripMenuItem status = new ToolStripMenuItem("正在连接 Steam…");
    readonly ToolStripMenuItem syncStatus = new ToolStripMenuItem();
    readonly SemaphoreSlim gate = new SemaphoreSlim(1);
    readonly EventWaitHandle openEditor;
    readonly EventWaitHandle refresh;
    readonly AutoResetEvent steamChanged = new AutoResetEvent(false);
    readonly RegistryKey steamState = Registry.CurrentUser.OpenSubKey(@"Software\Valve\Steam\ActiveProcess");
    RegisteredWaitHandle steamWait;
    int steamPid = -1, steamUser = -1, session;
    bool attached;
    readonly string script;
    readonly GameMetadata metadata = new GameMetadata(Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "SteamShelf", "automatic.json"));
    bool resolving;
    Process watcher;
    bool exiting;
    bool editing;
    bool Read(string name)
    {
        return Object.Equals(Registry.GetValue(Key, name, 1) ?? 1, 1);
    }

    static bool Legacy()
    {
        return Object.Equals(Registry.GetValue(@"HKEY_CURRENT_USER\Software\CouchSwitch", "EpicInSteam", 0), 1);
    }

    ToolStripMenuItem Toggle(string text, string name)
    {
        var option = new ToolStripMenuItem(text) { Checked = Read(name), CheckOnClick = true };
        option.Click += async delegate {
            Registry.SetValue(Key, name, option.Checked ? 1 : 0);
            await UpdateLibrary();
        };
        menu.Items.Add(option);
        return option;
    }

    SteamShelf(EventWaitHandle open, EventWaitHandle manualRefresh)
    {
        openEditor = open;
        refresh = manualRefresh;
        using (var reader = new StreamReader(Assembly.GetExecutingAssembly().GetManifestResourceStream("Library.js")))
            script = reader.ReadToEnd().Trim();
        menu.Font = new Font("Microsoft YaHei UI", 10);
        menu.Items.Add(new ToolStripMenuItem("SteamShelf  ·  游戏库") { Enabled = false });
        menu.Items.Add(status);
        menu.Items.Add(syncStatus);
        menu.Items.Add(new ToolStripSeparator());
        Toggle("显示中文游戏名", "Chinese");
        Toggle("按类型自动分类", "Categorize");
        Toggle("联网补全新游戏译名和类型", "Online");
        Toggle("在「已安装」中显示 Epic 游戏", "Installed");
        var independent = Toggle("同步已安装的 Epic 游戏", "EpicSync");
        if (Legacy())
        {
            var migrate = new ToolStripMenuItem("从 CouchSwitch 迁移同步…");
            migrate.Click += async delegate {
                if (Process.GetProcessesByName("CouchSwitch").Length > 0)
                {
                    MessageBox.Show("请先退出 CouchSwitch，再点击迁移。请保留原来的同步勾选，以免旧版删除已有条目和图片。",
                        "迁移 Epic 同步", MessageBoxButtons.OK, MessageBoxIcon.Information);
                    return;
                }
                if (MessageBox.Show("关闭 CouchSwitch 的 Epic 同步选项，改由 SteamShelf 同步所有本机 Steam 账号，并将已有条目指向本目录的 EpicBridge.exe。迁移后请重启 Steam。继续吗？",
                    "迁移 Epic 同步", MessageBoxButtons.OKCancel, MessageBoxIcon.Question) != DialogResult.OK) return;
                if (!File.Exists(Path.Combine(Base, "EpicBridge.exe"))) {
                    MessageBox.Show("找不到 EpicBridge.exe，已取消迁移。");
                    return;
                }
                Registry.SetValue(@"HKEY_CURRENT_USER\Software\CouchSwitch", "EpicInSteam", 0);
                Registry.SetValue(Key, "EpicSync", 1);
                independent.Checked = true;
                migrate.Visible = false;
                await UpdateLibrary();
            };
            menu.Items.Add(migrate);
        }
        menu.Items.Add(new ToolStripSeparator());
        menu.Items.Add("同步游戏库（增量）", null, async delegate { await UpdateLibrary(true); });
        menu.Items.Add("强制全量刷新…", null, async delegate {
            if (resolving)
            {
                MessageBox.Show("上次同步还在补全资料，请完成后再试。", "SteamShelf");
                return;
            }
            if (MessageBox.Show("重新检查全部游戏、重建自动合集，并按当前开关重新查询自动译名和缺少的类型。手动指定的名称和分类会保留。继续吗？",
                "强制全量刷新", MessageBoxButtons.OKCancel, MessageBoxIcon.Question) == DialogResult.OK)
                await UpdateLibrary(true, true);
        });
        menu.Items.Add("编辑中文名和分类…", null, EditLibrary);
        var start = new ToolStripMenuItem("登录 Windows 时启动") { CheckOnClick = true };
        start.Checked = Registry.GetValue(@"HKEY_CURRENT_USER\" + RunKey, "SteamShelf", null) != null;
        start.Click += delegate {
            using (var run = Registry.CurrentUser.CreateSubKey(RunKey))
            {
                if (start.Checked) run.SetValue("SteamShelf", "\"" + Application.ExecutablePath + "\"");
                else run.DeleteValue("SteamShelf", false);
            }
        };
        menu.Items.Add(start);
        menu.Items.Add("退出并还原 Steam 界面", null, async delegate {
            exiting = true;
            if (widget != null) widget.Dispose();
            if (steamWait != null) steamWait.Unregister(null);
            if (steamState != null) steamState.Dispose();
            steamChanged.Dispose();
            menu.Enabled = false;
            await UpdateLibrary();
            tray.Dispose();
            ExitThread();
        });
        tray.Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath);
        tray.Text = "SteamShelf · 游戏库";
        tray.ContextMenuStrip = menu;
        tray.MouseClick += delegate(object sender, MouseEventArgs e) {
            if (e.Button == MouseButtons.Left) EditLibrary(sender, e);
        };
        tray.Visible = true;
        Application.Idle += FirstPass;
    }

    async void EditLibrary(object sender, EventArgs args)
    {
        if (editing || exiting) return;
        editing = true;
        try
        {
            string catalog;
            using (var timeout = new CancellationTokenSource(8000))
                catalog = await Apply("JSON.stringify(window.__steamShelf?.catalog || [])", timeout.Token);
            var games = Json.Deserialize<string[][]>(catalog);
            if (games.Length == 0) throw new IOException("等待 Steam 加载游戏库，请稍后再试。");
            using (var editor = new Editor(Titles, games))
            {
                if (editor.ShowDialog() == DialogResult.OK) await UpdateLibrary();
            }
        }
        catch (Exception ex)
        {
            MessageBox.Show(ex.Message, "SteamShelf · 无法打开游戏库", MessageBoxButtons.OK, MessageBoxIcon.Information);
        }
        finally { editing = false; }
    }

    void FirstPass(object sender, EventArgs e)
    {
        Application.Idle -= FirstPass;
        var ui = SynchronizationContext.Current;
        ListenForWidget(ui);
        ThreadPool.RegisterWaitForSingleObject(openEditor,
            delegate { ui.Post(delegate { EditLibrary(null, EventArgs.Empty); }, null); }, null, -1, false);
        ThreadPool.RegisterWaitForSingleObject(refresh,
            delegate { ui.Post(async delegate { if (!exiting) await UpdateLibrary(true); }, null); }, null, -1, false);
        if (steamState != null)
            steamWait = ThreadPool.RegisterWaitForSingleObject(steamChanged,
                delegate { ui.Post(delegate { SteamSessionChanged(); }, null); }, null, -1, false);
        SteamSessionChanged();
    }

    [DllImport("advapi32.dll")]
    static extern int RegNotifyChangeKeyValue(SafeRegistryHandle key, bool subtree, uint filter,
        SafeWaitHandle changed, bool asynchronous);

    // The renderer is recreated on Steam login. Sleep on a Windows notification
    // rather than repeatedly opening the client and rebuilding the library.
    async void SteamSessionChanged()
    {
        if (exiting) return;
        if (steamState != null)
        {
            const uint lastSet = 4;
            RegNotifyChangeKeyValue(steamState.Handle, false, lastSet, steamChanged.SafeWaitHandle, true);
            int pid = (int)steamState.GetValue("pid", 0);
            int user = (int)steamState.GetValue("ActiveUser", 0);
            if (pid == steamPid && user == steamUser) return;
            steamPid = pid;
            steamUser = user;
        }
        int version = ++session;
        attached = false;
        if (steamPid == 0 || steamUser == 0)
        {
            try { SyncEpic(); }
            catch (Exception ex) { syncStatus.Text = "Epic 同步失败 · " + ex.Message; }
            status.Text = "等待 Steam 登录";
            return;
        }
        // The registry can be ready before the Steam UI. Stop retrying on the
        // first successful load, on logout or after a bounded startup window.
        foreach (int delay in new[] {0, 2000, 4000, 8000, 16000, 30000, 60000})
        {
            if (delay != 0) await Task.Delay(delay);
            if (exiting || session != version || attached) return;
            await UpdateLibrary();
            if (attached) return;
        }
    }

    void SyncEpic()
    {
        bool legacy = Legacy();
        bool enabled = Read("EpicSync") && !legacy;
        if (watcher != null && (watcher.HasExited || !enabled))
        {
            if (!watcher.HasExited) watcher.Kill();
            watcher.Dispose();
            watcher = null;
        }
        if (enabled && watcher == null)
        {
            watcher = Process.Start(Path.Combine(Base, "EpicBridge.exe"),
                "--epic-watch " + Process.GetCurrentProcess().Id);
        }
        syncStatus.Text = legacy ? "Epic 同步由 CouchSwitch 管理" :
            enabled ? "Epic 独立同步中 · 条目变化后重启 Steam" : "已暂停独立同步";
    }

    async Task<string> UpdateLibrary(bool manual = false, bool force = false)
    {
        int version = session;
        await gate.WaitAsync();
        string epicStatus = null;
        try
        {
            if (version != session) return "failed";
            if (!exiting)
            {
                status.Text = "正在整理游戏库…";
                try
                {
                    SyncEpic();
                    if (manual && watcher != null) await CheckEpic(force);
                }
                catch (Exception ex)
                {
                    epicStatus = "epic-error";
                    syncStatus.Text = "Epic 同步失败 · " + ex.Message;
                }
            }
            string options = "null";
            if (!exiting)
            {
                var titles = Json.Deserialize<Dictionary<string, string[]>>(File.ReadAllText(Titles));
                foreach (var pair in titles)
                {
                    if (pair.Value == null || pair.Value.Length < 1 || pair.Value.Length > 2 ||
                        (String.IsNullOrWhiteSpace(pair.Value[0]) && pair.Value.Length == 1)) throw new FormatException("请检查词表条目 " + pair.Key);
                }
                options = Json.Serialize(new {
                    titles, auto = metadata.Cache, report = true, force, shortcutsChanged = manual && epicChanged,
                    chinese = Read("Chinese"), categorize = Read("Categorize"), installed = Read("Installed")
                });
            }
            using (var timeout = new CancellationTokenSource(8000))
            {
                var result = await Apply(script + "(" + options + ")", timeout.Token);
                if (version != session) return "failed";
                if (exiting || !result.StartsWith("{")) { status.Text = result; return "failed"; }
                var report = (Dictionary<string,object>)Json.DeserializeObject(result);
                attached = true;
                var delta = (Dictionary<string,object>)report["delta"];
                status.Text = report["status"] + "\n" + (force ? "全量" : "本次") + "更新 " + delta["updated"] +
                    "  ·  移除 " + delta["removed"] + "  ·  " + DateTime.Now.ToString("HH:mm:ss");
                if (manual && watcher != null && epicStatus == null)
                {
                    epicChanged = false;
                    if (diskEpic != null && !diskEpic.SetEquals(Array.ConvertAll((object[])report["epic"], x => (string)x)))
                    {
                        epicStatus = "restart";
                        syncStatus.Text = "Epic 快捷方式有变化，请重启 Steam";
                    }
                }
                if (!resolving && Read("Online")) FillMissing((object[])report["pending"], force);
                return epicStatus ?? (resolving ? "pending" : "ok");
            }
        }
        catch (HttpRequestException) { status.Text = "等待 Steam · 需要本机 CEF 调试接口"; }
        catch (OperationCanceledException) { status.Text = "连接超时，稍后重试"; }
        catch (Exception ex) { status.Text = ex.Message.Split('\n')[0]; }
        finally { gate.Release(); }
        return "failed";
    }

    async void FillMissing(object[] pending, bool force)
    {
        resolving = true;
        int version = session;
        int changed = 0;
        try
        {
            foreach (object[] row in pending)
            {
                if (exiting || version != session || !Read("Online")) break;
                if (!await metadata.Resolve((string)row[0], (bool)row[1], (bool)row[2], (bool)row[3], force)) continue;
                if (exiting || version != session) break;
                if (++changed % 10 == 0) await UpdateLibrary();
                if (row != pending[pending.Length - 1]) await Task.Delay(2000);
            }
            if (!exiting && version == session && changed % 10 != 0) await UpdateLibrary();
        }
        catch (Exception ex) { status.Text = "自动补全失败 · " + ex.Message.Split('\n')[0]; }
        finally { resolving = false; }
    }

    // Use only the local Steam UI target. No external hosts, HTTP redirects or proxies.
    static async Task<string> Apply(string expression, CancellationToken token)
    {
        Uri target = null;
        using (var http = new HttpClient(new HttpClientHandler { UseProxy = false, AllowAutoRedirect = false }))
        using (var result = await http.GetAsync("http://127.0.0.1:8080/json/list", token))
        {
            result.EnsureSuccessStatusCode();
            var pages = Json.Deserialize<Dictionary<string,object>[]>(await result.Content.ReadAsStringAsync());
            foreach (var page in pages)
            {
                if ((string)page["title"] != "SharedJSContext" ||
                    !((string)page["url"]).StartsWith("https://steamloopback.host/", StringComparison.Ordinal)) continue;
                Uri ws;
                if (Uri.TryCreate((string)page["webSocketDebuggerUrl"], UriKind.Absolute, out ws)
                    && ws.Scheme == "ws" && ws.Host == "127.0.0.1" && ws.Port == 8080
                    && ws.AbsolutePath.StartsWith("/devtools/page/", StringComparison.Ordinal))
                    target = ws;
            }
        }
        if (target == null) return "等待 Steam 加载游戏库";
        using (var socket = new ClientWebSocket())
        {
            socket.Options.Proxy = null;
            await socket.ConnectAsync(target, token);
            string request = Json.Serialize(new {
                id = 1, method = "Runtime.evaluate",
                @params = new { expression, returnByValue = true, awaitPromise = true }
            });
            await socket.SendAsync(new ArraySegment<byte>(Encoding.UTF8.GetBytes(request)), WebSocketMessageType.Text, true, token);
            var data = new byte[8192];
            for (;;)
            {
                int count = 0;
                WebSocketReceiveResult received;
                do
                {
                    if (count == data.Length)
                    {
                        if (count >= 2097152) throw new IOException("Steam 的响应过大");
                        Array.Resize(ref data, count * 2);
                    }
                    received = await socket.ReceiveAsync(new ArraySegment<byte>(data, count, data.Length - count), token);
                    if (received.MessageType != WebSocketMessageType.Text) throw new IOException("Steam 连接已关闭");
                    count += received.Count;
                } while (!received.EndOfMessage);
                var message = Json.Deserialize<Dictionary<string,object>>(Encoding.UTF8.GetString(data, 0, count));
                if (!message.ContainsKey("id")) continue;
                if (!message.ContainsKey("result")) throw new IOException("Steam 未能执行界面更新");
                var response = (Dictionary<string,object>)message["result"];
                var value = (Dictionary<string,object>)response["result"];
                if (!value.ContainsKey("value")) throw new IOException((string)value["description"]);
                return (string)value["value"];
            }
        }
    }

    [STAThread]
    static void Main(string[] args)
    {
        bool created;
        using (var open = new EventWaitHandle(false, EventResetMode.AutoReset, @"Local\SteamShelf.Open"))
        using (var refresh = new EventWaitHandle(false, EventResetMode.AutoReset, @"Local\SteamShelf.Refresh"))
        using (var mutex = new Mutex(true, @"Local\SteamShelf.Tray", out created))
        {
            if (!created) { (Array.IndexOf(args, "--refresh") >= 0 ? refresh : open).Set(); return; }
            System.Net.ServicePointManager.SecurityProtocol = System.Net.SecurityProtocolType.Tls12;
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            Application.Run(new SteamShelf(open, refresh));
        }
    }
}
