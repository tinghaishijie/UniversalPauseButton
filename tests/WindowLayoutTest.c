// Launch from a Developer Command Prompt in the repo:
// cl /nologo /utf-8 tests\WindowLayoutTest.c user32.lib shell32.lib advapi32.lib
// Only our own invisible test window is moved. Never enumerate the user's windows.
#include <Windows.h>
#include <assert.h>
#include <stdio.h>
static int Passes;
static HWND FakeSteam;
static HWND Front;
static int Commands;
static BOOL WINAPI RecordCommand(HWND Window, UINT Message, WPARAM Command, LPARAM Param)
{
	assert(Window == FakeSteam && Message == WM_SYSCOMMAND && !Param);
	assert(Commands < 2 && Command == (Commands ? SC_MAXIMIZE : SC_RESTORE));
	Commands++;
	return TRUE;
}
static HWND WINAPI FindTestWindow(LPCWSTR Class, LPCWSTR Title)
{
	return(!wcscmp(Class, L"SDL_app") && !wcscmp(Title, L"Steam") ? FakeSteam : NULL);
}
static BOOL WINAPI EmptyDesktop(WNDENUMPROC Callback, LPARAM Arg)
{
	(void)Callback; (void)Arg;
	Passes++;
	return TRUE;
}
#define EnumWindows EmptyDesktop
#define FindWindowW FindTestWindow
#define GetForegroundWindow() Front
#define IsZoomed(Window) ((Window) == FakeSteam)
#define PostMessageW RecordCommand
#include "../WindowLayout.c"
#undef PostMessageW
#undef IsZoomed
#undef GetForegroundWindow
#undef FindWindowW
#undef EnumWindows
static int Screen;
static BOOL Streaming;
BOOL StreamPending(void) { return Streaming; }
BOOL TvStreamHookIsSet(void) { return FALSE; }
BOOL XboxModeQuery(void) { return FALSE; }
int DisplayFakeMode(void) { return -1; }
int DisplayCurrentTarget(const TV_CONFIG* Tv) { (void)Tv; return Screen; }
void TvLog(const wchar_t* Format, ...) { (void)Format; }

static int Cases;
static void Expect(RECT Got, RECT Want)
{
	assert(EqualRect(&Got, &Want));
	Cases++;
}

// Use a private registry root for option persistence. This never changes
// CouchSwitch's settings in the account running the test.
static void TestOptions(void)
{
	wchar_t Path[100];
	swprintf_s(Path, _countof(Path), L"Software\\CouchSwitchLayoutTest-%lu", GetCurrentProcessId());
	HKEY Root;
	DWORD New;
	assert(!RegCreateKeyExW(HKEY_CURRENT_USER, Path, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &Root, &New));
	assert(New == REG_CREATED_NEW_KEY);
	assert(!RegOverridePredefKey(HKEY_CURRENT_USER,Root));
	WindowLayoutInit();
	assert(Options.Enabled && Options.Borderless && !*Options.Exclude && !Options.RefreshGameBar);
	OPTIONS Edited = { 1, 0, L"Game One.exe\r\nExample.exe" };
	Edited.RefreshGameBar = 1;
	assert(!SaveOptions(&Edited));
	WindowLayoutInit();
	assert(Options.RefreshGameBar);
	assert(Options.Enabled && !Options.Borderless && !wcscmp(Options.Exclude, Edited.Exclude));
	Edited.Enabled = FALSE;
	assert(!SaveOptions(&Edited));
	WindowLayoutInit();
	assert(!Options.Enabled);
	assert(!RegOverridePredefKey(HKEY_CURRENT_USER,NULL));
	RegCloseKey(Root);
	assert(!RegDeleteTreeW(HKEY_CURRENT_USER,Path));
}

int main(void)
{
	TestOptions();
	// These checks are pure: no process handles are opened and no overlay is closed.
	BAR_CHANGE Change = { 0 };
	Change.Before = 144;
	Change.Pid = 123;
	assert(SameScaleHost(&Change,123,192));
	assert(!SameScaleHost(&Change,123,144));
	assert(!SameScaleHost(&Change,124,192));
	assert(!SameScaleHost(&Change,123,0));
	Change.Before = 192;
	assert(SameScaleHost(&Change,123,144));
	assert(!NoPins(""));
	assert(!NoPins("{\"v\":3,\"pin\":[],\"settingsStorage\":{\"a\":{\"pinned\":false}}}"));
	assert(!NoPins("{\"v\":2,\"pin\":[1],\"settingsStorage\":{\"a\":{\"pinned\":false}}}"));
	assert(!NoPins("{\"v\":2,\"pin\":[],\"settingsStorage\":{\"a\":{\"pinned\":false},\"b\":{\"pinned\":true}}}"));
	assert(NoPins("{\"v\":2,\"pin\":[],\"settingsStorage\":{\"a\":{\"pinned\":false}}}"));
	SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	Options.RefreshGameBar = FALSE;
	Options.Enabled = Options.Borderless = TRUE;
	RECT Tv = {0,0,3840,2160}, Tablet = {0,0,2560,1600}, Work = {0,0,2560,1520};
	RECT In = {80,100,880,700}, Outside = {2600,1150,3400,1750};
	RECT Clipped = {1760,920,2560,1520};
	ITEM Now = { 0 }, Prior = { 0 }, Saved = { 0 };
	Now.Monitor.rcMonitor = Tablet;
	Now.Monitor.rcWork = Work;
	Now.Kind = NORMAL;
	Now.Resizable = TRUE;
	Now.Visible = In;
	Expect(Desired(&Now, NULL, NULL, FALSE), In);
	Now.Visible = Outside;
	Expect(Desired(&Now, NULL, NULL, FALSE), Clipped);
	Now.Visible = Tv;
	Expect(Desired(&Now, NULL, NULL, FALSE), Work);
	Now.Resizable = FALSE;
	Expect(Desired(&Now, NULL, NULL, FALSE), Tv);
	Now.Kind = DIALOG;
	Now.Visible = Outside;
	Expect(Desired(&Now, NULL, NULL, FALSE), Clipped);
	Now.Visible = (RECT){2200,80,2800,900};
	Expect(Desired(&Now, NULL, NULL, FALSE), Now.Visible);
	Now.Kind = MAXIMIZED;
	Now.Visible = Tv;
	Expect(Desired(&Now, NULL, NULL, FALSE), Work);
	Now.Client = Now.Visible = Tablet;
	Now.Kind = ClassifyBounds(&Now, WS_OVERLAPPEDWINDOW, FALSE, TRUE);
	assert(Now.Kind == MAXIMIZED);
	Expect(Desired(&Now, NULL, NULL, FALSE), Work);
	Now.Kind = ClassifyBounds(&Now, WS_POPUP, FALSE, FALSE);
	assert(Now.Kind == FULL);
	Expect(Desired(&Now, NULL, NULL, FALSE), Tablet);
	Now.Monitor.rcMonitor = Now.Client = Now.Visible = Tv;
	Now.Monitor.rcWork = (RECT){0,0,3840,2088};
	// Actual captionless maximized desktop window, after the taskbar returned.
	Now.Kind = ClassifyBounds(&Now, 0x15070000L, FALSE, TRUE);
	assert(Now.Kind == MAXIMIZED);
	assert(ClassifyBounds(&Now, WS_POPUP | WS_VISIBLE, FALSE, TRUE) == FULL);
	Expect(Desired(&Now, NULL, NULL, FALSE), (RECT){0,0,3840,2088});
	Now.Monitor.rcWork = (RECT){72,0,3840,2160};
	Expect(Desired(&Now, NULL, NULL, FALSE), (RECT){72,0,3840,2160});
	Now.Monitor.rcMonitor = Tablet;
	Now.Monitor.rcWork = Work;

	// The real oversized TV rectangle previously observed on a Y700.
	Now.Kind = POPUP;
	Now.Visible = Now.Client = (RECT){-640,-280,3200,1880};
	Prior.Kind = FULL;
	Prior.Client = Tv;
	Expect(Desired(&Now, &Prior, NULL, FALSE), Tablet);
	Expect(Desired(&Now, NULL, NULL, FALSE), Now.Visible);
	Expect(Desired(&Now, &Prior, NULL, TRUE), Now.Visible);
	Options.Borderless = FALSE;
	Expect(Desired(&Now, &Prior, NULL, FALSE), Now.Visible);
	Options.Borderless = TRUE;
	Now.Visible = Now.Client = In;
	Expect(Desired(&Now, &Prior, NULL, FALSE), In);
	Prior.Client = Tablet;
	Now.Monitor.rcMonitor = Now.Monitor.rcWork = Tv;
	Now.Visible = Now.Client = Tablet;
	Expect(Desired(&Now, &Prior, NULL, FALSE), Tv);
	RECT Secondary = {-3040,-90,0,1814};
	Now.Monitor.rcMonitor = Now.Monitor.rcWork = Secondary;
	Expect(Desired(&Now, &Prior, NULL, FALSE), Secondary);
	Expect(Constrain(In, Secondary, TRUE), (RECT){-800,100,0,700});
	assert(NearRect(&In, &(RECT){79,102,880,701}));
	assert(!NearRect(&In, &Outside));

	// Round trip. Restore only the same living window on the original desktop.
	Saved.Kind = NORMAL;
	Saved.Monitor.rcMonitor = Saved.Monitor.rcWork = Tv;
	Saved.Visible = Outside;
	Saved.Resizable = TRUE;
	Now = Saved;
	Now.Visible = Clipped;
	Expect(Desired(&Now, NULL, &Saved, FALSE), Outside);
	Now.Resizable = FALSE;
	Now.Visible = (RECT){0,0,350,200};
	Expect(Desired(&Now, NULL, &Saved, FALSE), (RECT){2600,1150,2950,1350});
	Now.Monitor.rcMonitor = Tablet; Now.Monitor.rcWork = Work;
	Expect(Desired(&Now, NULL, &Saved, FALSE), Now.Visible);
	History[0].Count = 1;
	History[0].Items[0] = Saved;
	assert(Lookup(&History[0], &Now));
	Now.Pid++;
	assert(!Lookup(&History[0], &Now));
	Now = Saved; Now.Created.dwLowDateTime++;
	assert(!Lookup(&History[0], &Now));

	wcscpy_s(Options.Exclude, MAX_EXCLUSIONS, L" Game One.exe\r\nApp.exe, XYZ.EXE; Test.exe ");
	assert(Excluded(L"game one.EXE", L"game") && Excluded(L"Test.exe", L"test"));
	assert(!Excluded(L"MyApp.exe", L"standard"));
	assert(Excluded(L"GameBar.exe", L"app") && Excluded(L"LosslessScaling.exe", L"app"));
	assert(Excluded(L"explorer.exe", L"Shell_TrayWnd") && !Excluded(L"explorer.exe", L"CabinetWClass"));
	assert(Excluded(L"SteamWebHelper.exe", L"SDL_app"));
	assert(SteamDesktop(L"SteamWebHelper.exe", L"SDL_app", L"Steam"));
	assert(!SteamDesktop(L"SteamWebHelper.exe", L"SDL_app", L"Steam Big Picture Mode"));
	assert(!SteamDesktop(L"SteamWebHelper.exe", L"SDL_app", L"Steam 大屏幕模式"));
	assert(!SteamDesktop(L"SteamWebHelper.exe", L"Chrome_WidgetWin_1", L"Steam"));
	assert(!SteamDesktop(L"Game.exe", L"SDL_app", L"Steam"));
	wcscpy_s(Options.Exclude, MAX_EXCLUSIONS, L"STEAM.exe");
	assert(!SteamDesktop(L"steamwebhelper.exe", L"SDL_app", L"Steam"));
	wcscpy_s(Options.Exclude, MAX_EXCLUSIONS, L"SteamWebHelper.exe");
	assert(!SteamDesktop(L"steamwebhelper.exe", L"SDL_app", L"Steam"));
	Options.Exclude[0] = 0;
	assert(!NameInList(L" \r\n ; , ", L"Test.exe"));

	HWND Before = GetForegroundWindow();
	HWND W = CreateWindowExW(0,L"STATIC",L"",WS_OVERLAPPEDWINDOW,30,30,500,400,
		NULL,NULL,GetModuleHandleW(NULL),NULL);
	assert(W && !IsWindowVisible(W));
	assert(!VisibleApp(W,&Now,VISIBLE_APP));
	Now.Window = W;
	assert(GetWindowRect(W,&Now.Frame));
	Now.Visible = Now.Frame;
	InflateRect(&Now.Visible,-8,-8);
	assert(Place(&Now, In));
	RECT Actual;
	assert(GetWindowRect(W,&Actual));
	Expect(Actual,(RECT){72,92,888,708});
	assert(!IsWindowVisible(W) && GetForegroundWindow() == Before);
	// Simulate the wake where Edge was already running, Windows briefly
	// lost the monitor, and the browser only appeared after the first pass.
	Wake.Resumed = 100000;
	Wake.Wall.dwLowDateTime = 42;
	Wake.Armed = TRUE;
	assert(!WakeEligible(105000)); // no display event
	Wake.Changed = 100900;
	assert(!WakeEligible(103000) && WakeEligible(103500) && WakeEligible(200000));
	assert(!WakeEligible(221000)); // expired
	Now.Edge = Now.Resizable = TRUE;
	Now.Created.dwLowDateTime = 40;
	Now.Kind = MAXIMIZED;
	assert(EdgeCandidate(&Now,TRUE));
	assert(!EdgeCandidate(&Now,FALSE));
	Now.Kind = FULL;
	assert(!EdgeCandidate(&Now,TRUE)); // F11
	Now.Kind = MAXIMIZED;
	Now.Created.dwLowDateTime = 45;
	assert(!EdgeCandidate(&Now,TRUE)); // new browser process
	Now.Created.dwLowDateTime = 40;
	Now.Edge = FALSE;
	assert(!EdgeCandidate(&Now,TRUE));
	assert(GetWindowRect(W,&Now.Frame));
	Now.Visible = Now.Monitor.rcWork = Now.Frame;
	assert(ReflowEdge(&Now));
	assert(GetWindowRect(W,&Actual));
	Expect(Actual,Now.Frame);
	assert(!IsWindowVisible(W) && GetForegroundWindow() == Before);
	WindowLayoutPower(W,FALSE);
	assert(!Wake.Armed);
	WindowLayoutPower(W,TRUE);
	assert(Wake.Armed && !Wake.Changed);
	// An obsolete timer cannot apply a stale layout during rapid switches.
	TV_CONFIG Config = { 0 };
	FakeSteam = W;
	Screen = DISPLAY_TARGET_TV;
	WindowLayoutMessage(W, WM_LAYOUT_BEFORE, &Config);
	assert(From == 1 && Preparing && Passes == 1 && !Wake.Armed);
	Screen = DISPLAY_TARGET_VIRTUAL;
	assert(ScreenSlot(&Config) == -1);
	Screen = DISPLAY_TARGET_MONITOR;
	WindowLayoutMessage(W, WM_DISPLAYCHANGE, &Config);
	WindowLayoutMessage(W, WM_LAYOUT_AFTER, &Config);
	assert(!Steam.Window); // cancelled or unavailable, no stable notification
	WindowLayoutMessage(W, WM_TIMER, &Config);
	assert(!Preparing && !Round && Passes == 1);
	WindowLayoutMessage(W, WM_LAYOUT_BEFORE, &Config);
	assert(From == 0 && Passes == 2);
	Screen = DISPLAY_TARGET_TV;
	WindowLayoutMessage(W, WM_LAYOUT_AFTER, &Config);
	for (int i=0; i<4; i++)
	{
		if (i<3) Due = 1;
		WindowLayoutMessage(W, WM_TIMER, &Config);
	}
	assert(Passes == 5 && !Due && !Explicit);
	Options.Enabled = FALSE;
	WindowLayoutMessage(W, WM_LAYOUT_BEFORE, &Config);
	WindowLayoutMessage(W, WM_DISPLAYCHANGE, &Config);
	assert(!Due && Passes == 5);
	Options.Enabled = TRUE;
	Now.Window = W;
	Now.Kind = MAXIMIZED;
	assert(!ReflowSteam(&Now)); // background
	Front = FakeSteam;
	Now.Kind = NORMAL;
	assert(!ReflowSteam(&Now));
	Now.Kind = MAXIMIZED;
	assert(ReflowSteam(&Now) && Commands == 2);
	Front = NULL;
	for (int i = 0; i < 3; i++)
	{
		Screen = DISPLAY_TARGET_TV;
		WindowLayoutMessage(W, WM_LAYOUT_BEFORE, &Config);
		assert(!Steam.Window);
		Screen = DISPLAY_TARGET_MONITOR;
		WindowLayoutMessage(W, WM_DESK_SETTLED, &Config);
		assert(Steam.Window == W && !Preparing);
		Streaming = i == 1;
		WindowLayoutMessage(W, LAYOUT_STEAM_TIMER, &Config);
		assert(!IsWindowVisible(W));
		if (Streaming) assert(!Steam.Window);
		else assert(Steam.Window == W); // hidden, wait for foreground
	}
	WindowLayoutPower(W, FALSE);
	assert(!Steam.Window);
	assert(Commands == 2);
	DestroyWindow(W);
	printf("PASS: %d rectangle cases, exclusions, window identity, inactive placement, rapid switches, idle, Game Bar, Edge wake and Steam desktop reflow\n", Cases);
	return 0;
}
