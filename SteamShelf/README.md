# SteamShelf 游戏库助手

Windows 版独立托盘工具。把新版 Epic 启动器安装的游戏同步到 Steam，给 Steam 和 Epic 游戏显示中文名，按游戏类型生成合集，让已安装的 Epic 游戏出现在大屏模式的“已安装”和“全部游戏”。

## Quick start

1. Build with `build.cmd` on 64-bit Windows with Visual Studio 2022 C++ tools and .NET Framework 4.8. Keep `SteamShelf.exe`, `EpicBridge.exe` and `titles.json` together in a permanent, writable folder. Steam shortcuts point to this copy of EpicBridge.
2. **Migrating from CouchSwitch**. Exit the old CouchSwitch without clearing its Epic checkbox. Clearing it removes managed entries and artwork. Run SteamShelf and choose **从 CouchSwitch 迁移同步** from the tray menu. Restart Steam after the shortcut targets change. Verify the new targets before replacing the old CouchSwitch executable.
3. Use **Sync game library** at the bottom of [Game Bar widget](../GameBarWidget/README.md) 1.7.6.0 or later, or run `SteamShelf.exe --refresh`. Both request incremental sync. The tray's **强制全量刷新** rebuilds automatic collections and rechecks online results while preserving manual overrides.

Epic sync is enabled by default for local Steam accounts. It uses the newer Epic launcher's installation data, writes shortcuts and artwork, and runs independently of the UI integration. The optional display features require an existing Steam CEF debugging endpoint on loopback port 8080. This endpoint is powerful. Keep it private. SteamShelf does not enable it. The integration uses undocumented Steam UI internals and may need updating after Steam changes.

Online lookup is on by default. It uses public game IDs or catalog names with Steam, Wikidata and MyMemory. Turn off **联网补全新游戏译名和类型** in the tray menu to disable these lookups. Personal title overrides live in `titles.json` and automatic metadata stays under `%LOCALAPPDATA%\SteamShelf`.

SteamShelf listens for Steam library changes while connected. It batches completed installs, removals and updates after three quiet seconds and reapplies cached names and categories. This step skips download progress, online lookups and Epic shortcut sync. Use manual sync for missing translations or if a Steam update disables the listener.

## 日常使用

将整个文件夹放在固定位置，运行 `SteamShelf.exe`。托盘图标是深蓝底的三本书。左键点击图标或再次运行程序可以打开游戏列表。右键可以分别开关中文名、分类、大屏补全和独立同步，也可勾选登录 Windows 时启动。

**自动恢复中文名**。连接 Steam 后，SteamShelf 会监听游戏库条目变化。安装、卸载或更新完成后，连续 3 秒没有新的相关变化，就合并处理受影响的游戏，按本地词表和缓存恢复中文名及分类。下载进度不会触发同步。这个过程不轮询、不联网查询，也不改动 Epic 快捷方式。如果新游戏还没有译名，或 Steam 升级后监听失效，可以手动同步。

**日常增量同步**。按 Win + G 或手柄 Xbox 键，打开 CouchSwitch 小组件，按音量控制下方的“同步游戏库”。也可以在 SteamShelf 托盘菜单选择“同步游戏库（增量）”，或运行 `SteamShelf.exe --refresh`。三个入口按当前开关一起检查 Epic 安装、Steam 和 Epic 中文名、类型合集以及大屏显示。SteamShelf 需要在运行。建议先装 CouchSwitch 小组件 1.7.6.0 或更高版本，若后装小组件，请重新启动 SteamShelf 以连接它。

首次连接当前 Steam 界面时会加载本地词表和自动结果。后续同步会比对游戏 ID、名称、可见性、标签和设置，复用未变化的结果，只有成员变化的合集才会重建。已缓存的有效译名不需要重复联网查询。游戏库没有变化时不会重写 Steam 快捷方式。中文名和分类直接生效，无需重启 Steam。新增或移除 Epic 快捷方式时，按提示重启 Steam。

**强制全量刷新**。右键 SteamShelf 托盘图标，选择“强制全量刷新…”并确认。程序会重新核对 Epic 安装，重算所有游戏的名称和类型，重建自动合集。开启联网补全时，它还会重新查询依赖联网数据的条目，跳过失败重试等待时间。查询失败会保留上次可用的结果。预置词表、手动指定的名称和分类、已有封面及个人合集都会保留。

SteamShelf 启动、Steam 重新登录或切换账号时会加载一次。程序使用 Windows 的通知识别登录变化。若 Steam 正在启动，会在启动阶段有限次重试，加载完成后停止。空闲时没有定时扫描。修改设置、保存编辑或本次联网补全返回结果时会更新显示。

- **改名和分类**。搜索原名、中文名、平台或类型，双击蓝色列修改，再点“保存并刷新”。指定分类留空时，程序按 Steam 热门标签的先后顺序推荐一种类型。无匹配时归到“其他游戏”。已安装的 Epic 游戏还会进入“Epic 游戏”合集。个人合集和隐藏状态保持不变，Steam 自己的“未分类”仍按它的规则计算。
- **新增游戏**。刷新时整理当前账号可见的游戏，包含未安装的 Steam 游戏。新游戏先按 Steam 标签分类。遇到缺少中文名或类型的游戏，会在后台逐个查询并分批刷新显示。Epic 游戏还会进入“Epic 游戏”合集。手动设置始终优先。
- **联网补全**。默认开启，可以从托盘菜单关闭。优先按 AppID 查询 Steam 简体中文商店。商店仍用外文名时按同一 AppID 查 Wikidata，最后尝试 MyMemory 机器翻译。Epic 游戏用启动器目录里的商品名搜索 Steam 商店，仅采用唯一同名匹配的游戏资料。商店类型用于补充标签不足的游戏。查询只使用公开游戏 ID 或商品名，不上传账号、个人快捷方式名称和自定义分类。
- **缺少资料时**。网络不可用、商店没有收录或服务限流时，保留能取得的信息，缺少的名称沿用原名，缺少的类型暂归“其他游戏”。间隔 30 分钟后，下次刷新时再尝试。自动结果保存在 `%LOCALAPPDATA%\SteamShelf\automatic.json`。机器翻译、社区译名和类型可能不准确，可在游戏列表中修正。
- **本地词表**。仓库提供 [示例词表](titles.example.json)。运行时的 `titles.json` 以 Steam AppID 或 Epic 商品 ID 为键，每行数组依次保存中文名和可选的指定分类。编辑器保存时会留下 `titles.json.bak`。升级时保留自己的词表。
- **显示的范围**。中文名、排序、自动合集和大屏补全只在本机 Steam 界面生效，不改商店、游戏文件或云端合集。右键选择“退出并还原 Steam 界面”可以恢复原来的显示。强制结束进程时显示会保留到 Steam 界面重载，或重新运行 SteamShelf 后正常退出。Steam 自己的手柄兼容性、隐藏等筛选仍然生效。
- **运行环境**。需要 64 位 Windows、.NET Framework 4.8。显示增强依赖 Steam 桌面客户端已启用的本机 CEF 调试接口（127.0.0.1 的 8080 端口）。只连接 Steam 的 SharedJSContext。程序不会启用该接口或修改 Steam 客户端文件。调试接口有较高权限，请勿对外开放。Steam 更新后内部接口可能变化。连接失败时查看托盘提示，独立 Epic 同步仍可工作。

## Epic 同步与迁移

`EpicBridge.exe` 通过 Windows 文件变更通知跟踪新版 Epic Games Launcher 的 `com.epicgames.eglv2` 安装记录，独立于手动整理功能。缺少的封面会尝试从 Epic 下载。同步作用于本机 Steam 的账号目录，沿用原有的非 Steam 快捷方式 ID。新增或删除 Epic 快捷方式后，若 Steam 已在运行，通常需完全退出并重新打开 Steam 才会重新读入列表。已有条目改名、分类和大屏补全无需重启。启动游戏时必须保留该程序及原路径。

新版 CouchSwitch 已移除 Epic 同步和启动功能。已经迁移过的电脑直接使用 SteamShelf 即可。若旧版的同步开关仍处于开启状态，SteamShelf 暂停独立同步以避免重复写入。请先退出 CouchSwitch，保留旧版的同步勾选，然后右键 SteamShelf 图标，选择“从 CouchSwitch 迁移同步”。直接在旧软件中取消勾选会由旧版移除已有条目和封面。

暂停独立同步或退出程序会保留已同步的快捷方式。要清除这些条目和对应的封面，先退出两个同步程序和 Steam，然后在本目录运行 `.\EpicBridge.exe --epic-remove`。此操作也会移除用同一启动参数导入的旧版条目。上次修改前的快捷方式备份在各账号的 `config\shortcuts.vdf.couchswitch.bak`，不含图片。

独立同步日志在 `%LOCALAPPDATA%\SteamShelf\EpicBridge.log`。命令行支持 `--epic-check` 只读检查、`--epic-sync` 单次同步和 `--epic-watch` 持续同步。请避免在旧版同步运行时手动执行写入命令。

## 源码构建与测试

在仓库的 SteamShelf 目录用 Visual Studio 2022 C++ 工具链构建。首次构建会把本目录的 `titles.json` 复制到 `bin`，没有本地词表时使用示例词表。再次构建会保留 `bin` 中已有的词表。请将两个可执行文件和运行时词表放在可写的固定目录。界面测试还需要 Node.js 18 或更高版本。

```powershell
.\build.cmd
node .\Library.test.js
& "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319\csc.exe" /codepage:65001 /nologo /r:System.Net.Http.dll /r:Microsoft.VisualBasic.dll /r:System.Web.Extensions.dll /out:bin\MetadataTests.exe GameMetadata.cs GameMetadata.test.cs
.\bin\MetadataTests.exe
powershell -NoProfile -ExecutionPolicy Bypass -File .\Epic.Smoke.ps1
```

测试使用模拟 Steam 界面与临时目录，不启动真实游戏。
