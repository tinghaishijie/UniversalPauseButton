// Native fills the active TV or tablet for opted-in windowed games.
#include <Windows.h>
#include <wchar.h>
#include <stdlib.h>
#include <string.h>
#include <shlwapi.h>
#pragma comment(lib, "shlwapi.lib")
#include "Display.h"
#include "GameFit.h"

typedef struct
{
	HWND Window;
	DWORD Pid;
	RECT Target;
	RECT Original;
	LONG Style;
	unsigned Requests;
	BOOL Confirmed;
} FIT;
static FIT Fit;
static ASPECT_REPORT Report;
static HWND ReportWindow;
#define ASPECT_KEY L"Software\\CouchSwitch\\StreamWindow16x9"
#define MANUAL_KEY L"Software\\CouchSwitch\\MarkedGames"

// Apply this before both the library-folder shortcut and saved rules.
// Never offer a manual mark for the shell, store clients or crash dialogs.
static BOOL ExcludedProgram(const wchar_t* Class, const wchar_t* Name)
{
	static const wchar_t* Excluded[] = {
		L"explorer.exe", L"SearchHost.exe", L"ShellExperienceHost.exe", L"ApplicationFrameHost.exe",
		L"SystemSettings.exe", L"Taskmgr.exe", L"WindowsTerminal.exe", L"cmd.exe", L"conhost.exe",
		L"steamwebhelper.exe", L"steam.exe", L"GameOverlayUI.exe", L"LosslessScaling.exe",
		L"XboxPcApp.exe", L"UbisoftConnect.exe", L"upc.exe", L"EADesktop.exe", L"Battle.net.exe",
		L"GalaxyClient.exe", L"EpicWebHelper.exe", L"dowser.exe", L"PlayGTAV.exe",
		L"wallpaper32.exe", L"wallpaper64.exe", L"3DMark.exe", L"3DMarkCmd.exe",
		L"setup.exe", L"config.exe", L"uninstall.exe", L"SystemInfoSetupAssistant.exe",
		L"EasyAntiCheat.exe", L"EasyAntiCheat_EOS.exe", L"UnityCrashHandler32.exe",
		L"UnityCrashHandler64.exe", L"crashpad_handler.exe", L"WerFault.exe", L"CrashHandler.exe"
	};
	static const wchar_t* Suffix[] = { L"launcher.exe", L"installer.exe", L"crashreporter.exe",
		L"crashreportclient.exe", L"crashreportclienteditor.exe", L"crashhandler64.exe" };
	if (!wcsncmp(Class, L"Chrome_WidgetWin_", 17) || !wcscmp(Class, L"#32770") ||
		!wcscmp(Class, L"ApplicationFrameWindow") || !wcscmp(Class, L"CabinetWClass") ||
		!wcscmp(Class, L"ConsoleWindowClass") || !wcscmp(Class, L"MozillaWindowClass")) return TRUE;
	for (size_t i = 0; i < _countof(Excluded); i++)
		if (!_wcsicmp(Name, Excluded[i])) return TRUE;
	size_t Length = wcslen(Name);
	for (size_t i = 0; i < _countof(Suffix); i++)
	{
		size_t N = wcslen(Suffix[i]);
		if (Length >= N && !_wcsicmp(Name + Length - N, Suffix[i])) return TRUE;
	}
	return !_wcsnicmp(Name, L"CrashSender", 11) || !_wcsnicmp(Name, L"CrashReportClient-", 18) ||
		!_wcsnicmp(Name, L"launcher-installer-", 19) || !_wcsnicmp(Name, L"unins0", 6);
}

static BOOL GameCandidate(const wchar_t* Class, const wchar_t* Path)
{
	// An ordinary foreground app isn't necessarily a game. Restrict discovery
	// to game windows or installed titles. A prior explicit rule also works.
	static const wchar_t* Classes[] = { L"UnityWndClass", L"UnrealWindow", L"SDL_app", L"GLFW30",
		L"Godot", L"YYGameMakerYY", L"grcWindow", L"Source2EngineToRender001" };
	static const wchar_t* Folders[] = { L"\\steamapps\\common\\", L"\\Epic Games\\", L"\\EpicGames\\",
		L"\\XboxGames\\", L"\\GOG Galaxy\\Games\\", L"\\GOG Games\\", L"\\GOGGames\\",
		L"\\Ubisoft Game Launcher\\games\\", L"\\Ubisoft Connect\\games\\", L"\\EA Games\\",
		L"\\Origin Games\\", L"\\Riot Games\\", L"\\Rockstar Games\\" };
	for (size_t i = 0; i < _countof(Classes); ++i)
		if (!_wcsicmp(Class, Classes[i])) return TRUE;
	for (size_t i = 0; i < _countof(Folders); ++i)
		if (StrStrIW(Path, Folders[i])) return TRUE;
	return FALSE;
}

static BOOL Identify(HWND Window, ASPECT_REPORT* Game, wchar_t* Path, DWORD Length)
{
	wchar_t Class[128];
	DWORD Pid;
	if (!Window || !GetWindowThreadProcessId(Window, &Pid) || Pid == GetCurrentProcessId() ||
		!GetClassNameW(Window, Class, _countof(Class)) || !IsWindowVisible(Window) || IsIconic(Window) ||
		GetWindow(Window, GW_OWNER) || (GetWindowLongW(Window, GWL_STYLE) & WS_CHILD) ||
		(GetWindowLongW(Window, GWL_EXSTYLE) & (WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW))) return FALSE;
	DWORD Data = 0, Size = sizeof(Data);
	HANDLE Process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, Pid);
	if (!Process) return FALSE;
	BOOL Ok = QueryFullProcessImageNameW(Process, 0, Path, &Length);
	CloseHandle(Process);
	if (!Ok) return FALSE;
	const wchar_t* Slash = wcsrchr(Path, L'\\');
	const wchar_t* Name = Slash ? Slash + 1 : Path;
	if (!*Name || wcslen(Name) >= MAX_PATH || wcspbrk(Name, L"\r\n") || ExcludedProgram(Class, Name)) return FALSE;
	// A manually added title is keyed by its exact path, even if a later
	// build learns to recognize its engine. Only the basename goes to the widget.
	if (RegGetValueW(HKEY_CURRENT_USER, MANUAL_KEY, Path, RRF_RT_REG_DWORD,
		NULL, &Data, &Size) == ERROR_SUCCESS && Data <= ASPECT_NATIVE)
		Game->Kind = GAME_MARKED;
	else
	{
		Size = sizeof(Data);
		BOOL Known = RegGetValueW(HKEY_CURRENT_USER, ASPECT_KEY, Name, RRF_RT_REG_DWORD,
			NULL, &Data, &Size) == ERROR_SUCCESS && Data <= ASPECT_NATIVE;
		Game->Kind = Known || GameCandidate(Class, Path) ? GAME_DETECTED : GAME_CANDIDATE;
		if (!Known) Data = ASPECT_DEFAULT;
	}
	Game->Pid = Pid;
	// Existing TV rules already filled the screen in either mode.
	Game->Mode = Data == ASPECT_LEGACY_WIDE ? ASPECT_NATIVE : Data;
	wcscpy_s(Game->Name, _countof(Game->Name), Name);
	return TRUE;
}

void GameFitReport(ASPECT_REPORT* Out)
{
	*Out = Report;
}

static void Outcome(DWORD Result)
{
	Report.Sequence++;
	Report.Result = Result;
}

void GameFitSelect(HWND Receiver, HWND Candidate, DWORD Mode)
{
	ASPECT_REPORT Game = {0};
	wchar_t Path[1024];
	if (Mode < ASPECT_OFF || Mode > GAME_UNMARK || Candidate != ReportWindow ||
		!Identify(Candidate, &Game, Path, _countof(Path)) || Game.Pid != Report.Pid ||
		_wcsicmp(Game.Name, Report.Name) || Game.Kind != Report.Kind ||
		(Mode == GAME_MARK) != (Game.Kind == GAME_CANDIDATE) ||
		(Mode == GAME_UNMARK && Game.Kind != GAME_MARKED))
	{
		Outcome(1);
		return;
	}
	if (Mode == GAME_MARK || Mode == GAME_UNMARK)
	{
		DWORD Initial = ASPECT_DEFAULT;
		LSTATUS Result = Mode == GAME_MARK ?
			RegSetKeyValueW(HKEY_CURRENT_USER, MANUAL_KEY, Path, REG_DWORD, &Initial, sizeof(Initial)) :
			RegDeleteKeyValueW(HKEY_CURRENT_USER, MANUAL_KEY, Path);
		if (Result != ERROR_SUCCESS) { Outcome(2); return; }
		Report.Kind = Mode == GAME_MARK ? GAME_MARKED : GAME_CANDIDATE;
		Report.Mode = ASPECT_DEFAULT;
		Outcome(Mode == GAME_MARK ? 5 : 6);
		GameFitSchedule(Receiver, 180);
		return;
	}
	BOOL Manual = Game.Kind == GAME_MARKED;
	if (RegSetKeyValueW(HKEY_CURRENT_USER, Manual ? MANUAL_KEY : ASPECT_KEY,
		Manual ? Path : Game.Name, REG_DWORD, &Mode, sizeof(Mode)) != ERROR_SUCCESS)
	{
		Outcome(2);
		return;
	}
	Report.Mode = Mode;
	BOOL Windowed = (GetWindowLongW(Candidate, GWL_STYLE) & WS_CAPTION) == WS_CAPTION && !IsZoomed(Candidate);
	Outcome(Mode != ASPECT_OFF && Candidate != Fit.Window && !Windowed ? 3 : 0);
	TvLog(L"Game window: saved %s for %s.", Mode == ASPECT_NATIVE ? L"native" : L"off", Game.Name);
	GameFitSchedule(Receiver, 180);
}

static BOOL Bounds(HWND Window, DWORD Pid, RECT* Frame, RECT* Screen)
{
	DWORD Owner = 0;
	MONITORINFO Info = { sizeof(Info) };
	if (!GetWindowThreadProcessId(Window, &Owner) || Owner != Pid ||
		GetWindow(Window, GW_OWNER) || (GetWindowLongW(Window, GWL_STYLE) & WS_CHILD) ||
		!IsWindowVisible(Window) || IsIconic(Window) || IsHungAppWindow(Window) ||
		!GetWindowRect(Window, Frame) ||
		!GetMonitorInfoW(MonitorFromWindow(Window, MONITOR_DEFAULTTONULL), &Info)) return FALSE;
	*Screen = Info.rcMonitor;
	return TRUE;
}

static BOOL Resize(HWND Window, const RECT* R)
{
	return SetWindowPos(Window, NULL, R->left, R->top, R->right - R->left, R->bottom - R->top,
		SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS | SWP_FRAMECHANGED);
}

#define FRAME_BITS (WS_OVERLAPPEDWINDOW | WS_POPUP)

static void Restore(void)
{
	RECT Frame, Screen;
	if (Fit.Window && Bounds(Fit.Window, Fit.Pid, &Frame, &Screen))
	{
		LONG Style = GetWindowLongW(Fit.Window, GWL_STYLE);
		if ((Style & FRAME_BITS) == WS_POPUP && (Fit.Style & WS_CAPTION))
		{
			SetWindowLongW(Fit.Window, GWL_STYLE, (Style & ~FRAME_BITS) | (Fit.Style & FRAME_BITS));
			if (EqualRect(&Frame, &Fit.Target))
			{
				Frame = Fit.Original;
				if (!EqualRect(&Screen, &Fit.Target))
					OffsetRect(&Frame, Screen.left + (Screen.right - Screen.left - Frame.right + Frame.left) / 2 - Frame.left,
						Screen.top + (Screen.bottom - Screen.top - Frame.bottom + Frame.top) / 2 - Frame.top);
			}
			Resize(Fit.Window, &Frame);
		}
	}
	ZeroMemory(&Fit, sizeof(Fit));
}

static UINT Update(const TV_CONFIG* Tv)
{
	HWND Front = GetForegroundWindow();
	DWORD Pid;
	RECT Frame, Screen, Target;
	if (!Front || !GetWindowThreadProcessId(Front, &Pid) || !Bounds(Front, Pid, &Frame, &Screen)) return 0;
	if (Front != ReportWindow || Pid != Report.Pid) return 0;
	if (Report.Mode != ASPECT_NATIVE)
	{
		if (Front == Fit.Window) Restore();
		return 0;
	}
	int Output = DisplayCurrentTarget(Tv);
	if (Output == DISPLAY_TARGET_UNKNOWN) return 900;
	if (Output != DISPLAY_TARGET_TV && Output != DISPLAY_TARGET_VIRTUAL)
	{
		if (Front == Fit.Window) Restore();
		return 0;
	}
	Target = Screen;
	LONG Style = GetWindowLongW(Front, GWL_STYLE);
	if (Front != Fit.Window || Pid != Fit.Pid)
	{
		// Let the game create the window before touching its frame. The
		// fullscreen player overrides external resizes, so leave it alone.
		if ((Style & WS_CAPTION) != WS_CAPTION || IsZoomed(Front)) return 0;
		Restore();
		Fit.Window = Front;
		Fit.Pid = Pid;
		Fit.Original = Frame;
		Fit.Style = Style;
	}
	if (!EqualRect(&Target, &Fit.Target))
	{
		Fit.Target = Target;
		Fit.Confirmed = FALSE;
		Fit.Requests = 0;
	}
	if (GetForegroundWindow() != Front) return 0;
	RECT Client;
	if (EqualRect(&Frame, &Target) && (Style & FRAME_BITS) == WS_POPUP &&
		GetClientRect(Front, &Client) && Client.right == Target.right - Target.left &&
		Client.bottom == Target.bottom - Target.top)
	{
		if (!Fit.Confirmed)
			TvLog(L"Game window: verified %s PID %lu [%ld,%ld,%ld,%ld].",
				Output == DISPLAY_TARGET_TV ? L"TV" : L"tablet", Pid, Frame.left, Frame.top, Frame.right, Frame.bottom);
		Fit.Confirmed = TRUE;
		Fit.Requests = 0;
		return 2000;
	}
	if (Fit.Requests >= 3)
	{
		TvLog(L"Game window: PID %lu did not retain the requested size.", Pid);
		Outcome(4);
		Restore();
		return 0;
	}
	Fit.Requests++;
	Fit.Confirmed = FALSE;
	if ((Style & FRAME_BITS) != WS_POPUP &&
		!SetWindowLongW(Front, GWL_STYLE, (Style & ~FRAME_BITS) | WS_POPUP))
		return 500;
	Resize(Front, &Target);
	return 300;
}

void GameFitSchedule(HWND Receiver, UINT Delay)
{
	if (!Receiver || DisplayFakeMode() >= 0 ||
		GetEnvironmentVariableW(L"COUCHSWITCH_FAKE_STREAM", NULL, 0) ||
		GetEnvironmentVariableW(L"COUCHSWITCH_TV_TEST_REGISTRY", NULL, 0)) return;
	SetTimer(Receiver, GAME_FIT_TIMER, Delay, NULL);
}

BOOL GameFitTick(HWND Receiver, const TV_CONFIG* Tv, HWND Candidate)
{
	KillTimer(Receiver, GAME_FIT_TIMER);
	DPI_AWARENESS_CONTEXT Old = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	if (!Old) return FALSE;
	ASPECT_REPORT Game = {0};
	wchar_t Path[1024];
	if (!Identify(Candidate, &Game, Path, _countof(Path))) Candidate = NULL;
	BOOL Changed = Candidate != ReportWindow || Report.Pid != Game.Pid || Report.Mode != Game.Mode ||
		Report.Kind != Game.Kind || wcscmp(Report.Name, Game.Name);
	ReportWindow = Candidate;
	Game.Sequence = Report.Sequence;
	Game.Result = Report.Result;
	Report = Game;
	UINT Delay = Update(Tv);
	SetThreadDpiAwarenessContext(Old);
	if (Delay) GameFitSchedule(Receiver, Delay);
	return Changed || Report.Sequence != Game.Sequence;
}

void GameFitEnd(void)
{
	DPI_AWARENESS_CONTEXT Old = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	Restore();
	if (Old) SetThreadDpiAwarenessContext(Old);
}
