using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.Win32;

sealed partial class SteamShelf
{
    const string WidgetFamily = "49ea3fb1-1591-434f-99ae-afec90b1a17c_r7s8wmwn49m88";
    FileSystemWatcher widget;
    string epicStamp;
    bool epicChanged;
    HashSet<string> diskEpic;

    // The widget owns the directory. A valid request is an empty file with a
    // random token. Do not accept executable names, command lines or data paths.
    void ListenForWidget(SynchronizationContext ui)
    {
        string folder = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            "Packages", WidgetFamily, "LocalState");
        if (!Directory.Exists(folder)) return;
        try
        {
            widget = new FileSystemWatcher(folder, "steamshelf-*.request") { NotifyFilter = NotifyFilters.FileName };
            widget.Created += (s,e) => ui.Post(delegate { OnWidgetSync(folder, e.Name); }, null);
            widget.EnableRaisingEvents = true;
        }
        catch (IOException) { syncStatus.Text = "无法监听 Game Bar 同步请求"; }
        catch (UnauthorizedAccessException) { syncStatus.Text = "无法访问 Game Bar 小组件目录"; }
    }

    async void OnWidgetSync(string dir, string filename)
    {
        var match = Regex.Match(filename, @"^steamshelf-([0-9a-f]{32})\.request\z");
        if (exiting || !match.Success || !File.Exists(Path.Combine(dir, filename))) return;
        string reply = Path.Combine(dir, "steamshelf.result");
        string prefix = match.Groups[1].Value + " ";
        try
        {
            await Reply(reply, prefix + "working");
            string outcome = await UpdateLibrary(true);
            await Reply(reply, prefix + outcome);
        }
        catch (Exception ex) { status.Text = "小组件同步失败 · " + ex.Message; }
    }

    static async Task Reply(string path, string value)
    {
        for (int i = 0; ; i++)
        {
            try
            {
                File.WriteAllText(path, value, new UTF8Encoding(false));
                return;
            }
            catch (IOException) { if (i == 3) throw; }
            await Task.Delay(50);
        }
    }

    static string Stamp(params string[] paths)
    {
        var stamp = new StringBuilder();
        foreach (var path in paths)
        {
            var f = new FileInfo(path);
            stamp.Append(path).Append(':');
            if (f.Exists) stamp.Append(f.LastWriteTimeUtc.Ticks).Append(':').Append(f.Length);
            stamp.Append('|');
        }
        return stamp.ToString();
    }

    // The native watcher already responds to installations. A manual request also
    // reconciles changed files immediately, even during the watcher's debounce.
    async Task CheckEpic(bool force)
    {
        var root = Registry.GetValue(@"HKEY_CURRENT_USER\Software\Epic Games\EpicGamesLauncher","AppDataPath",null) as string;
        if (String.IsNullOrEmpty(root) || !Directory.Exists(root))
            root = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "com.epicgames.eglv2");
        string installed = Path.Combine(root,"installations.jsonl");
        if (!File.Exists(installed)) { diskEpic = null; epicStamp = null; return; }
        var steam = Registry.GetValue(@"HKEY_CURRENT_USER\Software\Valve\Steam","SteamPath",null) as string;
        if (String.IsNullOrEmpty(steam)) throw new IOException("未找到 Steam 目录");
        string shortcuts = Path.Combine(steam, "userdata", unchecked((uint)steamUser).ToString(), "config", "shortcuts.vdf");
        string catalog = Path.Combine(root,"cache","prod","catalog-cache.json");
        string stamp = Stamp(installed, catalog, shortcuts);
        if (!force && stamp == epicStamp) return;
        using (var process = Process.Start(new ProcessStartInfo(Path.Combine(Base,"EpicBridge.exe"), "--epic-sync")
            { UseShellExecute=false, CreateNoWindow=true }))
        {
            if (!await Task.Run(() => process.WaitForExit(20000))) throw new IOException("同步仍在后台运行");
            if (process.ExitCode != 0) throw new IOException("请检查 EpicBridge.log");
        }
        var items = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        if (File.Exists(shortcuts))
        {
            // Look only for our launch options. EpicBridge owns all VDF writes.
            string data = Encoding.UTF8.GetString(File.ReadAllBytes(shortcuts));
            foreach (Match m in Regex.Matches(data, @"(?i)\x01LaunchOptions\x00--epic-launch [^:\x00]+:([^:\x00]+):[^\x00]+\x00"))
                items.Add(m.Groups[1].Value);
        }
        diskEpic = items;
        epicChanged = true;
        epicStamp = Stamp(installed, catalog, shortcuts);
    }
}
