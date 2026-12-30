// Window placement during display transitions. History is local to this login
// and to this instance of the tray app. Never start an app or change focus.
#include <Windows.h>
#include <dwmapi.h>
#include <shellscalingapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include "Display.h"
#include "MonitorReturn.h"
#include "Settings.h"
#include "Stream.h"
#include "WindowLayout.h"

#pragma comment(lib, "dwmapi.lib")
#pragma warning(disable:4820)

#define LAYOUT_KEY L"Software\\CouchSwitch"
#define MAX_SAVED_WINDOWS 256
#define MAX_EXCLUSIONS 1024
#define EDGE_TOLERANCE 3

typedef struct {
	DWORD Enabled, Borderless;
	wchar_t Exclude[MAX_EXCLUSIONS];
	DWORD RefreshGameBar;
} OPTIONS;

typedef enum { NORMAL, MAXIMIZED, FULL, DIALOG, POPUP } KIND;
typedef struct {
	HWND Window;
	DWORD Pid, Tid;
	ATOM Class;
	FILETIME Created;
	KIND Kind;
	BOOL Resizable, Edge;
	RECT Frame;     // Win32 window bounds, including invisible resizing edges
	RECT Visible;   // visible DWM frame in physical pixels
	RECT Client;
	MONITORINFOEXW Monitor;
} ITEM;
typedef struct {
	UINT Count;
	ITEM Items[MAX_SAVED_WINDOWS];
} LAYOUT;
typedef struct {
	const LAYOUT* Source;
	const LAYOUT* Saved;
	LAYOUT* Capture;
	UINT Eligible, Excluded, Changed, Failed;
	BOOL Exclusive, Preview, IncludeCloaked, ForegroundOnly;
} PASS;

static OPTIONS Options;
static void GameBarEvent(HWND Receiver, UINT Message);
static const wchar_t* RefreshOverlay(DWORD ExpectedPid);
static LAYOUT History[2];  // desk and TV
static int From = -1;
static int DeferredFrom = -1, DeferredTo = -1;
static BOOL Checked[MAX_SAVED_WINDOWS];
static BOOL Preparing, Explicit;
static UINT Round;
static ULONGLONG Due;

static BOOL TestMode(void)
{
	return(DisplayFakeMode() >= 0 || GetEnvironmentVariableW(L"COUCHSWITCH_TV_TEST_REGISTRY", NULL, 0) ||
		GetEnvironmentVariableW(L"COUCHSWITCH_FAKE_STREAM", NULL, 0) ||
		GetEnvironmentVariableW(L"COUCHSWITCH_TEST_LS", NULL, 0));
}

static BOOL NameInList(const wchar_t* Names, const wchar_t* Base)
{
	const size_t Length = wcslen(Base);
	while (*Names)
	{
		Names += wcsspn(Names, L";,\r\n \t");
		const wchar_t* End = Names + wcscspn(Names, L";,\r\n");
		const wchar_t* Last = End;
		while (Last > Names && (Last[-1] == L' ' || Last[-1] == L'\t')) --Last;
		if ((size_t)(Last - Names) == Length && !_wcsnicmp(Names, Base, Length)) return(TRUE);
		Names = End;
	}
	return(FALSE);
}

static BOOL Excluded(const wchar_t* Base, const wchar_t* Class)
{
	static const wchar_t Builtin[] =
		L"CouchSwitch.exe;CouchSwitch.Widget.exe;LosslessScaling.exe;sunshine.exe;steamwebhelper.exe;"
		L"steam.exe;GameOverlayUI.exe;GameBar.exe;GameBarFTServer.exe;XboxGameBarWidgets.exe;"
		L"GameBarElevatedFT_Alias.exe;GameBarPresenceWriter.exe;ShellExperienceHost.exe;"
		L"StartMenuExperienceHost.exe;ShellHost.exe;SearchHost.exe;TextInputHost.exe;"
		L"LockApp.exe;Widgets.exe;WidgetService.exe;SystemSettingsBroker.exe;dwm.exe;"
		L"RTSS.exe;RadeonSoftware.exe;NVIDIA Overlay.exe;Overwolf.exe;Magnify.exe;osk.exe;TabTip.exe";
	static const wchar_t Special[] =
		L"Shell_TrayWnd;Shell_SecondaryTrayWnd;Progman;WorkerW;Windows.UI.Core.CoreWindow;"
		L"tooltips_class32;#32768;IME;MSCTFIME UI;LosslessScaling;TaskListThumbnailWnd;XamlExplorerHostIslandWindow";
	if (!_wcsicmp(Base, L"explorer.exe") && _wcsicmp(Class, L"CabinetWClass") &&
		_wcsicmp(Class, L"ExploreWClass") && _wcsicmp(Class, L"#32770")) return(TRUE);
	return(NameInList(Builtin, Base) || NameInList(Special, Class) || NameInList(Options.Exclude, Base));
}

static BOOL NearRect(const RECT* A, const RECT* B)
{
	return(labs(A->left - B->left) <= EDGE_TOLERANCE && labs(A->right - B->right) <= EDGE_TOLERANCE &&
		labs(A->top - B->top) <= EDGE_TOLERANCE && labs(A->bottom - B->bottom) <= EDGE_TOLERANCE);
}

static LONG Width(RECT R) { return R.right - R.left; }
static LONG Height(RECT R) { return R.bottom - R.top; }

// Move only the offending axes. A fixed-size dialog can be larger than the
// work area: leave its contents intact and keep its title bar accessible.
static RECT Constrain(RECT R, RECT Work, BOOL Resize)
{
	if (Resize)
	{
		if (Width(R) > Width(Work)) R.right = R.left + Width(Work);
		if (Height(R) > Height(Work)) R.bottom = R.top + Height(Work);
	}
	LONG X = max(Work.left, min(R.left, Work.right - Width(R)));
	LONG Y = max(Work.top, min(R.top, Work.bottom - Height(R)));
	OffsetRect(&R, X - R.left, Y - R.top);
	return(R);
}

static BOOL SameWindow(const ITEM* A, const ITEM* B)
{
	return(A->Window == B->Window && A->Pid == B->Pid && A->Tid == B->Tid &&
		A->Class == B->Class && !CompareFileTime(&A->Created, &B->Created));
}

static const ITEM* Lookup(const LAYOUT* Layout, const ITEM* Now)
{
	if (Layout)
		for (UINT i = 0; i < Layout->Count; i++)
			if (SameWindow(&Layout->Items[i], Now)) return(&Layout->Items[i]);
	return(NULL);
}

static KIND ClassifyBounds(const ITEM* Item, LONG Style, BOOL Dialog, BOOL Zoomed)
{
	BOOL Borderless = (Style & WS_CAPTION) != WS_CAPTION;
	BOOL CoversScreen = NearRect(&Item->Client, &Item->Monitor.rcMonitor) &&
		NearRect(&Item->Client, &Item->Visible);
	if (Dialog) return DIALOG;
	// On leaving Xbox Mode a maximized Chromium window can still occupy
	// the full monitor. Its window state wins over the stale rectangle.
	// Frameless Electron windows can omit WS_CAPTION even when zoomed.
	// Native borderless fullscreen popups keep their separate policy.
	if (Zoomed && (!Borderless || !(Style & WS_POPUP))) return MAXIMIZED;
	if (CoversScreen) return FULL;
	if (Zoomed) return MAXIMIZED;
	if (Borderless || ((Style & WS_POPUP) && NearRect(&Item->Client, &Item->Visible))) return POPUP;
	return NORMAL;
}

// Steam stays out of ordinary layout history. Only the desktop client
// has this combination of process, class and exact (non-Big Picture) title.
static BOOL SteamExcluded(void)
{
	return(NameInList(Options.Exclude, L"steamwebhelper.exe") || NameInList(Options.Exclude, L"steam.exe"));
}

static BOOL SteamDesktop(const wchar_t* Base, const wchar_t* Class, const wchar_t* Title)
{
	return(!_wcsicmp(Base, L"steamwebhelper.exe") && !wcscmp(Class, L"SDL_app") &&
		!wcscmp(Title, L"Steam") && !SteamExcluded());
}

typedef enum { VISIBLE_APP, INCLUDE_CLOAKED, STEAM_DESKTOP } APP_FILTER;

static BOOL VisibleApp(HWND Window, ITEM* Item, APP_FILTER Filter)
{
	if (!IsWindowVisible(Window) || IsIconic(Window) || IsHungAppWindow(Window) ||
		Window == GetDesktopWindow() || Window == GetShellWindow()) return(FALSE);
	LONG Style = GetWindowLongW(Window, GWL_STYLE);
	LONG Ex = GetWindowLongW(Window, GWL_EXSTYLE);
	if ((Style & WS_CHILD) || (Ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT |
		WS_EX_TOPMOST | WS_EX_LAYERED))) return(FALSE);
	DWORD Cloaked = 0;
	// Xbox Mode cloaks other apps. Record their geometry, but never move
	// them until they are actually visible on the new screen.
	if (SUCCEEDED(DwmGetWindowAttribute(Window, DWMWA_CLOAKED, &Cloaked, sizeof(Cloaked))) && Cloaked &&
		!(Filter == INCLUDE_CLOAKED && Cloaked == DWM_CLOAKED_SHELL)) return(FALSE);
	wchar_t Class[128];
	if (!GetClassNameW(Window, Class, _countof(Class))) return(FALSE);
	BOOL Dialog = !wcscmp(Class, L"#32770") || (Ex & WS_EX_DLGMODALFRAME);
	if (!Dialog && GetWindow(Window, GW_OWNER)) return(FALSE);
	Item->Window = Window;
	Item->Class = (ATOM)GetClassLongPtrW(Window, GCW_ATOM);
	Item->Tid = GetWindowThreadProcessId(Window, &Item->Pid);
	if (!Item->Tid || !Item->Pid || Item->Pid == GetCurrentProcessId()) return(FALSE);
	GUITHREADINFO Gui = { sizeof(Gui) };
	if (GetGUIThreadInfo(Item->Tid, &Gui) && (Gui.flags & GUI_INMOVESIZE)) return(FALSE);
	HANDLE Process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, Item->Pid);
	if (!Process) return(FALSE);
	wchar_t Path[1024];
	DWORD Size = _countof(Path);
	FILETIME Exit, Kernel, User;
	BOOL Known = QueryFullProcessImageNameW(Process, 0, Path, &Size) &&
		GetProcessTimes(Process, &Item->Created, &Exit, &Kernel, &User);
	CloseHandle(Process);
	if (!Known) return(FALSE);
	const wchar_t* Base = wcsrchr(Path, L'\\');
	Base = Base ? Base + 1 : Path;
	if (Filter == STEAM_DESKTOP)
	{
		wchar_t Title[32];
		if (!GetWindowTextW(Window, Title, _countof(Title)) || !SteamDesktop(Base, Class, Title))
			return(FALSE);
	}
	else if (Excluded(Base, Class)) return(FALSE);
	// F11, video and picture-in-picture windows must retain their own mode.
	Item->Edge = !_wcsicmp(Base, L"msedge.exe") && !wcscmp(Class, L"Chrome_WidgetWin_1") &&
		(Style & WS_CAPTION) == WS_CAPTION && !(Style & WS_POPUP);
	if (!GetWindowRect(Window, &Item->Frame) || IsRectEmpty(&Item->Frame) ||
		!GetClientRect(Window, &Item->Client) || IsRectEmpty(&Item->Client)) return(FALSE);
	SetLastError(ERROR_SUCCESS);
	if (!MapWindowPoints(Window, NULL, (POINT*)&Item->Client, 2) && GetLastError()) return(FALSE);
	if (FAILED(DwmGetWindowAttribute(Window, DWMWA_EXTENDED_FRAME_BOUNDS, &Item->Visible, sizeof(RECT))) ||
		IsRectEmpty(&Item->Visible)) Item->Visible = Item->Frame;
	Item->Monitor.cbSize = sizeof(Item->Monitor);
	if (!GetMonitorInfoW(MonitorFromWindow(Window, MONITOR_DEFAULTTONEAREST), (MONITORINFO*)&Item->Monitor))
		return(FALSE);
	Item->Resizable = (Style & WS_THICKFRAME) != 0;
	Item->Kind = ClassifyBounds(Item, Style, Dialog, IsZoomed(Window));
	return(TRUE);
}

// All rectangles here are in screen coordinates. Only replay a position on
// its original monitor, and only if the application is still windowed.
static RECT Desired(const ITEM* Now, const ITEM* Prior, const ITEM* Saved, BOOL Exclusive)
{
	RECT Work = Now->Monitor.rcWork;
	RECT Screen = Now->Monitor.rcMonitor;
	RECT R = Now->Visible;
	if (IsRectEmpty(&Work) || IsRectEmpty(&Screen) || Now->Kind == FULL) return R;
	if (Now->Kind == POPUP)
	{
		// Unknown popups could be menus, overlays or games. Require evidence
		// of real borderless fullscreen on the screen we just left.
		if (!Options.Borderless || Exclusive || !Prior || Prior->Kind != FULL ||
			!NearRect(&Now->Client, &Now->Visible)) return R;
		if (labs(Width(Now->Client) - Width(Prior->Client)) > EDGE_TOLERANCE ||
			labs(Height(Now->Client) - Height(Prior->Client)) > EDGE_TOLERANCE) return R;
		return Screen;
	}
	if (Now->Kind == MAXIMIZED) return Work;
	if (Now->Kind == DIALOG)
	{
		RECT Part;
		// Leave partially visible prompts in place if their title is reachable.
		if (IntersectRect(&Part, &R, &Work) && Width(Part) >= 80 && Height(Part) >= 32 &&
			R.top >= Work.top && R.top + 32 <= Work.bottom) return R;
		return Constrain(R, Work, FALSE);
	}
	if (Saved && Saved->Kind == NORMAL &&
		EqualRect(&Saved->Monitor.rcMonitor, &Screen) &&
		!_wcsicmp(Saved->Monitor.szDevice, Now->Monitor.szDevice))
	{
		if (Now->Resizable && Saved->Resizable) R = Saved->Visible;
		else OffsetRect(&R, Saved->Visible.left - R.left, Saved->Visible.top - R.top);
	}
	return Constrain(R, Work, Now->Resizable);
}

// If Windows moved a window to the primary display while the other
// monitor was disconnected, look up the original monitor on return.
static BOOL CALLBACK FindPrevious(HMONITOR Monitor, HDC Dc, LPRECT Rect, LPARAM Param)
{
	UNREFERENCED_PARAMETER(Dc);
	UNREFERENCED_PARAMETER(Rect);
	MONITORINFOEXW* Wanted = (MONITORINFOEXW*)Param;
	MONITORINFOEXW Found = { 0 };
	Found.cbSize = sizeof(Found);
	if (GetMonitorInfoW(Monitor, (MONITORINFO*)&Found) &&
		!_wcsicmp(Found.szDevice, Wanted->szDevice) && EqualRect(&Found.rcMonitor, &Wanted->rcMonitor))
	{
		*Wanted = Found;
		return(FALSE);
	}
	return(TRUE);
}

static BOOL Place(const ITEM* Now, RECT Target)
{
	// Compensate for invisible resize borders. Never activate, unminimize,
	// change z order, or synchronously wait on another app's UI thread.
	LONG W = Width(Target) + Width(Now->Frame) - Width(Now->Visible);
	LONG H = Height(Target) + Height(Now->Frame) - Height(Now->Visible);
	UINT Flags = SWP_ASYNCWINDOWPOS | SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER;
	if (Now->Kind == MAXIMIZED) Flags |= SWP_FRAMECHANGED;
	if (W == Width(Now->Frame) && H == Height(Now->Frame)) Flags |= SWP_NOSIZE;
	return(W > 0 && H > 0 && SetWindowPos(Now->Window, NULL,
		Target.left + Now->Frame.left - Now->Visible.left,
		Target.top + Now->Frame.top - Now->Visible.top, W, H, Flags));
}

static BOOL CALLBACK Scan(HWND Window, LPARAM Param)
{
	PASS* Pass = (PASS*)Param;
	ITEM Now = { 0 };
	if ((Pass->Exclusive && Window == GetForegroundWindow()) ||
		!VisibleApp(Window, &Now, Pass->IncludeCloaked ? INCLUDE_CLOAKED : VISIBLE_APP))
	{
		Pass->Excluded++;
		return(TRUE);
	}
	Pass->Eligible++;
	if (Pass->Preview && (Now.Kind == FULL || Now.Kind == MAXIMIZED || Window == GetForegroundWindow()))
	{
		wchar_t Class[80] = L"";
		GetClassNameW(Window, Class, _countof(Class));
		TvLog(L"Window layout preview: %sclass %s, foreground %d, zoomed %d, style %08lx, kind %d, DPI %u, "
			L"frame [%ld,%ld,%ld,%ld], visible [%ld,%ld,%ld,%ld], client [%ld,%ld,%ld,%ld], work [%ld,%ld,%ld,%ld].",
			Now.Edge ? L"Edge " : L"", Class, Window == GetForegroundWindow(), IsZoomed(Window), GetWindowLongW(Window, GWL_STYLE), (int)Now.Kind, GetDpiForWindow(Window),
			Now.Frame.left, Now.Frame.top, Now.Frame.right, Now.Frame.bottom,
			Now.Visible.left, Now.Visible.top, Now.Visible.right, Now.Visible.bottom,
			Now.Client.left, Now.Client.top, Now.Client.right, Now.Client.bottom,
			Now.Monitor.rcWork.left, Now.Monitor.rcWork.top, Now.Monitor.rcWork.right, Now.Monitor.rcWork.bottom);
	}
	if (Pass->Capture)
	{
		if (Pass->Capture->Count < MAX_SAVED_WINDOWS)
			Pass->Capture->Items[Pass->Capture->Count++] = Now;
		return(TRUE);
	}
	const ITEM* Prior = Lookup(Pass->Source, &Now);
	if (Pass->ForegroundOnly && !Prior) return(TRUE);
	if (Prior)
	{
		size_t Index = (size_t)(Prior - Pass->Source->Items);
		if (Pass->ForegroundOnly && Checked[Index]) return(TRUE);
		Checked[Index] = TRUE;
	}
	const ITEM* Saved = Lookup(Pass->Saved, &Now);
	if (Saved && Saved->Kind == NORMAL && Now.Kind == NORMAL &&
		_wcsicmp(Now.Monitor.szDevice, Saved->Monitor.szDevice))
	{
		MONITORINFOEXW Previous = Saved->Monitor;
		Previous.cbSize = 0;
		EnumDisplayMonitors(NULL, NULL, FindPrevious, (LPARAM)&Previous);
		if (Previous.cbSize) Now.Monitor = Previous;
	}
	RECT Target = Desired(&Now, Prior, Saved, Pass->Exclusive);
	if (NearRect(&Target, &Now.Visible)) return(TRUE);
	if (Pass->Preview) { Pass->Changed++; return(TRUE); }
	DWORD Pid;
	if (GetWindowThreadProcessId(Window, &Pid) != Now.Tid || Pid != Now.Pid ||
		!IsWindowVisible(Window) || IsIconic(Window)) return(TRUE);
	if (Place(&Now, Target))
	{
		Pass->Changed++;
		if (Now.Kind == MAXIMIZED)
			TvLog(L"Window layout: maximized window (PID %lu) [%ld,%ld,%ld,%ld] -> work area [%ld,%ld,%ld,%ld].",
				Now.Pid, Now.Visible.left, Now.Visible.top, Now.Visible.right, Now.Visible.bottom,
				Target.left, Target.top, Target.right, Target.bottom);
	}
	else Pass->Failed++;
	return(TRUE);
}

static void Enumerate(PASS* Pass)
{
	DPI_AWARENESS_CONTEXT Old = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	QUERY_USER_NOTIFICATION_STATE State;
	Pass->Exclusive = FAILED(SHQueryUserNotificationState(&State)) || State == QUNS_RUNNING_D3D_FULL_SCREEN;
	if (Pass->ForegroundOnly) Scan(GetForegroundWindow(), (LPARAM)Pass);
	else EnumWindows(Scan, (LPARAM)Pass);
	if (Old) SetThreadDpiAwarenessContext(Old);
}

// After DP re-enumeration Chromium can retain a stale render scale even
// when the outer rectangle is correct. Limit recovery to a pre-existing
// maximized Edge browser on its first foreground visit after resume.
#define WAKE_EDGE_LIMIT 120000ULL
#define WAKE_LINK_LIMIT 15000ULL
#define WAKE_QUIET_MS 2500ULL
static struct
{
	ULONGLONG Resumed, Changed;
	FILETIME Wall;
	BOOL Armed;
	ITEM Verify;
} Wake;

static struct
{
	HWND Window;
	DWORD Pid;
} Steam;

static BOOL WakeEligible(ULONGLONG Now)
{
	return(Wake.Armed && Wake.Changed && Now - Wake.Resumed <= WAKE_EDGE_LIMIT &&
		Now - Wake.Changed >= WAKE_QUIET_MS && Now - Wake.Resumed >= WAKE_QUIET_MS);
}

static BOOL EdgeCandidate(const ITEM* Item, BOOL Zoomed)
{
	return(Item->Edge && Zoomed && Item->Kind == MAXIMIZED && Item->Resizable &&
		CompareFileTime(&Item->Created, &Wake.Wall) < 0 &&
		!IsRectEmpty(&Item->Monitor.rcWork) && Height(Item->Frame) > 100);
}

void WindowLayoutPower(HWND Receiver, BOOL Resume)
{
	if (TestMode()) return;
	KillTimer(Receiver, LAYOUT_STEAM_TIMER);
	ZeroMemory(&Steam, sizeof(Steam));
	KillTimer(Receiver, LAYOUT_WAKE_TIMER);
	if (!Resume || !Options.Enabled || Preparing)
	{
		ZeroMemory(&Wake, sizeof(Wake));
		return;
	}
	ULONGLONG Now = GetTickCount64();
	// A display message may have preceded Windows' resume notification.
	if (Now - Wake.Changed > WAKE_LINK_LIMIT) Wake.Changed = 0;
	Wake.Armed = TRUE;
	Wake.Verify.Window = NULL;
	Wake.Resumed = Now;
	GetSystemTimeAsFileTime(&Wake.Wall);
	if (Wake.Changed) SetTimer(Receiver, LAYOUT_WAKE_TIMER, 2800, NULL);
}

static BOOL ReflowEdge(const ITEM* Item)
{
	if (!NearRect(&Item->Visible, &Item->Monitor.rcWork))
		return Place(Item, Item->Monitor.rcWork);

	// A frame-only repaint does not necessarily invalidate Chromium's
	// renderer viewport. Queue two real size changes on its UI thread,
	// keeping the exact frame, focus, zoomed state and restore placement.
	UINT Flags = SWP_ASYNCWINDOWPOS | SWP_NOACTIVATE | SWP_NOOWNERZORDER |
		SWP_NOZORDER | SWP_NOMOVE;
	LONG W = Width(Item->Frame), H = Height(Item->Frame);
	if (!SetWindowPos(Item->Window, NULL, 0, 0, W, H - 2, Flags)) return(FALSE);
	return SetWindowPos(Item->Window, NULL, 0, 0, W, H, Flags | SWP_FRAMECHANGED);
}

static void CheckEdgeAfterWake(HWND Receiver)
{
	KillTimer(Receiver, LAYOUT_WAKE_TIMER);
	ITEM Previous = Wake.Verify;
	BOOL Verify = Previous.Window != NULL;
	Wake.Verify.Window = NULL;
	if (!Options.Enabled || Preparing || (!Verify && !WakeEligible(GetTickCount64()))) return;
	HWND Window = GetForegroundWindow();
	if (Verify && Window != Previous.Window) return;
	ITEM Item = { 0 };
	QUERY_USER_NOTIFICATION_STATE State;
	if (!Window || !IsZoomed(Window) || FAILED(SHQueryUserNotificationState(&State)) ||
		State == QUNS_RUNNING_D3D_FULL_SCREEN) return;
	DPI_AWARENESS_CONTEXT Old = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	if (Old && VisibleApp(Window, &Item, FALSE) && EdgeCandidate(&Item, IsZoomed(Window)) &&
		Window == GetForegroundWindow() && !IsIconic(Window))
	{
		Wake.Armed = FALSE;
		UINT DpiX = 0, DpiY = 0;
		GetDpiForMonitor(MonitorFromWindow(Window, MONITOR_DEFAULTTONEAREST), MDT_EFFECTIVE_DPI, &DpiX, &DpiY);
		UINT WindowDpi = GetDpiForWindow(Window);
		if (!Verify)
		{
			BOOL Ok = ReflowEdge(&Item);
			TvLog(L"Edge after wake: window / screen DPI %u / %u, visible %ldx%ld, work %ldx%ld, layout request %s.",
				WindowDpi, DpiX, Width(Item.Visible), Height(Item.Visible),
				Width(Item.Monitor.rcWork), Height(Item.Monitor.rcWork), Ok ? L"sent" : L"failed");
			Wake.Verify = Item;
			if (!SetTimer(Receiver, LAYOUT_WAKE_TIMER, 500, NULL)) Wake.Verify.Window = NULL;
		}
		else
		{
			if (SameWindow(&Item, &Previous) && EqualRect(&Item.Monitor.rcWork, &Previous.Monitor.rcWork))
			{
				TvLog(L"Edge after wake: verified window / screen DPI %u / %u, client %ldx%ld, work %ldx%ld.",
					WindowDpi, DpiX, Width(Item.Client), Height(Item.Client), Width(Item.Monitor.rcWork), Height(Item.Monitor.rcWork));
				// Recover even if only the first asynchronous change was accepted.
				if (Width(Item.Frame) == Width(Previous.Frame) && Height(Item.Frame) == Height(Previous.Frame) - 2 &&
					NearRect(&Previous.Visible, &Item.Monitor.rcWork))
					Place(&Item, Previous.Visible);
			}
		}
	}
	if (Old) SetThreadDpiAwarenessContext(Old);
}

// Steam can retain the TV viewport even when the SDL frame already fits.
// Directly resizing this maximized window can introduce an extra resize
// border. Use Steam's own restore/maximize handling, only while in front.
static BOOL ReflowSteam(const ITEM* Item)
{
	HWND Window = Item->Window;
	if (Item->Kind != MAXIMIZED || !Item->Resizable || !IsZoomed(Window) || IsIconic(Window) ||
		Window != GetForegroundWindow()) return(FALSE);
	// Queue both commands together on Steam's UI thread. No input or focus handoff.
	return(PostMessageW(Window, WM_SYSCOMMAND, SC_RESTORE, 0) &&
		PostMessageW(Window, WM_SYSCOMMAND, SC_MAXIMIZE, 0));
}

static void CheckSteamAfterReturn(HWND Receiver, const TV_CONFIG* Tv)
{
	KillTimer(Receiver, LAYOUT_STEAM_TIMER);
	HWND Window = Steam.Window;
	if (!Window) return;
	DWORD Pid = 0;
	if (!Options.Enabled || Preparing || !GetWindowThreadProcessId(Window, &Pid) ||
		Pid != Steam.Pid || DisplayCurrentTarget(Tv) != DISPLAY_TARGET_MONITOR ||
		XboxModeQuery() || StreamPending() || TvStreamHookIsSet())
	{
		Steam.Window = NULL;
		return;
	}
	// A quick Alt+Tab may have put Steam back in the background. Wait
	// for the same window's next foreground event, without polling.
	if (Window != GetForegroundWindow()) return;
	Steam.Window = NULL;
	QUERY_USER_NOTIFICATION_STATE State;
	if (FAILED(SHQueryUserNotificationState(&State)) || State == QUNS_RUNNING_D3D_FULL_SCREEN) return;
	ITEM Item = { 0 };
	if (VisibleApp(Window, &Item, STEAM_DESKTOP) && Item.Pid == Pid && ReflowSteam(&Item))
		TvLog(L"Steam desktop: requested layout after monitor return (PID %lu, DPI %u).",
			Pid, GetDpiForWindow(Window));
}

// Use the resident foreground callback. Only revisit a known window that
// was not seen in any settled pass, once, when the shell uncloaks it.
void WindowLayoutForeground(HWND Receiver, HWND Window)
{
	if (!Window || !Options.Enabled || Preparing) return;
	if (Receiver && Window == Steam.Window)
		SetTimer(Receiver, LAYOUT_STEAM_TIMER, 350, NULL);
	if (Receiver && Wake.Armed)
	{
		ULONGLONG Now = GetTickCount64();
		if (Now - Wake.Resumed > WAKE_EDGE_LIMIT) Wake.Armed = FALSE;
		else if (WakeEligible(Now) && IsZoomed(Window))
		{
			wchar_t Class[64];
			if (GetClassNameW(Window, Class, _countof(Class)) && !wcscmp(Class, L"Chrome_WidgetWin_1"))
				SetTimer(Receiver, LAYOUT_WAKE_TIMER, 400, NULL);
		}
	}
	if (DeferredFrom < 0 || DeferredTo < 0) return;
	const LAYOUT* Source = &History[DeferredFrom];
	for (UINT i = 0; i < Source->Count; i++)
	{
		if (Checked[i] || Source->Items[i].Window != Window) continue;
		if (Receiver) SetTimer(Receiver, LAYOUT_FOCUS_TIMER, 220, NULL);
		else
		{
			PASS Pass = { 0 };
			Pass.Source = Source;
			Pass.Saved = &History[DeferredTo];
			Pass.ForegroundOnly = TRUE;
			Enumerate(&Pass);
			if (Pass.Changed) TvLog(L"Window layout: adjusted a returning foreground window.");
		}
		break;
	}
}

static int ScreenSlot(const TV_CONFIG* Tv)
{
	switch (DisplayCurrentTarget(Tv))
	{
		case DISPLAY_TARGET_TV: return(1);
		case DISPLAY_TARGET_MONITOR: return(0);
		default: return(-1);
	}
}

static void Schedule(HWND Receiver, UINT Delay)
{
	Due = GetTickCount64() + Delay;
	SetTimer(Receiver, LAYOUT_TIMER, Delay, NULL);
}

void WindowLayoutMessage(HWND Receiver, UINT Message, const TV_CONFIG* Tv)
{
	if (TestMode()) return;
	if (Message == LAYOUT_STEAM_TIMER)
	{
		CheckSteamAfterReturn(Receiver, Tv);
		return;
	}
	if (Message == WM_DESK_SETTLED)
	{
		if (Options.Enabled && Preparing && From == DISPLAY_TARGET_TV && !SteamExcluded())
		{
			Steam.Window = FindWindowW(L"SDL_app", L"Steam");
			if (Steam.Window && GetWindowThreadProcessId(Steam.Window, &Steam.Pid) &&
				Steam.Window == GetForegroundWindow())
				SetTimer(Receiver, LAYOUT_STEAM_TIMER, 350, NULL);
		}
		Message = WM_LAYOUT_AFTER;
	}
	if (Message == LAYOUT_WAKE_TIMER)
	{
		CheckEdgeAfterWake(Receiver);
		return;
	}
	if (Message == WM_LAYOUT_BEFORE) WindowLayoutPower(Receiver, FALSE);
	if (Message == WM_DISPLAYCHANGE && Options.Enabled && !Preparing)
	{
		ULONGLONG Now = GetTickCount64();
		Wake.Changed = Now;
		if (Wake.Armed && Now - Wake.Resumed <= WAKE_LINK_LIMIT)
			SetTimer(Receiver, LAYOUT_WAKE_TIMER, 2800, NULL);
		else Wake.Armed = FALSE;
	}
	if (Message == WM_SETTINGCHANGE) Message = WM_DISPLAYCHANGE;
	if (Options.RefreshGameBar && (Message == WM_LAYOUT_BEFORE || Message == WM_LAYOUT_AFTER ||
		Message == WM_DISPLAYCHANGE || Message == GAMEBAR_LAYOUT_TIMER))
		GameBarEvent(Receiver, Message);
	if (!Options.Enabled || Message == GAMEBAR_LAYOUT_TIMER) return;
	if (Message == WM_LAYOUT_BEFORE)
	{
		int Slot = ScreenSlot(Tv);
		if (Slot < 0) { From = -1; return; }
		PASS Pass = { 0 };
		DeferredFrom = DeferredTo = -1;
		ZeroMemory(Checked, sizeof(Checked));
		From = Slot;
		Pass.IncludeCloaked = XboxModeQuery();
		Pass.Capture = &History[Slot];
		Pass.Capture->Count = 0;
		Enumerate(&Pass);
		Explicit = Preparing = TRUE;
		Round = 0;
		// Even an interrupted command must not disable future layout events.
		Schedule(Receiver, 65000);
		return;
	}
	if (Message == WM_DISPLAYCHANGE || Message == WM_LAYOUT_AFTER)
	{
		DeferredFrom = DeferredTo = -1;
		if (Message == WM_LAYOUT_AFTER) Preparing = FALSE;
		Round = 0;
		// Ignore intermediate hot-plug and driver modes until the caller
		// signals completion. The watchdog above covers an aborted helper.
		if (!Preparing) Schedule(Receiver, 550);
		return;
	}
	if (Message != WM_TIMER || !Due || GetTickCount64() < Due) return;
	KillTimer(Receiver, LAYOUT_TIMER);
	Due = 0;
	Preparing = FALSE;
	int Slot = ScreenSlot(Tv);
	if (Slot >= 0)
	{
		PASS Pass = { 0 };
		if (Explicit && From >= 0 && From != Slot)
		{
			DeferredFrom = From;
			DeferredTo = Slot;
			Pass.Source = &History[From];
			// Subsequent passes only repair clipping, not user adjustments.
			if (!Round) Pass.Saved = &History[Slot];
		}
		Enumerate(&Pass);
		if (!Round || Pass.Changed || Pass.Failed)
			TvLog(L"Window layout: %u eligible, %u adjustments requested, %u failed (pass %u).",
				Pass.Eligible, Pass.Changed, Pass.Failed, Round + 1);
	}
	if (++Round < 3) Schedule(Receiver, Round == 1 ? 800 : 1400);
	else { Explicit = FALSE; From = -1; }
}

static HWND ReceiverWindow(void)
{
	return(TestMode() ? NULL : FindWindowW(L"CouchSwitch_WndClass", L"CouchSwitch_Systray_Window"));
}

void WindowLayoutBefore(void)
{
	HWND Receiver = ReceiverWindow();
	if (Receiver)
	{
		DWORD_PTR Ignored;
		SendMessageTimeoutW(Receiver, WM_LAYOUT_BEFORE, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 450, &Ignored);
	}
}

void WindowLayoutAfter(BOOL ReturningToMonitor)
{
	HWND Receiver = ReceiverWindow();
	if (Receiver)
	{
		DWORD_PTR Ignored;
		SendMessageTimeoutW(Receiver, WM_LAYOUT_AFTER, (WPARAM)ReturningToMonitor, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 450, &Ignored);
	}
}

void WindowLayoutInit(void)
{
	Options.RefreshGameBar = 0;
	Options.Enabled = Options.Borderless = 1;
	Options.Exclude[0] = 0;
	DWORD Size = sizeof(DWORD);
	RegGetValueW(HKEY_CURRENT_USER, LAYOUT_KEY, L"WindowAutoFit", RRF_RT_REG_DWORD, NULL, &Options.Enabled, &Size);
	Size = sizeof(DWORD);
	RegGetValueW(HKEY_CURRENT_USER, LAYOUT_KEY, L"WindowFitBorderless", RRF_RT_REG_DWORD, NULL, &Options.Borderless, &Size);
	Size = sizeof(DWORD);
	RegGetValueW(HKEY_CURRENT_USER, LAYOUT_KEY, L"GameBarRefreshOnScaleChange", RRF_RT_REG_DWORD,
		NULL, &Options.RefreshGameBar, &Size);
	Size = sizeof(Options.Exclude);
	if (RegGetValueW(HKEY_CURRENT_USER, LAYOUT_KEY, L"WindowFitExclude", RRF_RT_REG_SZ, NULL, Options.Exclude, &Size))
		Options.Exclude[0] = 0;
}

void WindowLayoutCheck(void)
{
	WindowLayoutInit();
	PASS Pass = { 0 };
	Pass.Preview = TRUE;
	Enumerate(&Pass);
	TvLog(L"Window layout preview (read-only): %s, borderless %s, %u eligible, %u skipped, %u need adjustment.",
		Options.Enabled ? L"enabled" : L"disabled", Options.Borderless ? L"on" : L"off",
		Pass.Eligible, Pass.Excluded, Pass.Changed);
}

static LONG SaveOptions(const OPTIONS* New)
{
	HKEY Key;
	LONG Error = RegCreateKeyExW(HKEY_CURRENT_USER, LAYOUT_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &Key, NULL);
	if (Error) return(Error);
	Error = RegSetValueExW(Key, L"WindowFitExclude", 0, REG_SZ, (const BYTE*)New->Exclude,
		(DWORD)((wcslen(New->Exclude) + 1) * sizeof(wchar_t)));
	if (!Error) Error = RegSetValueExW(Key, L"WindowFitBorderless", 0, REG_DWORD,
		(const BYTE*)&New->Borderless, sizeof(DWORD));
	if (!Error) Error = RegSetValueExW(Key, L"GameBarRefreshOnScaleChange", 0, REG_DWORD,
		(const BYTE*)&New->RefreshGameBar, sizeof(DWORD));
	if (!Error) Error = RegSetValueExW(Key, L"WindowAutoFit", 0, REG_DWORD,
		(const BYTE*)&New->Enabled, sizeof(DWORD));
	RegCloseKey(Key);
	return(Error);
}

static INT_PTR CALLBACK LayoutDialog(HWND Dialog, UINT Message, WPARAM WParam, LPARAM LParam)
{
	UNREFERENCED_PARAMETER(LParam);
	if (Message == WM_INITDIALOG)
	{
		CheckDlgButton(Dialog, IDC_LAYOUT_ENABLE, Options.Enabled ? BST_CHECKED : BST_UNCHECKED);
		CheckDlgButton(Dialog, IDC_LAYOUT_FULL, Options.Borderless ? BST_CHECKED : BST_UNCHECKED);
		SendDlgItemMessageW(Dialog, IDC_LAYOUT_IGNORE, EM_SETLIMITTEXT, MAX_EXCLUSIONS - 1, 0);
		SetDlgItemTextW(Dialog, IDC_LAYOUT_IGNORE, Options.Exclude);
		CheckDlgButton(Dialog, IDC_LAYOUT_GAMEBAR, Options.RefreshGameBar ? BST_CHECKED : BST_UNCHECKED);
		return(TRUE);
	}
	if (Message == WM_COMMAND && LOWORD(WParam) == IDC_GAMEBAR_REFRESH)
	{
		SetDlgItemTextW(Dialog, IDC_GAMEBAR_RESULT, RefreshOverlay(0));
		return(TRUE);
	}
	if (Message == WM_COMMAND && LOWORD(WParam) == IDOK)
	{
		OPTIONS New = { 0 };
		New.RefreshGameBar = IsDlgButtonChecked(Dialog, IDC_LAYOUT_GAMEBAR) == BST_CHECKED;
		New.Enabled = IsDlgButtonChecked(Dialog, IDC_LAYOUT_ENABLE) == BST_CHECKED;
		New.Borderless = IsDlgButtonChecked(Dialog, IDC_LAYOUT_FULL) == BST_CHECKED;
		GetDlgItemTextW(Dialog, IDC_LAYOUT_IGNORE, New.Exclude, _countof(New.Exclude));
		if (SaveOptions(&New))
		{
			MessageBoxW(Dialog, L"Could not save window layout settings.", L"CouchSwitch", MB_OK | MB_ICONERROR);
			return(TRUE);
		}
		Options = New;
		if (!Options.RefreshGameBar && ReceiverWindow()) KillTimer(ReceiverWindow(), GAMEBAR_LAYOUT_TIMER);
		if (!Options.Enabled)
		{
			ZeroMemory(History, sizeof(History));
			Due = 0;
			Preparing = Explicit = FALSE;
			From = DeferredFrom = DeferredTo = -1;
			HWND Receiver = ReceiverWindow();
			if (Receiver)
			{
				KillTimer(Receiver, LAYOUT_TIMER);
				KillTimer(Receiver, LAYOUT_FOCUS_TIMER);
				WindowLayoutPower(Receiver, FALSE);
			}
		}
		EndDialog(Dialog, IDOK);
		return(TRUE);
	}
	if (Message == WM_CLOSE || (Message == WM_COMMAND && LOWORD(WParam) == IDCANCEL))
	{
		EndDialog(Dialog, IDCANCEL);
		return(TRUE);
	}
	return(FALSE);
}

void WindowLayoutSettings(HWND Owner)
{
	DialogBoxParamW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDD_WINDOW_LAYOUT), Owner, LayoutDialog, 0);
}

// ---- Game Bar --------------------------------------------------------------
#include <tlhelp32.h>
#include <roapi.h>
#include <appmodel.h>
#include <windows.gaming.ui.h>
#pragma comment(lib, "shcore.lib")
#pragma comment(lib, "runtimeobject.lib")
// Windows.Gaming.UI.IGameBarStatics from the Windows SDK IDL.
static const IID GameBarStaticsId = { 0x1db9a292, 0xcc78, 0x4173, { 0xbe, 0x45, 0xb6, 0x1e, 0x67, 0x28, 0x3e, 0xa7 } };

// Game Bar composites widgets into its own overlay. The Windows Gaming UI
// API provides overlay visibility even when no top-level frame is visible.
static HRESULT OverlayStatus(BOOL* Visible, BOOL* Redirected)
{
	*Visible = *Redirected = FALSE;
	HRESULT Init = RoInitialize(RO_INIT_SINGLETHREADED);
	if (FAILED(Init) && Init != RPC_E_CHANGED_MODE) return(Init);
	HSTRING Name = NULL;
	__x_ABI_CWindows_CGaming_CUI_CIGameBarStatics* Bar = NULL;
	HRESULT Hr = WindowsCreateString(RuntimeClass_Windows_Gaming_UI_GameBar,
		(UINT32)wcslen(RuntimeClass_Windows_Gaming_UI_GameBar), &Name);
	if (SUCCEEDED(Hr))
		Hr = RoGetActivationFactory(Name, &GameBarStaticsId, (void**)&Bar);
	if (SUCCEEDED(Hr))
	{
		boolean Open = 0, Input = 0;
		Hr = Bar->lpVtbl->get_Visible(Bar, &Open);
		if (SUCCEEDED(Hr)) Hr = Bar->lpVtbl->get_IsInputRedirected(Bar, &Input);
		*Visible = Open;
		*Redirected = Input;
		Bar->lpVtbl->Release(Bar);
	}
	WindowsDeleteString(Name);
	if (SUCCEEDED(Init)) RoUninitialize();
	return(Hr);
}

static UINT PrimaryDpi(void)
{
	UINT X = 0, Y = 0;
	POINT Zero = {0};
	if (GetSystemMetrics(SM_CMONITORS) != 1) return(0);
	HMONITOR Screen = MonitorFromPoint(Zero, MONITOR_DEFAULTTOPRIMARY);
	return(SUCCEEDED(GetDpiForMonitor(Screen, MDT_EFFECTIVE_DPI, &X, &Y)) ? X : 0);
}

// A pinned widget is rendered by the compositor. Its own CoreWindow can
// be cloaked even while pinned. Read only the pin flags and refuse unknown
// profile versions. Never write to Game Bar's package data.
static BOOL NoPins(const char* Data)
{
	if (!strstr(Data, "\"v\":2,") || !strstr(Data, "\"pin\":[]") ||
		!strstr(Data, "\"settingsStorage\":{") || !strstr(Data, "\"pinned\":false")) return(FALSE);
	for (const char* At = Data; (At = strstr(At, "\"pinned\"")) != NULL; At += 8)
		if (strncmp(At, "\"pinned\":false", 14)) return(FALSE);
	return(TRUE);
}

static BOOL NoPinnedWidgets(void)
{
	wchar_t Folder[MAX_PATH], Path[MAX_PATH];
	DWORD Size = GetEnvironmentVariableW(L"LOCALAPPDATA", Folder, _countof(Folder));
	if (!Size || Size >= _countof(Folder) ||
		swprintf_s(Path, _countof(Path), L"%s\\Packages\\Microsoft.XboxGamingOverlay_8wekyb3d8bbwe\\LocalState\\profileDataSettings.txt", Folder) < 0)
		return(FALSE);
	HANDLE F = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
		NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (F == INVALID_HANDLE_VALUE) return(FALSE);
	DWORD Length = GetFileSize(F, NULL), Read = 0;
	char* Text = Length && Length <= 256 * 1024 ? malloc((size_t)Length + 1) : NULL;
	BOOL Ok = FALSE;
	if (Text && ReadFile(F, Text, Length, &Read, NULL) && Read == Length)
	{
		Text[Length] = 0;
		Ok = NoPins(Text);
	}
	free(Text);
	CloseHandle(F);
	return(Ok);
}

// Inspect the interactive session only. Never touch a capture server.
static DWORD OverlayPid(BOOL* Capture)
{
	*Capture = TRUE;
	DWORD Session;
	if (!ProcessIdToSessionId(GetCurrentProcessId(), &Session)) return(0);
	HANDLE List = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (List == INVALID_HANDLE_VALUE) return(0);
	PROCESSENTRY32W P = { sizeof(P) };
	DWORD Pid = 0;
	if (Process32FirstW(List,&P))
	{
		*Capture = FALSE;
		do
		{
			BOOL Host = !_wcsicmp(P.szExeFile, L"GameBar.exe");
			if (!Host && !NameInList(L"bcastdvr.exe;BroadcastDVRServer.exe;GameBarCapture.exe;GameBarRecording.exe", P.szExeFile))
				continue;
			DWORD Other;
			if (!ProcessIdToSessionId(P.th32ProcessID, &Other)) { *Capture = TRUE; continue; }
			if (Other != Session) continue;
			if (Host) Pid = P.th32ProcessID;
			else *Capture = TRUE;
		} while (Process32NextW(List,&P));
	}
	CloseHandle(List);
	return(Pid);
}

static BOOL VerifiedOverlay(HANDLE Host)
{
	wchar_t Family[128], Path[MAX_PATH];
	UINT32 Size = _countof(Family);
	DWORD Len = _countof(Path);
	if (GetPackageFamilyName(Host, &Size, Family) != ERROR_SUCCESS ||
		_wcsicmp(Family, L"Microsoft.XboxGamingOverlay_8wekyb3d8bbwe") ||
		!QueryFullProcessImageNameW(Host, 0, Path, &Len)) return(FALSE);
	const wchar_t* Base = wcsrchr(Path, L'\\');
	return(Base && !_wcsicmp(Base + 1, L"GameBar.exe"));
}

void GameBarLayoutCheck(void)
{
	DPI_AWARENESS_CONTEXT Old = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	BOOL Visible, Input;
	HRESULT Status = OverlayStatus(&Visible, &Input);
	BOOL Capture;
	DWORD HostPid = OverlayPid(&Capture);
	HANDLE H = HostPid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, HostPid) : NULL;
	TvLog(L"Game Bar check: screen DPI %u, overlay %d, input %d, query 0x%08lx, verified host %lu, DVR busy %d, unpinned %d.",
		PrimaryDpi(), Visible, Input, (DWORD)Status, H && VerifiedOverlay(H) ? HostPid : 0, Capture, NoPinnedWidgets());
	if (H) CloseHandle(H);
	HANDLE Processes = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (Processes != INVALID_HANDLE_VALUE)
	{
		PROCESSENTRY32W P = { sizeof(P) };
		if (Process32FirstW(Processes, &P)) do
		{
			if (!NameInList(L"GameBar.exe;GameBarFTServer.exe;XboxGameBarWidgets.exe;CouchSwitch.Widget.exe", P.szExeFile))
				continue;
			UINT Total = 0;
			HWND W = NULL;
			while ((W = FindWindowExW(NULL,W,NULL,NULL)) != NULL)
			{
				DWORD Pid = 0, Cloak = 0;
				GetWindowThreadProcessId(W,&Pid);
				if (Pid != P.th32ProcessID) continue;
				wchar_t Class[128] = L"";
				RECT R = { 0 };
				GetClassNameW(W, Class, _countof(Class));
				if (!GetWindowRect(W,&R) || IsRectEmpty(&R)) continue;
				HMONITOR M = MonitorFromWindow(W, MONITOR_DEFAULTTONEAREST);
				MONITORINFO MI = { sizeof(MI) };
				GetMonitorInfoW(M,&MI);
				UINT X = 0, Y = 0;
				GetDpiForMonitor(M,MDT_EFFECTIVE_DPI,&X,&Y);
				DwmGetWindowAttribute(W,DWMWA_CLOAKED,&Cloak,sizeof(Cloak));
				TvLog(L"Game Bar check: %s %s [%ld,%ld %ldx%ld], visible %d, cloak %lu, style %08lx/%08lx, DPI %u, screen %ldx%ld DPI %u.",
					P.szExeFile,Class,R.left,R.top,Width(R),Height(R),IsWindowVisible(W),Cloak,
					GetWindowLongW(W,GWL_STYLE),GetWindowLongW(W,GWL_EXSTYLE),GetDpiForWindow(W),Width(MI.rcMonitor),Height(MI.rcMonitor),X);
				if (++Total >= 40) break;
			}
			if (!Total) TvLog(L"Game Bar check: %s has no sized top-level window.", P.szExeFile);
		} while (Process32NextW(Processes,&P));
		CloseHandle(Processes);
	}
	if (Old) SetThreadDpiAwarenessContext(Old);
}

// Game Bar's main UI is composed by Windows. Do not resize CoreWindows or
// send synthetic DPI messages to the widget processes. Only the UI host
// that was already running before a scale change is eligible for a reload.
static BOOL BarIdle(void)
{
	BOOL Visible, Input;
	return(SUCCEEDED(OverlayStatus(&Visible, &Input)) && !Visible && !Input);
}

static const wchar_t* RefreshOverlay(DWORD ExpectedPid)
{
	if (TestMode()) return(L"Unavailable in test mode.");
	BOOL Capture;
	DWORD Pid = OverlayPid(&Capture);
	if (!Pid) return(L"Game Bar is not running.");
	if (ExpectedPid && ExpectedPid != Pid) return(L"Game Bar has already reloaded.");
	if (Capture) return(L"Skipped: capture may be active.");
	if (!NoPinnedWidgets()) return(L"Skipped: pinned or unknown widgets.");
	if (!BarIdle()) return(L"Close Game Bar first.");
	HANDLE Host = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE, FALSE, Pid);
	if (!Host) return(L"Windows denied access to Game Bar.");
	const wchar_t* Result = L"Skipped: Game Bar status changed.";
	if (VerifiedOverlay(Host) && WaitForSingleObject(Host,0) == WAIT_TIMEOUT &&
		OverlayPid(&Capture) == Pid && !Capture && NoPinnedWidgets() && BarIdle())
	{
		// No persistent settings, companion processes, games or capture
		// services are changed. Windows creates the UI on the next open.
		Result = TerminateProcess(Host, 0) ? L"Ready. Reopen Game Bar." : L"Unable to close Game Bar.";
	}
	CloseHandle(Host);
	TvLog(L"Game Bar refresh: %s", Result);
	return(Result);
}

typedef struct
{
	DWORD Pid;
	UINT Before, Stable;
	ULONGLONG Deadline;
	BOOL Switching;
} BAR_CHANGE;

static BAR_CHANGE BarChange;

static UINT ScreenScale(void)
{
	DPI_AWARENESS_CONTEXT Old = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	UINT Dpi = PrimaryDpi();
	if (Old) SetThreadDpiAwarenessContext(Old);
	return(Dpi);
}

static BOOL SameScaleHost(const BAR_CHANGE* Change, DWORD Pid, UINT Dpi)
{
	return(Change->Before && Dpi && Dpi != Change->Before && Pid && Pid == Change->Pid);
}

static void GameBarEvent(HWND Receiver, UINT Message)
{
	BOOL Capture;
	if (Message == WM_LAYOUT_BEFORE)
	{
		KillTimer(Receiver, GAMEBAR_LAYOUT_TIMER);
		DWORD Pid = OverlayPid(&Capture);
		UINT Dpi = ScreenScale();
		if (BarChange.Pid != Pid || !BarChange.Before || GetTickCount64() > BarChange.Deadline)
			BarChange.Before = Dpi;
		BarChange.Pid = Capture ? 0 : Pid;
		BarChange.Stable = 0;
		BarChange.Switching = TRUE;
		BarChange.Deadline = GetTickCount64() + 65000;
		return;
	}
	if (!BarChange.Pid) return;
	if (Message == WM_LAYOUT_AFTER)
	{
		BarChange.Switching = FALSE;
		BarChange.Deadline = GetTickCount64() + 45000;
	}
	if (BarChange.Switching) return;
	if (Message == WM_DISPLAYCHANGE || Message == WM_LAYOUT_AFTER)
	{
		BarChange.Stable = 0;
		SetTimer(Receiver, GAMEBAR_LAYOUT_TIMER, 650, NULL);
		return;
	}
	KillTimer(Receiver, GAMEBAR_LAYOUT_TIMER);
	UINT Dpi = ScreenScale();
	DWORD Pid = OverlayPid(&Capture);
	if (GetTickCount64() < BarChange.Deadline && Pid == BarChange.Pid && !Capture)
	{
		if (!Dpi || Dpi != BarChange.Stable)
		{
			BarChange.Stable = Dpi;
			SetTimer(Receiver, GAMEBAR_LAYOUT_TIMER, 600, NULL);
			return;
		}
		if (SameScaleHost(&BarChange, Pid, Dpi))
		{
			if (!BarIdle())
			{
				// A controller may still be interacting with Game Bar.
				SetTimer(Receiver, GAMEBAR_LAYOUT_TIMER, 1500, NULL);
				return;
			}
			TvLog(L"Game Bar: display scale changed from %u to %u DPI.", BarChange.Before, Dpi);
			RefreshOverlay(Pid);
		}
	}
	ZeroMemory(&BarChange, sizeof(BarChange));
}
