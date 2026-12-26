// node Library.test.js — no Steam instance or network needed.
const assert = require("node:assert/strict");
const fs = require("node:fs");
const vm = require("node:vm");
const source = fs.readFileSync(__dirname + "/Library.js", "utf8");
const symbol = Symbol("mobx administration");
let notifications = 0, detailReads = 0;
class Signal {
    observers_ = new Set();
    reportChanged() { notifications++; }
}
function computed(obj, map) {
    const values_ = new Map();
    obj[symbol] = {values_};
    for (const [key, derivation] of Object.entries(map)) {
        const node = {derivation, observers_:new Set()};
        values_.set(key, node);
        Object.defineProperty(obj, key, {get: () => node.derivation.call(obj)});
    }
}
const game = (appid, name, tags, shortcut = false) => ({
    appid, display_name:name, sort_as:name, GetStoreTags: () => new Set(tags),
    BIsShortcut: () => shortcut, local_per_client_data:{installed:true},
    [symbol]:{values_:new Map([["mru_index", new Signal()]])}
});
const native = game(255710,"Cities: Skylines",[4328]);
native.has_custom_sort_as = true;
const epic = game(4000000000,"Sky Garden",[],true);
const tool = game(4000000001,"My app",[],true);
const hidden = game(999001,"Hidden game",[19]);
const unknown = game(500,"New release",[9]);
const list = [native,epic,tool,hidden,unknown];
class Collection {
    constructor(id,displayName) { Object.assign(this, {id,displayName}); }
    SetApps(ids) { this.apps = new Set(ids); }
    get visibleApps() { return list.filter(a => this.apps.has(a.appid) && store.BIsVisible(a)); }
}
const local = new Collection("local-install","已安装");
local.SetApps([native.appid,hidden.appid]);
const apps = {GetAppOverviewByAppID:id => list.find(a => a.appid === id)};
computed(apps, {allApps:() => list});
const store = {
    BIsVisible:a => a !== hidden,
    GetCollectionForAppType:() => ({allApps:list}),
    GetCollection(id) {
        return id === "local-install" ? this.localGamesCollection : this.recentAppCollectionMap.get(id);
    }
};
const personal = {id:"user",displayName:"我的游戏"};
computed(store, {localGamesCollection:()=>local, allGamesCollection:()=>local,
    userCollections:()=>[personal], recentAppCollectionMap:()=>new Map()});
const window = {appStore:apps,collectionStore:store,appDetailsStore:{
    RequestAppDetails:async id => {
        detailReads++;
        return {strLaunchOptions:id === epic.appid ?
            "--epic-launch ns:gardenitem:app" : "my --epic-launch x:y:z"};
    }
}};
// Manual mode must not install a refresh or rollback timer in the renderer.
const apply = vm.runInNewContext(source, {window});
const config = {titles:{255710:["城市：天际线"], gardenitem:["天空花园","动作冒险"]},
    chinese:true,categorize:true,installed:true};
(async () => {
    try {
        assert.match(await apply(config), /待补中文名 1/);
        assert.equal(native.display_name, "城市：天际线");
        assert.equal(native.sort_as, "Cities: Skylines");
        assert.equal(epic.display_name, "天空花园");
        assert.equal(tool.display_name, "My app");
        assert.deepEqual(store.localGamesCollection.visibleApps,[native,epic]);
        assert.equal(store.userCollections[0],personal);
        const categories = store.userCollections.slice(1);
        assert.equal(categories.length,4);
        for (const c of categories) {
            assert.equal(store.GetCollection(c.id),c);
            assert.ok(!c.apps.has(tool.appid) && !c.apps.has(hidden.appid));
        }
        assert.ok(categories.find(c=>c.displayName==="策略与卡牌").apps.has(unknown.appid));
        const before = window.__steamShelf;
        assert.ok(before.refreshedAt > 0);
        const originalRow = before.records.get(native.appid);
        const originalGroup = before.extra.get("模拟经营");
        const reads = detailReads, changes = notifications;
        await apply(config);
        assert.equal(window.__steamShelf,before);
        assert.equal(detailReads,reads);
        assert.equal(notifications,changes);
        assert.equal(before.delta.updated + before.delta.removed + before.delta.collections,0);
        // Games arriving after startup are queued without sending any personal name.
        const added = game(413150, "Stardew Valley", []);
        const newEpic = game(4000000002, "Private name", [], true);
        list.push(added, newEpic);
        assert.equal(window.__steamShelf.catalog.some(row=>row[0]==="413150"),false);
        assert.equal(added.display_name,"Stardew Valley");
        const originalDetails = window.appDetailsStore.RequestAppDetails;
        window.appDetailsStore.RequestAppDetails = async id => id === newEpic.appid ?
            {strLaunchOptions:"--epic-launch ns:controlitem:control"} : originalDetails(id);
        const report = JSON.parse(await apply({...config,report:true}));
        assert.equal(report.delta.updated,2);
        assert.equal(before.records.get(native.appid),originalRow);
        assert.equal(before.extra.get("模拟经营"),originalGroup);
        assert.deepEqual(report.pending, [["500",false,true,false],["413150",false,true,true],["controlitem",true,true,true]]);
        const auto = {"413150":{Name:"星露谷物语",Genre:"模拟经营"},controlitem:{Name:"控制",Genre:"动作冒险"}};
        await apply({...config,auto});
        assert.equal(before.delta.updated,2);
        assert.equal(added.display_name,"星露谷物语");
        assert.equal(newEpic.display_name,"控制");
        assert.ok(store.userCollections.find(c=>c.displayName==="模拟经营").apps.has(added.appid));
        assert.ok(store.userCollections.find(c=>c.displayName==="动作冒险").apps.has(newEpic.appid));
        assert.ok(store.localGamesCollection.apps.has(newEpic.appid));
        await apply({...config,auto,titles:{...config.titles,413150:["我的星露谷","我的分类"]}});
        assert.equal(before.delta.updated,1);
        assert.equal(added.display_name,"我的星露谷");
        assert.ok(store.userCollections.find(c=>c.displayName==="我的分类").apps.has(added.appid));
        const forced = JSON.parse(await apply({...config,auto,force:true,report:true}));
        assert.equal(forced.delta.updated,list.length-1);
        assert.ok(forced.pending.some(r=>r[0]==="413150" && r[2] && r[3]));
        assert.notEqual(window.__steamShelf.records.get(native.appid),originalRow);
        assert.equal(native.display_name,"城市：天际线");
        assert.equal(store.userCollections[0],personal);
        const again = JSON.parse(await apply({...config,auto,report:true}));
        assert.equal(again.delta.updated,0);
        assert.ok(!again.pending.some(r=>r[0]==="413150"));
        list.splice(-2);
        await apply(config);
        assert.equal(window.__steamShelf.delta.removed,2);
        assert.equal(window.__steamShelf.delta.updated,0);
        assert.equal(added.display_name,"Stardew Valley");
        assert.equal(newEpic.display_name,"Private name");
        epic.local_per_client_data.installed = false;
        assert.deepEqual(store.localGamesCollection.visibleApps,[native]);
        await apply({...config,chinese:false,categorize:false,installed:false});
        assert.equal(native.display_name, "Cities: Skylines");
        assert.equal(store.userCollections.length,1);
        assert.equal(store.localGamesCollection,local);
        await apply(config);
    } finally {
        await apply(null);
    }
    assert.equal(window.__steamShelf,undefined);
    assert.equal(store.localGamesCollection,local);
    assert.deepEqual(store.userCollections,[personal]);
    assert.equal(epic.display_name,"Sky Garden");
    assert.equal(native.display_name,"Cities: Skylines");
    // Steam can initially give us lightweight overviews for most or all games.
    // The first game in the list need not have any MobX fields.
    for (const item of list) item[symbol].values_.delete("mru_index");
    unknown[symbol].values_.set("mru_index", new Signal());
    await apply(config);
    assert.equal(native.display_name,"城市：天际线");
    await apply(null);
    unknown[symbol].values_.delete("mru_index");
    apps[symbol].values_.set("m_mapApps", new Signal());
    await apply(config);
    assert.equal(native.display_name,"城市：天际线");
    await apply(null);
    apps[symbol].values_.delete("m_mapApps");
    await assert.rejects(apply(config), /不兼容/);
    assert.equal(window.__steamShelf,undefined);
    assert.equal(native.display_name,"Cities: Skylines");
    console.log("SteamShelf library tests passed");
})();
