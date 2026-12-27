// cl /nologo /utf-8 /DUNICODE /D_UNICODE tests\GameFitTest.c user32.lib gdi32.lib advapi32.lib
// All windows, process identities and registry changes below are simulated.
#include <Windows.h>
#include <shlwapi.h>
#include <assert.h>
#include <stdio.h>
static HWND Game = (HWND)101;
static DWORD Saved[2];
static int Writes;
static DWORD FakePid = 99;
static const wchar_t* FakeClass = L"UnrealWindow";
static const wchar_t* OverridePath;
static wchar_t Marked[1024];
static DWORD ManualMode;
static BOOL Image(wchar_t* Path, DWORD Length)
{
	if (OverridePath) return wcscpy_s(Path, Length, OverridePath) == 0;
	return wcscpy_s(Path, Length, FakePid == 99 ? L"D:\\Games\\DaveTheDiver.exe" : L"E:\\Games\\Other.exe") == 0;
}
static LSTATUS ReadMode(const wchar_t* Key, const wchar_t* Name, DWORD* Data)
{
	if (wcsstr(Key, L"MarkedGames"))
	{
		if (_wcsicmp(Marked, Name)) return ERROR_FILE_NOT_FOUND;
		*Data = ManualMode;
		return ERROR_SUCCESS;
	}
	if (!_wcsicmp(Name,L"DaveTheDiver.exe")) *Data = Saved[0];
	else if (!_wcsicmp(Name,L"Other.exe")) *Data = Saved[1];
	else return ERROR_FILE_NOT_FOUND;
	return *Data ? ERROR_SUCCESS : ERROR_FILE_NOT_FOUND;
}
static LSTATUS SaveMode(const wchar_t* Key, const wchar_t* Name, DWORD* Data)
{
	if (wcsstr(Key,L"MarkedGames"))
	{
		wcscpy_s(Marked, _countof(Marked), Name);
		ManualMode = *Data;
	}
	else Saved[_wcsicmp(Name, L"DaveTheDiver.exe") != 0] = *Data;
	Writes++;
	return ERROR_SUCCESS;
}
static LSTATUS RemoveMark(const wchar_t* Key, const wchar_t* Name)
{
	assert(wcsstr(Key, L"MarkedGames") && !_wcsicmp(Marked, Name));
	Marked[0] = 0;
	Writes++;
	return ERROR_SUCCESS;
}
#define GetWindowThreadProcessId(w,p) (*(p)=FakePid,1)
#define GetClassNameW(w,s,n) (wcscpy_s(s,n,FakeClass),12)
#define IsWindowVisible(w) TRUE
#define IsIconic(w) FALSE
#define IsZoomed(w) FALSE
#define GetWindow(w,n) NULL
static LONG TestStyle = WS_OVERLAPPEDWINDOW;
static RECT TestFrame, TestDisplay;
#define GetWindowLongW(w,n) ((n)==GWL_STYLE ? TestStyle : 0)
#define GetWindowRect(w,r) (*(r)=TestFrame,TRUE)
#define GetMonitorInfoW(m,i) ((i)->rcMonitor=TestDisplay,TRUE)
#define IsHungAppWindow(w) FALSE
#define GetClientRect(w,r) SetRect(r, 0, 0, TestFrame.right - TestFrame.left, TestFrame.bottom - TestFrame.top)
#define SetWindowPos(w,b,x,y,cx,cy,f) SetRect(&TestFrame,x,y,(x)+(cx),(y)+(cy))
#define OpenProcess(a,b,p) ((HANDLE)1)
#define CloseHandle(h) TRUE
#define QueryFullProcessImageNameW(h,f,s,n) Image(s,*(n))
#define RegGetValueW(h,k,v,t,a,d,n) ((t) == RRF_RT_REG_SZ ? ERROR_FILE_NOT_FOUND : ReadMode(k,v,(DWORD*)(d)))
#define RegSetKeyValueW(h,k,v,t,d,n) SaveMode(k,v,d)
#define RegDeleteKeyValueW(h,k,v) RemoveMark(k,v)
#define GetForegroundWindow() Game
#include "../GameFit.c"
void TvLog(const wchar_t* Format, ...) { (void)Format; }
int DisplayFakeMode(void) { return 0; }
static int Output = DISPLAY_TARGET_TV;
int DisplayCurrentTarget(const TV_CONFIG* Tv) { (void)Tv; return Output; }

static BOOL Detect(void)
{
	wchar_t Path[1024];
	return Identify(Game, &Report, Path, _countof(Path));
}

int main(void)
{
	TV_CONFIG Config = {0};
	ReportWindow = Fit.Window = Game;
	Fit.Pid = Report.Pid = FakePid;
	Report.Mode = ASPECT_NATIVE;
	TestStyle = WS_POPUP;
	TestDisplay = (RECT){0,0,3840,2160};
	TestFrame = (RECT){0,-123,3840,2283};
	assert(Update(&Config) == 300 && EqualRect(&TestFrame, &TestDisplay));
	assert(Update(&Config) == 2000 && EqualRect(&TestFrame, &TestDisplay));
	Output = DISPLAY_TARGET_VIRTUAL;
	TestDisplay = (RECT){0,0,3040,1904};
	assert(Update(&Config) == 300 && EqualRect(&TestFrame, &TestDisplay));
	assert(Update(&Config) == 2000 && EqualRect(&TestFrame, &TestDisplay));
	Output = DISPLAY_TARGET_TV;
	TestDisplay = (RECT){-1920,0,0,1080};
	assert(Update(&Config) == 300 && EqualRect(&TestFrame, &TestDisplay));
	assert(Update(&Config) == 2000 && EqualRect(&TestFrame, &TestDisplay));
	ZeroMemory(&Fit, sizeof(Fit));
	ZeroMemory(&Report, sizeof(Report));
	TestStyle = WS_OVERLAPPEDWINDOW;
	Saved[0] = ASPECT_LEGACY_WIDE;
	assert(Detect() && Report.Mode == ASPECT_NATIVE && Writes == 0);
	Saved[0] = ASPECT_DEFAULT;
	puts("PASS: exact TV bounds, no crop, old widescreen rules map to native without rewriting");
	assert(GameCandidate(L"UnityWndClass",L"D:\\Title.exe"));
	assert(GameCandidate(L"UnrealWindow",L"D:\\Title.exe"));
	assert(GameCandidate(L"Custom",L"D:\\SteamLibrary\\steamapps\\common\\Game\\Title.exe"));
	assert(ExcludedProgram(L"Chrome_WidgetWin_1",L"Edge.exe"));
	assert(ExcludedProgram(L"CabinetWClass",L"explorer.exe"));
	assert(ExcludedProgram(L"#32770",L"Title.exe"));
	ReportWindow = Game;
	assert(Detect() && Report.Mode == ASPECT_DEFAULT && Report.Kind == GAME_DETECTED);
	GameFitSelect(NULL, Game, ASPECT_LEGACY_WIDE);
	assert(Writes == 0 && Report.Result == 1);
	GameFitSelect(NULL, Game, ASPECT_NATIVE);
	assert(Writes == 1 && Saved[0] == ASPECT_NATIVE && Report.Result == 0);
	FakePid = 100;
	GameFitSelect(NULL, Game, ASPECT_NATIVE);
	assert(Writes == 1 && Report.Result == 1);
	assert(Detect() && Report.Mode == ASPECT_DEFAULT);
	GameFitSelect(NULL, Game, ASPECT_NATIVE);
	assert(Writes == 2 && Saved[1] == ASPECT_NATIVE);
	GameFitSelect(NULL, Game, ASPECT_OFF);
	assert(Writes == 3 && Saved[1] == ASPECT_OFF);
	FakePid = 99;
	assert(Detect() && Report.Mode == ASPECT_NATIVE);
	GameFitSelect(NULL, NULL, ASPECT_NATIVE);
	assert(Writes == 3 && Report.Result == 1);
	puts("PASS: discovery, desktop exclusions, per-game persistence, stale PID, missing target and all choices");
	const wchar_t* Tools[] = { L"Fallout4Launcher.exe", L"dowser.exe", L"UnityCrashHandler64.exe",
		L"CrashReportClient-Win64-Shipping.exe", L"CrashSender1402.exe", L"launcher-installer-windows_2026.15.exe",
		L"crashpad_handler.exe", L"wallpaper64.exe", L"3DMark.exe", L"EpicGamesLauncher.exe" };
	for (size_t i = 0; i < _countof(Tools); ++i) assert(ExcludedProgram(FakeClass, Tools[i]));
	OverridePath = L"D:\\SteamLibrary\\steamapps\\common\\Game\\UnityCrashHandler64.exe";
	assert(!Detect());
	FakeClass = L"Custom";
	OverridePath = L"G:\\EpicGames\\MarvelGOTG\\retail\\gotg.exe";
	assert(Detect() && Report.Kind == GAME_DETECTED);
	assert(GameCandidate(FakeClass, L"E:\\EPIC GAMES\\Title\\Game.exe"));
	assert(GameCandidate(FakeClass, L"E:\\EA Games\\Title\\Game.exe"));
	assert(!GameCandidate(FakeClass, L"E:\\NotEpicGames\\Title\\Game.exe"));
	puts("PASS: EpicGames and Epic Games, other stores, helper exclusion before engine and folder matching");
	OverridePath = L"D:\\Custom\\Title.exe";
	assert(Detect() && Report.Kind == GAME_CANDIDATE);
	GameFitSelect(NULL, Game, ASPECT_NATIVE);
	assert(Writes == 3 && Report.Result == 1);
	GameFitSelect(NULL, Game, GAME_MARK);
	assert(Report.Result == 5 && Writes == 4 && ManualMode == ASPECT_DEFAULT);
	assert(Detect() && Report.Kind == GAME_MARKED && Report.Mode == ASPECT_DEFAULT);
	GameFitSelect(NULL, Game, ASPECT_NATIVE);
	assert(Detect() && Report.Mode == ASPECT_NATIVE);
	OverridePath = L"E:\\Custom\\Title.exe";
	GameFitSelect(NULL, Game, GAME_UNMARK);
	assert(Report.Result == 1 && Writes == 5);
	assert(Detect() && Report.Kind == GAME_CANDIDATE && Report.Mode == ASPECT_DEFAULT);
	OverridePath = L"D:\\Custom\\Title.exe";
	assert(Detect() && Report.Mode == ASPECT_NATIVE);
	GameFitSelect(NULL, Game, GAME_UNMARK);
	assert(Report.Result == 6 && Writes == 6 && !*Marked);
	assert(Detect() && Report.Kind == GAME_CANDIDATE && Report.Mode == ASPECT_DEFAULT);
	assert(Saved[0] == ASPECT_NATIVE && Saved[1] == ASPECT_OFF);
	puts("PASS: mark without resizing, path-specific mode, unmark, stale selection and unchanged legacy rules");
}
