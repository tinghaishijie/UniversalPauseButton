// cl /nologo /utf-8 /Gy /DUNICODE /D_UNICODE tests\StreamFocusTest.c Display.c Tv.c TabletDisplay.c user32.lib shell32.lib advapi32.lib /link /OPT:REF
// Simulated foreground events only. No real windows, Steam or display changes.
#include <Windows.h>
#include <shellapi.h>
#include <assert.h>
#include <stdio.h>
#include "../SteamKeys.h"
#include "../Display.h"

#define GAME ((HWND)1)
#define BROWSER ((HWND)2)
#define STEAM ((HWND)3)
#define DESK ((HWND)4)
#define BAR ((HWND)5)
#define LOCK_SCREEN ((HWND)6)
static HWND TestFront, Picture, Gone;
static BOOL Minimized, Active = TRUE;
static int Opens, Show, Activations;
static DWORD InputTime;
static ULONGLONG Clock = 100;
static DWORD Owner(HWND Window, DWORD* Pid)
{
	if (!Window || Window == Gone) return 0;
	*Pid = HandleToULong(Window);
	return 1;
}
static BOOL ImageName(HANDLE Process, wchar_t* Path, DWORD* Size)
{
	const wchar_t* Names[] = { L"", L"game.exe", L"browser.exe", L"steamwebhelper.exe",
		L"explorer.exe", L"GameBar.exe", L"LockApp.exe" };
	return wcscpy_s(Path, *Size, Names[HandleToULong(Process)]) == 0;
}
static BOOL Focus(HWND Window)
{
	Activations++;
	TestFront = Window;
	return TRUE;
}
static HINSTANCE Launch(const wchar_t* Url, int How)
{
	assert(!wcscmp(Url, L"steam://open/bigpicture"));
	Opens++;
	Show = How;
	Picture = STEAM;
	return (HINSTANCE)42;
}
static LRESULT Message(UINT Msg, WPARAM W, LPARAM L, DWORD_PTR* Reply)
{
	if (Msg == WM_STREAM_FOREGROUND) *Reply = (DWORD_PTR)SteamStreamForeground(TRUE);
	else if (Msg == WM_STREAM_GUARD) SteamGuardStreamApp((STREAM_APP){ (HWND)W, (DWORD)L });
	else abort();
	return 1;
}
#define GetForegroundWindow() TestFront
#define GetWindowThreadProcessId Owner
#define GetShellWindow() DESK
#define GetClassNameW(w,c,n) 0
#define OpenProcess(a,b,p) ULongToHandle(p)
#define QueryFullProcessImageNameW(p,f,s,n) ImageName(p,s,n)
#define CloseHandle(h) TRUE
#define GetLastInputInfo(i) ((i)->dwTime = InputTime, TRUE)
#define GetTickCount64() Clock
#define IsWindowVisible(w) ((w) != Gone)
#define IsIconic(w) ((w) == STEAM && Minimized)
#define ShowWindowAsync(w,s) (Show = (s), TRUE)
#define SetForegroundWindow Focus
#define FindWindowW(c,t) ((HWND)7)
#define SendMessageTimeoutW(h,m,w,l,f,t,r) Message(m,w,l,r)
#define ShellExecuteW(h,v,u,p,d,s) Launch(u,s)
#define TvLog TestLog
#define TvStreamHookIsSet TestActive
#define DisplayFakeMode TestMode
int TestMode(void) { return -1; }
void TestLog(const wchar_t* Format, ...) {}
BOOL TestActive(void) { return Active; }
#include "../SteamKeys.c"
#define SteamBigPictureWindow() Picture
#define Sleep(ms) ((void)0)
#define GetFileAttributesW(p) INVALID_FILE_ATTRIBUTES
#define TvDataPath(n,p,c) TRUE
#include "../Stream.c"
void FrameGenFollowScreen(const TV_CONFIG* Tv) { abort(); }
void WindowLayoutBefore(void) { abort(); }
void WindowLayoutAfter(BOOL Monitor) { abort(); }

static void Switch(HWND Window)
{
	TestFront = Window;
	SteamTrackForeground(Window);
}

int main(void)
{
	Switch(GAME);
	STREAM_APP App = StreamForeground();
	assert(App.Window == GAME);
	Picture = STEAM;
	OpenBigPicture(App, FALSE);
	assert(!Opens && !Activations && !Show && TestFront == GAME);
	Minimized = TRUE;
	OpenBigPicture(App, FALSE);
	assert(!Opens && !Activations && Show == SW_SHOWNOACTIVATE);
	Minimized = FALSE;
	puts("PASS: existing and minimized Big Picture stay behind the game");

	Picture = NULL;
	OpenBigPicture(App, FALSE);
	assert(Opens == 1 && Show == SW_SHOWNOACTIVATE && !Activations);
	Switch(STEAM);
	assert(TestFront == GAME && Activations == 1);
	Switch(STEAM);
	assert(TestFront == STEAM && Activations == 1);
	puts("PASS: missing Big Picture opens, late Steam focus is returned once");

	Switch(BROWSER);
	Switch(BAR);
	assert(StreamForeground().Window == BROWSER);
	SteamPictureSuspend(TRUE);
	Switch(LOCK_SCREEN);
	SteamPictureSuspend(FALSE);
	Switch(DESK);
	assert(StreamForeground().Window == BROWSER);
	Gone = BROWSER;
	assert(!StreamForeground().Window);
	Gone = NULL;
	Clock += 21000;
	assert(!StreamForeground().Window);
	OpenBigPicture(StreamForeground(), FALSE);
	assert(TestFront == STEAM && Show == SW_SHOWNORMAL && Opens == 2);
	puts("PASS: overlay, wake, closed window, expired wake and desktop");

	Switch(GAME);
	OpenBigPicture(App, TRUE);
	InputTime++;
	Switch(STEAM);
	assert(TestFront == STEAM);
	SteamGuardStreamApp(App);
	Switch(BROWSER);
	assert(!SteamReturnToApp(App));
	Switch(STEAM);
	assert(TestFront == STEAM);
	SteamGuardStreamApp(App);
	Clock += 6000;
	Switch(STEAM);
	assert(TestFront == STEAM);
	SteamGuardStreamApp(App);
	Active = FALSE;
	Switch(STEAM);
	assert(TestFront == STEAM);
	assert(!SteamReturnToApp((STREAM_APP){ GAME, 88 }));
	puts("PASS: input, another app, timeout, disconnect and stale PID cancel focus recovery");
	return 0;
}
