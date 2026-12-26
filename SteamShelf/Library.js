// Executed only in Steam's SharedJSContext. All changes live in this renderer.
(async function steamShelf(config, changedIds) {
    const key = "__steamShelf";
    if (!config) {
        window[key]?.stop();
        return "已还原 Steam 界面";
    }
    const { appStore: apps, collectionStore: store, appDetailsStore: details } = window;
    let games = store?.GetCollectionForAppType(1)?.allApps;
    if (!apps || !games?.length || !details) throw Error("等待 Steam 加载游戏库");
    // A previous tray build can leave an older renderer state without a listener.
    if (window[key]?.store !== store || !window[key]?.options || config.force) window[key]?.stop();
    const previous = window[key];

    // A shortcut's name and executable can both change. Identify the launcher by its options.
    let epic, shortcuts;
    if (changedIds) {
        // Native Steam events never need shortcut details or network lookups.
        epic = previous.epic;
        shortcuts = previous.shortcuts;
        games = games.filter(a => changedIds.has(a.appid));
    } else {
        epic = new Map();
        const shortcutGames = games.filter(a => a.BIsShortcut());
        const items = await Promise.all(shortcutGames.map(async a => {
            const old = previous?.shortcuts.get(a);
            if (old !== undefined && !config.shortcutsChanged) return old;
            const d = await details.RequestAppDetails(a.appid);
            const match = /^--epic-launch [^:\s]+:([^:\s]+):[^:\s]+$/.exec(d?.strLaunchOptions);
            return match?.[1] || null;
        }));
        items.forEach((item, i) => { if (item) epic.set(shortcutGames[i].appid, item); });
        shortcuts = new Map(shortcutGames.map((a,i) => [a,items[i]]));
        if (store !== window.collectionStore) throw Error("Steam 正在切换账号");
        // Steam may have replaced a game while we awaited shortcut details.
        games = store.GetCollectionForAppType(1).allApps;
    }

    const rules = [
        ["竞速与体育", [699,701,1644,4102,37799]],
        ["策略与卡牌", [9,1676,1741,4364,14139,1666,9271,32322,791774,1091588]],
        ["模拟经营", [4328,220585,255534,12472,7332,599,1643,87918,10235]],
        ["生存与恐怖", [1662,1667,3978,1100689,1721]],
        ["射击", [1663,1774,3814,353880,176981,620519,1199779]],
        ["解谜与平台", [1664,5537,1698,1625,1628]],
        ["角色扮演", [122,4231,4434,4474,21725,17305,1754]],
        ["动作冒险", [29482,1646,1743,6506,3955,4106,4158,42804]],
        ["剧情与休闲", [3799,9551,5900,6426,597]]
    ];
    function genre(tags) {
        for (const t of tags.slice(0, 6)) {
            const rule = rules.find(([, ids]) => ids.includes(t));
            if (rule) return rule[0];
        }
        if (tags.includes(19) || tags.includes(21)) return "动作冒险";
        return tags.includes(1742) ? "剧情与休闲" : "其他游戏";
    }

    // Compare cheap inputs by AppID. Reuse the original row and its classification
    // even when Steam changes the order of the overview list.
    const records = changedIds ? new Map(previous.records) : new Map();
    if (changedIds) for (const id of changedIds) records.delete(id);
    const changed = [], removed = [];
    for (const a of games) {
        const id = a.appid;
        if (a.BIsShortcut() && !epic.has(id)) continue;
        const k = String(epic.get(id) || id);
        const entry = config.titles[k], cached = config.auto?.[k];
        const old = previous?.records.get(id);
        const translated = old?.a === a && old.applied && old.title === a.display_name;
        const original = translated ? old.original : a.display_name;
        const visible = store.BIsVisible(a);
        const tags = Array.from(a.GetStoreTags?.() || []);
        const installed = !!a.local_per_client_data?.installed;
        const stamp = JSON.stringify([k, original, visible, installed, tags, entry, cached?.Name, cached?.Genre,
            config.chinese, config.categorize, a.has_custom_sort_as]);
        if (old?.a === a && stamp === old.stamp && (!old.applied || translated)) {
            records.set(id, old);
            continue;
        }
        const localized = /[\u3400-\u9fff]/.test(original);
        const title = entry?.[0] || (localized ? original : cached?.Name);
        const suggested = genre(tags);
        const autoGenre = suggested === "其他游戏" && cached?.Genre ? cached.Genre : suggested;
        const queryName = config.chinese && !entry?.[0] && !localized;
        const queryGenre = config.categorize && !entry?.[1] && suggested === "其他游戏";
        const needName = queryName && !title;
        const needGenre = queryGenre && !cached?.Genre;
        const row = {
            a, stamp, original, title, visible, installed, applied: !!(config.chinese && title && title !== original),
            labels: visible && config.categorize ? [...new Set([
                ...(epic.has(id) ? ["Epic 游戏"] : []), entry?.[1] || autoGenre
            ])] : [],
            catalog: [k, epic.has(id) ? "Epic" : "Steam", original, autoGenre, title || ""],
            pending: visible && (needName || needGenre) ? [k, epic.has(id), needName, needGenre] : null,
            full: visible && (queryName || queryGenre) ? [k, epic.has(id), queryName, queryGenre] : null
        };
        records.set(id, row);
        changed.push(row);
        if (old) removed.push(old);
    }
    let deleted = 0;
    if (previous) for (const [id, old] of previous.records) {
        if (!records.has(id)) { removed.push(old); deleted++; }
    }
    const state = previous || createState();
    const dirty = new Set();
    function group(label) {
        if (!state.groups.has(label)) state.groups.set(label, new Set());
        return state.groups.get(label);
    }
    try {
        for (const old of removed) {
            restore(old);
            for (const label of old.labels) {
                if (records.get(old.a.appid)?.labels.includes(label)) continue;
                group(label).delete(old.a.appid);
                dirty.add(label);
            }
        }
        for (const row of changed) {
            if (row.applied) {
                row.sort = row.a.sort_as;
                row.a.display_name = row.title;
                if (!row.a.has_custom_sort_as) row.a.sort_as = row.title;
            }
            for (const label of row.labels) {
                const ids = group(label);
                if (!ids.has(row.a.appid)) { ids.add(row.a.appid); dirty.add(label); }
            }
        }
        // Replace only collections whose membership changed. User collections never
        // enter this map, even when they have the same display name as one of ours.
        for (const label of dirty) {
            const ids = group(label);
            if (!ids.size) { state.extra.delete(label); state.groups.delete(label); continue; }
            const suffix = Array.from(label, ch => ch.codePointAt(0).toString(16)).join("-");
            state.extra.set(label, state.collection("steamshelf-" + suffix, label, [...ids]));
        }
        const redraw = changed.length || deleted || state.installed !== config.installed;
        state.installed = config.installed;
        state.epic = epic;
        state.shortcuts = shortcuts;
        if (!changedIds) state.options = {...config, force:false, report:false, shortcutsChanged:false};
        state.records = records;
        state.catalog = [];
        const pending = [];
        for (const row of records.values()) {
            if (row.visible) state.catalog.push(row.catalog);
            const task = config.force ? row.full : row.pending;
            if (task) pending.push(task);
        }
        state.pending = pending;
        state.delta = {updated: changed.length, removed: deleted, collections: dirty.size};
        window[key] = state;
        if (redraw) state.notify();
        state.refreshedAt = Date.now();
        const local = store.GetCollection("local-install").visibleApps;
        const installed = local.filter(a => epic.has(a.appid)).length;
        const missing = pending.filter(r => r[2]).length;
        const status = "可见游戏 " + state.catalog.length + " 款  ·  自动合集 " + state.extra.size + " 个\n" +
            "已安装中的 Epic 游戏 " + installed + " / " + epic.size +
            (missing ? "\n待补中文名 " + missing + " 款" : "");
        return config.report ? JSON.stringify({status, pending, epic:[...epic.values()], delta:state.delta}) : status;
    } catch (error) {
        for (const row of changed) restore(row);
        state.stop();
        throw error;
    }

    function restore(row) {
        if (!row.applied) return;
        if (row.a.display_name === row.title) row.a.display_name = row.original;
        if (row.a.sort_as === row.title && row.sort !== undefined) row.a.sort_as = row.sort;
    }

    function createState() {
        // Steam exposes bound, non-configurable collection getters. Wrap their MobX
        // computations instead of replacing the app type, storage map or the client files.
        function value(object, name) {
            const symbol = Object.getOwnPropertySymbols(object).find(s => s.description === "mobx administration");
            return object[symbol]?.values_?.get(name);
        }
        const sample = store.GetCollection("local-install");
        // Steam can supply lightweight game overviews until their details are
        // loaded. Use a store observable, or any hydrated game on older clients.
        function signalSource() {
            const map = value(apps, "m_mapApps");
            if (typeof map?.reportChanged === "function") return map;
            for (const game of games) {
                const index = value(game, "mru_index");
                if (typeof index?.reportChanged === "function") return index;
            }
        }
        const observable = signalSource();
        const computed = ["localGamesCollection","allGamesCollection","userCollections","recentAppCollectionMap"]
            .map(k => value(store,k));
        const refresh = [value(apps,"allApps"), ...computed];
        if (!sample?.SetApps || !observable ||
            refresh.some(v => typeof v?.derivation !== "function" || !v.observers_)) {
            throw Error("当前 Steam 版本不兼容，未应用修改");
        }
        // Send one batched invalidation to existing observers, including an open library.
        function notify() {
            const signal = new observable.constructor(0, x => x, "SteamShelf");
            for (const v of refresh) signal.observers_.add(v);
            signal.reportChanged();
            signal.observers_.clear();
        }
        function collection(id, label, ids) {
            const c = new sample.constructor(id, label);
            c.SetApps(ids);
            return c;
        }
        const undo = [];
        const data = {
            store, notify, collection, groups:new Map(), extra:new Map(), records:new Map(),
            stop() {
                for (const row of data.records.values()) restore(row);
                for (const fn of undo.reverse()) fn();
                if (window[key] === data) delete window[key];
                notify();
            }
        };
        function includeEpic(base, installed) {
            if (!data.installed || !base) return base;
            const ids = new Set(base.apps);
            for (const id of data.epic.keys()) {
                const a = apps.GetAppOverviewByAppID(id);
                if (a && (!installed || a.local_per_client_data?.installed) && store.BIsVisible(a)) ids.add(id);
            }
            return ids.size === base.apps.size ? base : collection(base.id, base.displayName, [...ids]);
        }
        const transforms = [
            c => includeEpic(c, true),
            c => includeEpic(c, false),
            list => [...list.filter(c => c.id !== "uncategorized"),
                ...[...data.extra.values()].sort((a,b) => a.displayName.localeCompare(b.displayName,"zh-CN")),
                ...list.filter(c => c.id === "uncategorized")],
            map => new Map([...map, ...[...data.extra.values()].map(c => [c.id, c])])
        ];
        computed.forEach((v, i) => {
            const original = v.derivation;
            const wrap = function () { return transforms[i](original.call(this)); };
            undo.push(() => { if (v.derivation === wrap) v.derivation = original; });
            v.derivation = wrap;
        });
        // Steam publishes both replacement objects and in-place changes here.
        // Keep its handler intact and coalesce completed changes into one batch.
        const original = store.OnAppOverviewChange;
        const own = Object.getOwnPropertyDescriptor(store, "OnAppOverviewChange");
        if (typeof original === "function" && (own ? own.writable : Object.isExtensible(store))) {
            const queued = new Set(), busy = new Set();
            let timer;
            function flush() {
                timer = undefined;
                if (!queued.size || window[key] !== data || window.collectionStore !== store ||
                    window.appStore !== apps) return;
                const ids = new Set(queued);
                queued.clear();
                steamShelf(data.options, ids).catch(error => console.warn("SteamShelf", error));
            }
            function enqueue(changes = [], deleted = []) {
                let schedule = false;
                for (const a of changes) {
                    const id = a.appid, row = data.records.get(id);
                    if (a.BIsShortcut() || (!row && a.app_type !== 1)) continue;
                    const local = a.local_per_client_data;
                    // Uninstalling, installing, validating, updating, downloading.
                    if ([2,3,5,6,7].includes(local?.display_status)) {
                        busy.add(id);
                        queued.delete(id);
                        continue;
                    }
                    if (busy.delete(id) || !row || row.a !== a || row.installed !== !!local?.installed ||
                        (row.applied && row.title !== a.display_name)) {
                        queued.add(id);
                        schedule = true;
                    }
                }
                for (const id of deleted) {
                    busy.delete(id);
                    if (!data.records.has(id) || data.epic.has(id)) continue;
                    queued.add(id);
                    schedule = true;
                }
                if (schedule) {
                    clearTimeout(timer);
                    timer = setTimeout(flush, 3000);
                }
            }
            function onChange(changes, deleted) {
                const result = original.apply(this, arguments);
                try { enqueue(changes, deleted); }
                catch (error) { console.warn("SteamShelf", error); }
                return result;
            }
            store.OnAppOverviewChange = onChange;
            undo.push(() => {
                clearTimeout(timer);
                queued.clear();
                busy.clear();
                if (store.OnAppOverviewChange !== onChange) return;
                if (own) store.OnAppOverviewChange = original;
                else delete store.OnAppOverviewChange;
            });
        }
        return data;
    }
})
