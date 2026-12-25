using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading.Tasks;
using System.Web.Script.Serialization;
using Microsoft.Win32;

sealed class GameMetadata
{
    public sealed class Info
    {
        public string Name;
        public string Genre;
        public DateTime RetryAfter;
    }

    static readonly HttpClient Http = new HttpClient {
        Timeout = TimeSpan.FromSeconds(7), MaxResponseContentBufferSize = 4 * 1024 * 1024
    };
    readonly Func<string, Task<string>> fetch;
    readonly Func<string, string> epicTitle;
    readonly string file;
    readonly JavaScriptSerializer json = new JavaScriptSerializer { MaxJsonLength = 32 * 1024 * 1024 };
    public readonly Dictionary<string, Info> Cache;
    static readonly Regex Han = new Regex(@"[\u3400-\u9fff]");
    static readonly Regex Id = new Regex(@"^[1-9][0-9]{0,9}$");

    public GameMetadata(string path, Func<string, Task<string>> get = null, Func<string,string> epic = null)
    {
        file = path;
        fetch = get ?? Download;
        epicTitle = epic ?? EpicTitle;
        Cache = new Dictionary<string, Info>();
        if (!File.Exists(path)) return;
        try
        {
            var data = json.Deserialize<Dictionary<string,Info>>(File.ReadAllText(path));
            if (data != null) foreach (var item in data)
                if (item.Value != null) Cache[item.Key] = item.Value;
        }
        catch (Exception) { /* A cache miss can always be filled again. */ }
    }

    static async Task<string> Download(string url)
    {
        using (var request = new HttpRequestMessage(HttpMethod.Get, url))
        {
            request.Headers.UserAgent.ParseAdd("SteamShelf/1.1 (Windows game library)");
            using (var response = await Http.SendAsync(request).ConfigureAwait(false))
            {
                response.EnsureSuccessStatusCode();
                return Encoding.UTF8.GetString(await response.Content.ReadAsByteArrayAsync().ConfigureAwait(false));
            }
        }
    }

    static object Field(object obj, string name)
    {
        object value;
        var dict = obj as Dictionary<string,object>;
        return dict != null && dict.TryGetValue(name, out value) ? value : null;
    }

    static object[] Rows(object data) { return data as object[] ?? new object[0]; }

    async Task<object> Get(string url)
    {
        try { return json.DeserializeObject(await fetch(url).ConfigureAwait(false)); }
        catch (Exception) { return null; } // Offline, rate limited, or an unexpected response.
    }

    // Only public catalog names are used for searches, never user-edited shortcut text.
    string EpicTitle(string itemId)
    {
        var dir = Registry.GetValue(@"HKEY_CURRENT_USER\Software\Epic Games\EpicGamesLauncher", "AppDataPath", null) as string;
        var fallback = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "com.epicgames.eglv2");
        foreach (var folder in new[] {dir, fallback})
        {
            if (String.IsNullOrEmpty(folder)) continue;
            var path = Path.Combine(folder,"cache","prod","catalog-cache.json");
            if (!File.Exists(path)) continue;
            var entries = Field(json.DeserializeObject(File.ReadAllText(path)), "items") as Dictionary<string,object>;
            if (entries == null) continue;
            foreach (var row in entries.Values)
            {
                var item = Field(row, "item");
                if (String.Equals(Field(item,"id") as string, itemId, StringComparison.OrdinalIgnoreCase))
                    return Field(item,"title") as string;
            }
        }
        return null;
    }

    static string Normalize(string title)
    {
        return Regex.Replace((title ?? "").ToLowerInvariant(), @"[^\p{L}\p{Nd}]", "");
    }

    async Task<string> FindSteamId(string title)
    {
        var data = await Get("https://store.steampowered.com/api/storesearch/?l=english&cc=us&term=" + Uri.EscapeDataString(title));
        var matches = Rows(Field(data,"items")).Where(item => Field(item,"type") as string == "app" &&
            Normalize(Field(item,"name") as string) == Normalize(title)).ToList();
        return matches.Count == 1 ? Convert.ToString(Field(matches[0],"id")) : null;
    }

    static string Chinese(string text)
    {
        if (String.IsNullOrWhiteSpace(text) || text.Length > 180 || !Han.IsMatch(text) ||
            text.IndexOfAny(new[] {'<','>','\r','\n'}) >= 0) return null;
        var pieces = Regex.Split(text, @"\s+[/|]\s+");
        return pieces.First(part => Han.IsMatch(part)).Trim(' ', '《', '》');
    }

    static string Genre(object data)
    {
        // Steam store genre ids differ from community tag ids.
        var ids = Rows(Field(data, "genres")).Select(g => Convert.ToString(Field(g, "id"))).ToArray();
        if (ids.Contains("9") || ids.Contains("18")) return "竞速与体育";
        if (ids.Contains("2")) return "策略与卡牌";
        if (ids.Contains("28")) return "模拟经营";
        if (ids.Contains("3")) return "角色扮演";
        if (ids.Contains("1") || ids.Contains("25")) return "动作冒险";
        if (ids.Contains("4")) return "剧情与休闲";
        return null;
    }

    async Task<string> Wikidata(string id)
    {
        string query = "SELECT ?name WHERE { ?game wdt:P1733 \"" + id +
            "\" ; rdfs:label ?name . FILTER(lang(?name) IN (\"zh-cn\",\"zh-hans\",\"zh\")) } LIMIT 6";
        var result = await Get("https://query.wikidata.org/sparql?format=json&query=" + Uri.EscapeDataString(query));
        var labels = Rows(Field(Field(result,"results"),"bindings")).Select(r => Field(r,"name")).ToList();
        foreach (var lang in new[] {"zh-cn","zh-hans","zh"})
        {
            foreach (var label in labels)
            {
                if (Field(label,"xml:lang") as string != lang) continue;
                string name = Chinese(Field(label,"value") as string);
                if (name != null) return Microsoft.VisualBasic.Strings.StrConv(name, Microsoft.VisualBasic.VbStrConv.SimplifiedChinese, 2052);
            }
        }
        return null;
    }

    async Task<string> Translate(string title)
    {
        if (String.IsNullOrWhiteSpace(title) || title.Length > 160) return null;
        string lang = Regex.IsMatch(title, @"[\u3040-\u30ff]") ? "ja" :
                      Regex.IsMatch(title, @"[\uac00-\ud7af]") ? "ko" : "en";
        var response = await Get("https://api.mymemory.translated.net/get?langpair=" + lang +
            "%7Czh-CN&q=" + Uri.EscapeDataString(title));
        if (Convert.ToString(Field(response,"responseStatus")) != "200") return null;
        return Chinese(WebUtility.HtmlDecode(Field(Field(response,"responseData"),"translatedText") as string));
    }

    // Serialized by the tray worker. Retry misses later without blocking UI refreshes.
    public async Task<bool> Resolve(string key, bool epic, bool needName, bool needGenre, bool force = false)
    {
        if (!Regex.IsMatch(key, @"^[A-Za-z0-9_-]{1,80}$") || (!epic && !Id.IsMatch(key))) return false;
        Info old;
        if (Cache.TryGetValue(key, out old) && !force && old.RetryAfter > DateTime.UtcNow) return false;
        var info = old == null ? new Info() : new Info {Name=old.Name, Genre=old.Genre};
        if (force && needName) info.Name = null;
        if (force && needGenre) info.Genre = null;
        try
        {
            string title = epic ? epicTitle(key) : null;
            string id = epic ? (String.IsNullOrWhiteSpace(title) ? null : await FindSteamId(title)) : key;
            if (needName && epic) info.Name = Chinese(title);
            if (id != null && Id.IsMatch(id))
            {
                var result = await Get("https://store.steampowered.com/api/appdetails?appids=" + id + "&l=schinese&cc=cn");
                var data = Field(Field(result,id),"data");
                if (Convert.ToString(Field(data,"steam_appid")) == id && Field(data,"type") as string == "game")
                {
                    title = Field(data,"name") as string ?? title;
                    info.Genre = Genre(data) ?? info.Genre;
                    if (needName) info.Name = Chinese(title) ?? info.Name;
                }
                if (needName && info.Name == null) info.Name = await Wikidata(id);
            }
            if (needName && info.Name == null) info.Name = await Translate(title);
        }
        catch (Exception) { /* The launcher may be updating its catalog. */ }
        bool incomplete = (needName && info.Name == null) || (needGenre && info.Genre == null);
        // Never throw away the last usable result on a failed forced refresh.
        if (old != null)
        {
            info.Name = info.Name ?? old.Name;
            info.Genre = info.Genre ?? old.Genre;
        }
        info.RetryAfter = incomplete ? DateTime.UtcNow.AddMinutes(30) : DateTime.UtcNow;
        Cache[key] = info;
        Directory.CreateDirectory(Path.GetDirectoryName(file));
        File.WriteAllText(file + ".tmp", json.Serialize(Cache), new UTF8Encoding(false));
        if (File.Exists(file)) File.Replace(file + ".tmp", file, null);
        else File.Move(file + ".tmp", file);
        return true;
    }
}
