// cl /nologo /utf-8 /Gy tests\FrameGenTrayTest.c user32.lib shell32.lib advapi32.lib /link /OPT:REF
// Simulate startup on the desktop. No real windows or processes are changed.
#include <Windows.h>
#include <assert.h>
#include <stdio.h>
#include <wchar.h>

static ULONGLONG Clock;
static BOOL Xbox, Missing;
static int Hides;
#define FIRST ((HWND)1)
#define SECOND ((HWND)2)
#define OVERLAY ((HWND)3)

static HWND Panel(void)
{
	if (Missing || Clock < 1500) return NULL;
	if (Clock < 2600) return FIRST;
	if (Clock < 3000) return NULL; // gap while restarting as admin
	return SECOND;
}

static BOOL Visible(HWND Window)
{
	if (Window == FIRST) return Hides == 0;
	if (Window == SECOND) return (Clock >= 6800 && Hides == 1) || Clock >= 7800;
	return TRUE;
}

static BOOL Hide(HWND Window, int Command)
{
	assert(Window == Panel() && Visible(Window) && Command == SW_HIDE);
	assert(Clock < 7500);
	Hides++;
	return TRUE;
}

static void Enumerate(WNDENUMPROC Visit, LPARAM Out)
{
	// The overlay must be rejected before the process lookup.
	assert(Visit(OVERLAY, Out));
	*(HWND*)Out = Panel();
}

#define GetTickCount64() Clock
#define Sleep(ms) (Clock += (ms))
#define MsgWaitForMultipleObjectsEx(n,h,ms,q,f) (Clock += (ms), WAIT_TIMEOUT)
#define SetWinEventHook(...) NULL
#define EnumWindows Enumerate
#define GetClassNameW(w,s,n) swprintf_s(s,n,L"LosslessScaling")
#define IsWindow(w) ((w) == Panel())
#define IsWindowVisible Visible
#define IsIconic(w) FALSE
#define IsZoomed(w) Xbox
#define ShowWindowAsync Hide
#define SetWindowPos(...) abort()
#include "../FrameGen.c"

BOOL XboxModeQuery(void) { return Xbox; }
BOOL IsGameBarProcessId(DWORD Pid) { (void)Pid; return FALSE; }
int DisplayFakeMode(void) { return -1; }
void TvLog(const wchar_t* Format, ...) { (void)Format; }
BOOL StreamPending(void) { return FALSE; }
int StreamSettledTarget(const TV_CONFIG* Tv) { (void)Tv; return DISPLAY_TARGET_MONITOR; }

int main(void)
{
	wchar_t Report[240];
	for (Xbox = FALSE; Xbox <= TRUE; Xbox++)
	{
		Clock = Hides = 0;
		KeepInTray(Report, _countof(Report));
		assert(Hides == 2 && Clock >= 7500 && Clock < 7600);
		assert(wcsstr(Report, L"final state hidden"));
		Clock = 8000;
		assert(Visible(SECOND));
		if (!Xbox) assert(!FrameGenTray() && Visible(SECOND));
	}
	Missing = TRUE;
	Clock = Hides = 0;
	KeepInTray(Report, _countof(Report));
	assert(!Hides && Clock >= LS_WINDOW_WAIT_MS && Clock < LS_WINDOW_WAIT_MS + 100);
	assert(wcsstr(Report, L"final state absent"));
	puts("Frame generation panel checks passed.");
	return 0;
}
