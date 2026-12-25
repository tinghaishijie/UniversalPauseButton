using System;
using System.IO;
using System.Net;
using System.Threading.Tasks;
using System.Web.Script.Serialization;

class MetadataTests
{
    static void Require(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }

    static int requests;
    static Task<string> Fetch(string url)
    {
        requests++;
        if (url.Contains("storesearch"))
            return Task.FromResult(@"{""items"":[{""id"":123,""type"":""app"",""name"":""Forest: Tales""}]}");
        if (url.Contains("appids=123"))
            return Task.FromResult(@"{""123"":{""data"":{""steam_appid"":123,""type"":""game"",""name"":""森林传说 / Forest Tales"",""genres"":[{""id"":""28""}]}}}");
        if (url.Contains("appids=124"))
            return Task.FromResult(@"{""124"":{""data"":{""steam_appid"":124,""type"":""game"",""name"":""Legend""}}}");
        if (url.Contains("wikidata"))
            return Task.FromResult(@"{""results"":{""bindings"":[{""name"":{""xml:lang"":""zh-cn"",""value"":""魔法师""}}]}}");
        if (url.Contains("mymemory"))
            return Task.FromResult(@"{""responseStatus"":200,""responseData"":{""translatedText"":""新冒险""}}");
        throw new WebException("offline");
    }

    static void Main()
    {
        var file = Path.Combine(Path.GetTempPath(), Guid.NewGuid() + ".json");
        try
        {
            var resolver = new GameMetadata(file,Fetch,id => id=="a" ? "Forest Tales" : "New Quest");
            Require(resolver.Resolve("a",true,true,true).Result, "Epic search");
            Require(resolver.Cache["a"].Name=="森林传说" && resolver.Cache["a"].Genre=="模拟经营", "Localized store data");
            Require(resolver.Resolve("124",false,true,false).Result && resolver.Cache["124"].Name=="魔法师", "Wikidata");
            Require(resolver.Resolve("b",true,true,true).Result && resolver.Cache["b"].Name=="新冒险", "Translation fallback");
            Require(resolver.Resolve("125",false,false,true).Result && resolver.Cache["125"].Genre==null, "Offline");
            int before = requests;
            var again = new GameMetadata(file,Fetch);
            Require(again.Cache["a"].Name=="森林传说", "Local cache");
            Require(!again.Resolve("125",false,false,true).Result && requests==before, "Retry delay");
            Require(!again.Resolve("not-an-id",false,true,true).Result && requests==before, "Bad Steam ID");
            Require(again.Resolve("125",false,false,true,true).Result && requests>before, "Force retries without waiting");
            var offline = new GameMetadata(file, url=>{ throw new WebException("offline"); },id=>"Forest Tales");
            Require(offline.Resolve("a",true,true,true,true).Result && offline.Cache["a"].Name=="森林传说"
                && offline.Cache["a"].Genre=="模拟经营", "Forced offline refresh keeps good data");
            Console.WriteLine("Game metadata tests passed");
        }
        finally { File.Delete(file); }
    }
}
