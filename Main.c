// Main.c
// CouchSwitch
// Based on UniversalPauseButton by Joseph Ryan Ries, 2015-2023
// ryanries09@gmail.com
// https://github.com/ryanries/UniversalPauseButton/

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#define WM_TRAYICON (WM_USER + 1)

#include <Windows.h>
#include <stdio.h>
#include <TlHelp32.h>
#include <sddl.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <userenv.h>
#include <powrprof.h>
#include <stddef.h>
#include "Main.h"
#include "resource.h"
#include "Settings.h"
#include "SteamKeys.h"
#include "SteamWarning.h"
#include "BtWake.h"
#include "Stream.h"
#include "WindowLayout.h"
#include "GameFit.h"
#include "MonitorReturn.h"

#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "userenv.lib")

static void TvLogToDebugConsole(const wchar_t* Line);
static void PauseProcess(u32 ProcessId, BOOL Quiet);
static void TvResume(BOOL ByUser);
static BOOL GetWidgetStateFilePath(wchar_t* PathOut, size_t PathOutCount);
static void UnpauseProcess(BOOL Quiet);
static u32 WriteRegistrySettings(const CONFIG* Config);
static BOOL ReadSettingsNumber(HWND Window, int Control, u32 Minimum, u32 Maximum, u32* Value);

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

CONFIG gConfig;
HANDLE gDbgConsole = INVALID_HANDLE_VALUE;
BOOL gIsRunning = TRUE;
HANDLE gMutex;
NOTIFYICONDATA gTrayNotifyIconData;
BOOL gIsPaused;
u32 gPreviouslyPausedProcessId;
u32 gLastForegroundProcessId;
BOOL gPausedBySleep;
HANDLE gPauseSignalEvent = NULL;
HWINEVENTHOOK gForegroundHook = NULL;
wchar_t gPausedProcessName[128];

HWND gMainWindow = NULL;           // Hidden window that receives tray, power and widget messages.
HWND gSettingsWindow = NULL;
BOOL gTrayIconVisible = FALSE;
BOOL gTrayMenuVisible = FALSE;
int gHotkeyId = 1;
BOOL gHotkeyRegistered = FALSE;

// TV integration state. The TV is driven from short-lived worker threads (TV_JOB_*)
// so that slow network calls never stall this thread's message loop and mouse hook.
#define WM_APP_TV_STATE (WM_APP + 3)   // A worker finished: republish the widget state.
enum
{
	TV_JOB_ON,              // Tray menu: TV on + select input.
	TV_JOB_OFF,             // Tray menu: TV off.
	TV_JOB_ON_AFTER_WAKE,   // The PC resumed from sleep.
	TV_JOB_ON_AFTER_BOOT,   // The PC just booted.
	TV_JOB_SWITCH_TOGGLE,   // Monitor <-> TV, whichever is not in use now.
	TV_JOB_SWITCH_TV,
	TV_JOB_SWITCH_MONITOR,
	TV_JOB_RECOVER_TV
};
typedef struct _TV_JOB
{
	int Kind;
	LONG Wake;
	TV_CONFIG Tv;           // Snapshot, so the worker never reads gConfig.
} TV_JOB;
HANDLE gSwitchSignalEvent = NULL;   // The Game Bar widget sets this to switch screens.
HANDLE gFrameGenSignalEvent = NULL; // ...and this to press Lossless Scaling's shortcut.
// Event IDs start at Off (2). The former wide-screen command is retired.
static HANDLE AspectEvents[GAME_UNMARK - ASPECT_OFF + 1];
static void AspectSignals(BOOL Open)
{
	static const wchar_t* Names[] = { L"Global\\CouchSwitchAspectOff", L"Global\\CouchSwitchAspectNative",
		L"Global\\CouchSwitchAspectMark", L"Global\\CouchSwitchAspectUnmark" };
	for (size_t i = 0; i < _countof(AspectEvents); ++i)
	{
		if (AspectEvents[i]) CloseHandle(AspectEvents[i]);
		AspectEvents[i] = Open ? CreateWidgetSignalEvent(Names[i]) : NULL;
	}
}
int gFrameGenPublished = -1;        // The frame generation state the widget was last told.
BOOL gTvFollowsPc = FALSE;          // Decided at suspend: does this sleep/wake involve the TV?
BOOL gTvResumeHandled = TRUE;       // Windows sends two resume messages per wake; act once.

// Windows tells this app in two ways that the PC is going to sleep: with a window message,
// and by calling a function directly from the power manager (see TvPowerNoticeStart). The
// time is short: on 2026-12-16 the PC was asleep one second after the sleep was asked for,
// twice, and the TV's command had not gone out by then. The window message is handed
// from window to window, so it is not counted on alone. Whichever notice comes first
// deals with the TV, and the other one waits for that and does nothing.
// gPowerLock also makes the wake-up wait: the direct notice runs on a thread of its own,
// and when the sleep cuts it short it only finishes after the PC is awake again.
SRWLOCK gPowerLock = SRWLOCK_INIT;
BOOL gSleepHandled = FALSE;         // The TV has been dealt with for the sleep in progress.
HPOWERNOTIFY gPowerNotice = NULL;

// Two clocks read together. The wall clock jumps ahead when the PC wakes; the other one
// only counts the time the PC was awake. Their difference tells whether the PC has slept.
typedef struct _POWER_CLOCK
{
	ULONGLONG Wall;      // Both in units of 100 ns.
	ULONGLONG Awake;
} POWER_CLOCK;

// How the last sleep went, for one line in the log after the wake: when there is no time
// to turn the TV off, that line is the only way to see where the time went.
typedef struct _SLEEP_REPORT
{
	BOOL Valid;          // The TV took part in that sleep.
	BOOL Direct;         // The first notice was the power manager's, not the window message.
	SYSTEMTIME Time;     // When the first notice came.
	POWER_CLOCK First;
	ULONGLONG WorkMs;    // Time awake from the first notice until the TV was dealt with.
	BOOL CutShort;       // The PC was asleep before that was finished.
	BOOL SecondSeen;     // The other notice came as well...
	POWER_CLOCK Second;  // ...at this time.
} SLEEP_REPORT;
SLEEP_REPORT gSleepReport;

// Windows does not count a controller as a person at the PC. So after a wake that it calls
// unattended, a worker watches for a controller that comes on - most likely the one that
// woke the PC - and reports it with this message. WParam: which wake it was watching.
#define RECOVERY_PAD_TIMER 0x5717
#define WM_APP_CONTROLLER (WM_APP + 4)
#define CONTROLLER_WATCH_MS 120000  // As long as Windows waits before it sleeps again.
#define STREAM_SETTLE_MS 20000      // Longer than the streaming host takes to drop a client that is gone.
volatile LONG gWakeCount = 0;       // Counts sleeps, so that a watcher of an earlier wake stops.
BOOL gControllerWatched = FALSE;    // This wake already has its watcher.
volatile LONG gSwitchBusy = 0;      // A monitor <-> TV switch is in progress.

// The widget's TV volume row. Each press sets one of these events. The presses are
// counted here and sent to the TV one after the other by a single worker, so that a
// button held down never has several requests racing each other.
enum { VOLUME_EVENT_DOWN, VOLUME_EVENT_UP, VOLUME_EVENT_MUTE, VOLUME_EVENT_COUNT };
enum { VOLUME_KIND_STEP, VOLUME_KIND_MUTE };
#define VOLUME_MAX_PENDING 10       // Presses that may wait for the TV; more are dropped.
HANDLE gVolumeEvents[VOLUME_EVENT_COUNT];
volatile LONG gVolumeSteps = 0;     // Steps still to send: above zero is up, below is down.
volatile LONG gMuteToggles = 0;     // Mute presses still to send.
volatile LONG gVolumeBusy = 0;      // The volume worker is running.

// What the last volume request came to, published to the widget for its status line.
typedef struct _VOLUME_REPORT
{
	LONG Sequence;          // Counts the reports, so the widget can tell a new one.
	int Kind;               // VOLUME_KIND_*
	int Result;             // TV_OK or what went wrong.
	int Level;              // The TV's volume afterwards, -1 if it does not say.
	int Muted;              // 1 muted, 0 not, -1 if it does not say.
} VOLUME_REPORT;
SRWLOCK gVolumeReportLock = SRWLOCK_INIT;
VOLUME_REPORT gVolumeReport;


int WINAPI wWinMain(_In_ HINSTANCE Instance, _In_opt_ HINSTANCE PrevInstance, _In_ PWSTR CmdLine, _In_ int CmdShow)
{	
	UNREFERENCED_PARAMETER(PrevInstance);
	UNREFERENCED_PARAMETER(CmdShow);

	// The TV integration test starts several processes. Redirect each one's
	// HKCU before loading settings, so an interrupted test cannot leave mock
	// settings, startup entries or widget registrations on the user's account.
	if (GetEnvironmentVariableW(L"COUCHSWITCH_TV_TEST_REGISTRY", NULL, 0))
	{
		HKEY TestRoot;
		if (!GetEnvironmentVariableW(L"COUCHSWITCH_FAKE_STREAM", NULL, 0) ||
			!GetEnvironmentVariableW(L"COUCHSWITCH_DATA_DIR", NULL, 0) ||
			RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\CouchSwitchTvTest", 0,
				KEY_ALL_ACCESS, &TestRoot) != ERROR_SUCCESS) return(1);
		// Keep this handle valid for the lifetime of the process.
		if (RegOverridePredefKey(HKEY_CURRENT_USER, TestRoot) != ERROR_SUCCESS) return(1);
	}

	HMODULE NtDll = NULL;
	MSG WndMsg = { 0 };
	// Tolerate trailing blanks: some launchers (Windows PowerShell's Start-Process, for
	// one) append a space to the arguments.
	size_t SettingsLength = wcslen(L"--settings");
	BOOL ShowSettings = _wcsnicmp(CmdLine, L"--settings", SettingsLength) == 0 &&
		wcsspn(CmdLine + SettingsLength, L" \t") == wcslen(CmdLine + SettingsLength);
	//HHOOK KeyboardHook = NULL;

	// Commands such as --tv-off or --switch-display do their one thing and exit. They
	// work whether or not the app is already running, so handle them before the
	// single-instance check.
	int OneShotExitCode = 0;
	if (RunOneShotCommand(CmdLine, &OneShotExitCode))
	{
		return(OneShotExitCode);
	}

	gMutex = CreateMutexW(NULL, FALSE, APPNAME);

	if (gMutex == NULL)
	{
		MsgBox(L"Failed to create instance mutex! Error 0x%08lx", APPNAME L" Error", MB_OK | MB_ICONERROR, GetLastError());
		goto Exit;
	}
	if (GetLastError() == ERROR_ALREADY_EXISTS)
	{
		HWND ExistingWindow = FindWindowW(APPNAME L"_WndClass", APPNAME L"_Systray_Window");
		if (ExistingWindow != NULL)
		{
			DWORD ProcessId = 0;
			GetWindowThreadProcessId(ExistingWindow, &ProcessId);
			AllowSetForegroundWindow(ProcessId);
			PostMessageW(ExistingWindow, WM_APP_SETTINGS, 0, 0);
		}
		else
		{
			MsgBox(L"The app is already starting. Please try again shortly.", APPNAME, MB_OK | MB_ICONINFORMATION);
		}
		goto Exit;
	}
	if (LoadRegistrySettings() != ERROR_SUCCESS)
	{
		goto Exit;
	}
	if ((NtDll = GetModuleHandleW(L"ntdll.dll")) == NULL)
	{
		MsgBox(L"Unable to locate ntdll.dll!\nError: 0x%08lx", APPNAME L" Error", MB_OK | MB_ICONERROR, GetLastError());
		goto Exit;
	}
	if ((NtSuspendProcess = (_NtSuspendProcess)((void*)GetProcAddress(NtDll, "NtSuspendProcess"))) == NULL)
	{
		MsgBox(L"Unable to locate the NtSuspendProcess procedure in the ntdll.dll module!", APPNAME L" Error", MB_OK | MB_ICONERROR);
		goto Exit;
	}
	if ((NtResumeProcess = (_NtResumeProcess)((void*)GetProcAddress(NtDll, "NtResumeProcess"))) == NULL)
	{
		MsgBox(L"Unable to locate the NtResumeProcess procedure in the ntdll.dll module!", APPNAME L" Error", MB_OK | MB_ICONERROR);
		goto Exit;
	}

	// Always keep a hidden receiver so settings remain accessible without a tray.
	HWND HWnd = NULL;
	{
		WNDCLASSW WndClass = { 0 };

		WndClass.hInstance = Instance;
		WndClass.lpszClassName = APPNAME L"_WndClass";
		WndClass.lpfnWndProc = SysTrayCallback;

		if (RegisterClassW(&WndClass) == 0)
		{
			MsgBox(L"Failed to register WindowClass! Error 0x%08lx", APPNAME L" Error", MB_OK | MB_ICONERROR, GetLastError());
			goto Exit;
		}
	
		HWnd = CreateWindowExW(		
			WS_EX_TOOLWINDOW,		
			WndClass.lpszClassName,
			APPNAME L"_Systray_Window",
			WS_ICONIC,
			CW_USEDEFAULT,
			CW_USEDEFAULT,
			CW_USEDEFAULT,
			CW_USEDEFAULT,
			0,
			0,
			Instance,
			0);
	
		if (HWnd == NULL)
		{
			MsgBox(L"Failed to create window! Error 0x%08lx", APPNAME L" Error", MB_OK | MB_ICONERROR, GetLastError());
			goto Exit;
		}

		gMainWindow = HWnd;
		WindowLayoutInit();
		GameFitSchedule(HWnd, 600);
		TvPowerNoticeStart();
		StreamWatchStart();
		SetTimer(HWnd, RECOVERY_PAD_TIMER, 750, NULL);

		if (!SetTrayIconEnabled(gConfig.TrayIcon))
		{
			MsgBox(L"Failed to register systray icon!", APPNAME L" Error", MB_OK | MB_ICONERROR);
			goto Exit;
		}
	}

	if (RegisterHotKey(NULL, 1, MOD_NOREPEAT | gConfig.PauseKeyModifiers, gConfig.PauseKey) == 0)
	{
		MsgBox(L"Failed to register the pause shortcut! Error 0x%08lx\nChoose another shortcut in Settings.",
			APPNAME L" Error", MB_OK | MB_ICONWARNING, GetLastError());
		ShowSettings = TRUE;
	}
	else
	{
		gHotkeyRegistered = TRUE;
		DbgPrint(L"Registered hotkey 0x%x with modifiers 0x%x.", gConfig.PauseKey, gConfig.PauseKeyModifiers);
	}

	// The Game Bar widget can toggle pausing by signaling a shared named event. This
	// is useful in the Xbox full-screen experience / Game Bar, where you can focus the
	// widget and press A to pause from the Game Bar UI. Create that event so the widget
	// can toggle pausing.
	if (gConfig.WidgetPause)
	{
		gPauseSignalEvent = CreatePauseSignalEvent();
		gSwitchSignalEvent = CreateWidgetSignalEvent(SWITCH_SIGNAL_EVENT_NAME);
		gFrameGenSignalEvent = CreateWidgetSignalEvent(FRAMEGEN_SIGNAL_EVENT_NAME);
		AspectSignals(TRUE);
		CreateVolumeSignalEvents();
		RegisterWidgetLaunchProtocol();
		UpdateWidgetState();
	}

	// TV actions are logged to a file; mirror them to the debug console too.
	TvLogSink = TvLogToDebugConsole;
	SteamBigPictureFillStart();
	if (gConfig.SteamHideXboxButton && !SteamKeysXboxButtonHidden())
	{
		// The setting is on but the mapping has gone from the environment: put it back.
		DWORD HideResult = SteamKeysHideXboxButton(TRUE);
		if (HideResult != ERROR_SUCCESS)
		{
			TvLog(L"Could not hide the Xbox button from Steam (error %lu).", HideResult);
		}
	}
	if (gConfig.XboxModeSkipRestartPrompt)
	{
		// Fill in any missing entry answers, including those absent on older installations.
		XboxModeSkipRestartPrompt(TRUE);
	}
	TvLog(L"%s %s started.", APPNAME, VERSION);
	CursorHideRecover();
	CursorHideApply(gConfig.HideIdleCursor, gConfig.CursorIdleTimeoutMs, gConfig.HideCursorOnlyInXboxMode);
	if (gConfig.BtControllerWake)
	{
		// Pairing the controller again or a Windows update can undo this without a word.
		BT_WAKE_STATE BtState;
		BtWakeQuery(&BtState);
		if (BtState.Armed == 0)
		{
			wchar_t Text[160];
			BtWakeDescribe(&BtState, Text, _countof(Text));
			TvLog(L"Bluetooth controller wake is on, but no controller can wake the PC right now. %s", Text);
		}
	}

	// The user signed in moments ago (rather than starting the app by hand later): bring
	// the TV up with the PC. The time since sign-in is used, not the time since Windows
	// started: with Fast Startup that one is not reset by a shutdown.
	// COUCHSWITCH_TEST_BOOT=1 lets the tests exercise this path without rebooting.
	wchar_t TestBoot[4];
	FILETIME NowTime;
	ULARGE_INTEGER NowTicks;
	GetSystemTimeAsFileTime(&NowTime);
	NowTicks.LowPart = NowTime.dwLowDateTime;
	NowTicks.HighPart = NowTime.dwHighDateTime;
	BOOL JustBooted = NowTicks.QuadPart - TvSessionStartTime() < 5ULL * 60 * 1000 * 10000 ||
		GetEnvironmentVariableW(L"COUCHSWITCH_TEST_BOOT", TestBoot, _countof(TestBoot)) == 1;
	if (TvIsConfigured(&gConfig.Tv) && gConfig.Tv.OnAtStartup && JustBooted && !StreamPending())
	{
		StartTvJob(TV_JOB_ON_AFTER_BOOT);
	}

	// Add or remove this app from the per-user startup (HKCU Run) key so it launches
	// automatically when the user signs in, according to the Autostart registry setting.
	u32 AutostartResult = UpdateAutostartRegistration(&gConfig);
	if (AutostartResult != ERROR_SUCCESS)
	{
		MsgBox(L"Failed to update Windows startup registration! Error 0x%08lx", APPNAME L" Error", MB_OK | MB_ICONERROR, AutostartResult);
	}

	u32 LastWidgetCheckTick = 0;

	// Track foreground changes via an event hook instead of polling GetForegroundWindow()
	// every tick, so the main loop can block instead of busy-spinning. The callback runs
	// out-of-context on this thread while it pumps messages (no injected DLL / extra thread).
	// Keep foreground tracking ready when these settings are enabled at runtime.
	{
		gForegroundHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
			NULL, ForegroundChangeProc, 0, 0,
			WINEVENT_OUTOFCONTEXT);

		if (gForegroundHook == NULL)
		{
			// Graceful degradation: without the hook we won't track foreground changes,
			// so on sleep we fall back to whatever GetForegroundWindow() returns then.
			DbgPrint(L"SetWinEventHook(EVENT_SYSTEM_FOREGROUND) failed; foreground tracking disabled.");
		}

		SteamKeysEnable(gConfig.SteamSelectKeys && gForegroundHook != NULL);

		// The hook only fires on *changes*, so seed the current foreground process now.
		// Otherwise, if a game is already in the foreground when we start and the user
		// sleeps without ever switching windows, gLastForegroundProcessId would stay 0
		// and nothing would be auto-paused on sleep.
		HWND InitialForeground = GetForegroundWindow();
		SteamTrackForeground(InitialForeground);
		if (InitialForeground != NULL)
		{
			u32 InitialProcessId = 0;
			GetWindowThreadProcessId(InitialForeground, &InitialProcessId);
			if (InitialProcessId != 0 &&
				InitialProcessId != GetCurrentProcessId() &&
				!IsGameBarProcessId(InitialProcessId))
			{
				gLastForegroundProcessId = InitialProcessId;
			}
		}
	}

	if (ShowSettings)
	{
		OpenSettings();
	}

	while (gIsRunning)
	{
		// Block until something we care about happens: a window/thread message
		// (WM_HOTKEY, WM_POWERBROADCAST, WM_TRAYICON, or a WinEvent callback), the
		// Game Bar widget's pause signal, or the widget-state recheck timeout. This
		// replaces the old Sleep(5) busy-poll so an idle app parks the CPU.
		DWORD HandleCount = 0;
		DWORD PauseIndex = MAXDWORD;
		DWORD SwitchIndex = MAXDWORD;
		DWORD FrameGenIndex = MAXDWORD;
		DWORD VolumeIndex[VOLUME_EVENT_COUNT];
		HANDLE WaitHandles[3 + VOLUME_EVENT_COUNT + _countof(AspectEvents)];
		DWORD AspectIndex[_countof(AspectEvents)];
		if (gPauseSignalEvent != NULL)
		{
			PauseIndex = HandleCount;
			WaitHandles[HandleCount++] = gPauseSignalEvent;
		}
		if (gSwitchSignalEvent != NULL)
		{
			SwitchIndex = HandleCount;
			WaitHandles[HandleCount++] = gSwitchSignalEvent;
		}
		if (gFrameGenSignalEvent != NULL)
		{
			FrameGenIndex = HandleCount;
			WaitHandles[HandleCount++] = gFrameGenSignalEvent;
		}
		for (size_t i = 0; i < _countof(AspectEvents); ++i)
		{
			AspectIndex[i] = AspectEvents[i] ? HandleCount : MAXDWORD;
			if (AspectEvents[i]) WaitHandles[HandleCount++] = AspectEvents[i];
		}
		for (int i = 0; i < VOLUME_EVENT_COUNT; i++)
		{
			VolumeIndex[i] = MAXDWORD;
			if (gVolumeEvents[i] != NULL)
			{
				VolumeIndex[i] = HandleCount;
				WaitHandles[HandleCount++] = gVolumeEvents[i];
			}
		}

		DWORD Timeout = INFINITE;
		if (gConfig.WidgetPause)
		{
			u32 Elapsed = GetTickCount() - LastWidgetCheckTick;
			Timeout = (Elapsed >= 5000) ? 0 : (5000 - Elapsed);
		}

		DWORD WaitResult = MsgWaitForMultipleObjectsEx(HandleCount, WaitHandles, Timeout,
			QS_ALLINPUT, MWMO_INPUTAVAILABLE);

		int VolumeSignal = -1;
		DWORD Aspect = 0;
		for (DWORD i = 0; i < _countof(AspectEvents); ++i)
			if (AspectIndex[i] != MAXDWORD && WaitResult == WAIT_OBJECT_0 + AspectIndex[i]) Aspect = ASPECT_OFF + i;
		for (int i = 0; i < VOLUME_EVENT_COUNT; i++)
		{
			if (VolumeIndex[i] != MAXDWORD && WaitResult == WAIT_OBJECT_0 + VolumeIndex[i])
			{
				VolumeSignal = i;
			}
		}

		if (WaitResult == WAIT_OBJECT_0 + HandleCount)
		{
			// Window/thread messages are available. Draining them dispatches
			// WM_POWERBROADCAST (SysTrayCallback) and the WinEvent foreground callback.
			while (PeekMessageW(&WndMsg, NULL, 0, 0, PM_REMOVE))
			{
				if (WndMsg.message == WM_QUIT)
				{
					gIsRunning = FALSE;
					break;
				}
				if (WndMsg.message == WM_HOTKEY && WndMsg.wParam == (WPARAM)gHotkeyId)
				{
					HandlePauseKeyPress();
				}

				if (!SteamWarningDialogMessage(&WndMsg) &&
					(gSettingsWindow == NULL || !IsDialogMessageW(gSettingsWindow, &WndMsg)))
				{
					TranslateMessage(&WndMsg);
					DispatchMessageW(&WndMsg);
				}
			}
		}
		else if (PauseIndex != MAXDWORD && WaitResult == WAIT_OBJECT_0 + PauseIndex)
		{
			// The Game Bar widget signaled its pause event, so pause/un-pause works
			// from the Game Bar UI even in the Xbox full-screen experience.
			DbgPrint(L"Pause signal received from Game Bar widget.");
			HandlePauseKeyPress();
		}
		else if (SwitchIndex != MAXDWORD && WaitResult == WAIT_OBJECT_0 + SwitchIndex)
		{
			// The widget's other button: move the picture between the monitor and the TV.
			DbgPrint(L"Switch-display signal received from Game Bar widget.");
			StartTvJob(TV_JOB_SWITCH_TOGGLE);
		}
		else if (FrameGenIndex != MAXDWORD && WaitResult == WAIT_OBJECT_0 + FrameGenIndex)
		{
			// The widget's frame generation row: press Lossless Scaling's shortcut for the
			// game, once Game Bar is out of the way. The widget is told that the press is
			// waiting, and again (WM_APP_TV_STATE) when it has gone out.
			DbgPrint(L"Frame generation signal received from Game Bar widget.");
			FrameGenRequest(gMainWindow, WM_APP_TV_STATE);
			UpdateWidgetState();
		}
		else if (Aspect)
		{
			GameFitSelect(gMainWindow, SteamStreamForeground(TRUE), Aspect);
			UpdateWidgetState();
		}
		else if (VolumeSignal >= 0)
		{
			// The widget's volume row: one step down or up, or mute on or off.
			HandleVolumeSignal(VolumeSignal);
		}
		else if (WaitResult == WAIT_FAILED)
		{
			// Avoid a hot error-loop if the wait keeps failing.
			DbgPrint(L"MsgWaitForMultipleObjectsEx failed! Error 0x%08lx", GetLastError());
			Sleep(50);
		}
		// WAIT_TIMEOUT falls through to the widget-state check below.

		// The widget state file lives in the widget package's LocalState folder, which
		// only exists once the widget is installed. If the widget is installed (or
		// reinstalled) after we start, republish the file so the widget shows we're
		// running instead of "Start", but only when it's actually missing, so we don't
		// write to disk on every recheck while idle.
		if (gConfig.WidgetPause)
		{
			u32 NowTick = GetTickCount();
			if (NowTick - LastWidgetCheckTick >= 5000)
			{
				LastWidgetCheckTick = NowTick;
				RepublishWidgetStateIfMissing();
				// Lossless Scaling started or ended since the widget was last told.
				if (FrameGenState() != gFrameGenPublished)
				{
					UpdateWidgetState();
				}
			}
		}
	}

Exit:
	// Never leave the system with an invisible pointer.
	CursorHideApply(FALSE, gConfig.CursorIdleTimeoutMs, gConfig.HideCursorOnlyInXboxMode);
	if (gIsPaused)
	{
		UnpausePreviouslyPausedProcess();
	}
	if (gSettingsWindow != NULL)
	{
		DestroyWindow(gSettingsWindow);
	}
	UnregisterHotKey(NULL, gHotkeyId);
	SetTrayIconEnabled(FALSE);
	if (gForegroundHook != NULL)
	{
		UnhookWinEvent(gForegroundHook);
		gForegroundHook = NULL;
	}

	if (gConfig.WidgetPause)
	{
		// Remove the widget state file so the Game Bar widget correctly shows the
		// "not running / Start" state once we've exited.
		DeleteWidgetStateFile();
	}

	if (gPauseSignalEvent != NULL)
	{
		CloseHandle(gPauseSignalEvent);
		gPauseSignalEvent = NULL;
	}
	if (gSwitchSignalEvent != NULL)
	{
		CloseHandle(gSwitchSignalEvent);
		gSwitchSignalEvent = NULL;
	}
	if (gFrameGenSignalEvent != NULL)
	{
		CloseHandle(gFrameGenSignalEvent);
		gFrameGenSignalEvent = NULL;
	}
	AspectSignals(FALSE);
	CloseVolumeSignalEvents();
	GameFitEnd();
	TvPowerNoticeStop();
	if (gMainWindow != NULL)
	{
		DestroyWindow(gMainWindow);
	}
	if (gMutex != NULL)
	{
		CloseHandle(gMutex);
	}

	return(0);
}

// Out-of-context WinEvent callback that runs on our own thread while it pumps
// messages, so it needs no injected DLL or extra thread. It records the last
// "real" foreground process (excluding our own and the Xbox Game Bar overlay)
// so that if the system sleeps we know which game process to auto-pause even
// after the foreground window has changed to the lock screen / LogonUI. This
// replaces the old per-tick GetForegroundWindow() poll in the main loop.
void CALLBACK ForegroundChangeProc(HWINEVENTHOOK Hook, DWORD Event, HWND Window, LONG IdObject, LONG IdChild, DWORD IdEventThread, DWORD EventTime)
{
	UNREFERENCED_PARAMETER(Hook);
	UNREFERENCED_PARAMETER(IdObject);
	UNREFERENCED_PARAMETER(IdChild);
	UNREFERENCED_PARAMETER(IdEventThread);
	UNREFERENCED_PARAMETER(EventTime);

	if (Event != EVENT_SYSTEM_FOREGROUND) return;
	// Our own dialogs must also suspend Select. Keep those events out of
	// the other foreground handlers, as WINEVENT_SKIPOWNPROCESS used to do.
	SteamKeysForegroundChanged();
	u32 ForegroundProcessId = 0;
	if (Window == NULL || !GetWindowThreadProcessId(Window, &ForegroundProcessId) ||
		ForegroundProcessId == GetCurrentProcessId()) return;

	WindowLayoutForeground(gMainWindow, Window);
	SteamTrackForeground(Window);
	GameFitSchedule(gMainWindow, 180);
	if (gIsPaused)
	{
		return;
	}

	if (ForegroundProcessId != 0 &&
		ForegroundProcessId != gLastForegroundProcessId &&
		!IsGameBarProcessId(ForegroundProcessId))
	{
		gLastForegroundProcessId = ForegroundProcessId;
	}
}

void HandlePauseKeyPress(void)
{
	u32 ProcessId = 0;

	// Toggle: if something is currently paused, un-pause it.
	if (gIsPaused)
	{
		UnpausePreviouslyPausedProcess();
		return;
	}

	// Either we configured it to pause a specified process, or we will pause
	// the currently in-focus foreground window.
	if (wcslen(gConfig.ProcessNameToPause) > 0)
	{
		DbgPrint(L"Pause key pressed. Attempting to pause named process %s...", gConfig.ProcessNameToPause);
		ProcessId = FindProcessIdByName(gConfig.ProcessNameToPause);
		if (ProcessId == 0)
		{
			DbgPrint(L"Unable to locate any process with the name %s!", gConfig.ProcessNameToPause);
			return;
		}
	}
	else
	{
		DbgPrint(L"Pause key pressed. Attempting to pause current foreground window...");
		HWND ForegroundWindow = GetForegroundWindow();
		if (ForegroundWindow == NULL)
		{
			MsgBox(L"Failed to detect foreground window!", APPNAME L" Error", MB_OK | MB_ICONERROR);
			return;
		}
		GetWindowThreadProcessId(ForegroundWindow, &ProcessId);
		if (ProcessId == 0)
		{
			MsgBox(L"Failed to get PID from foreground window! Error code 0x%08lx", APPNAME L" Error", MB_OK | MB_ICONERROR, GetLastError());
			return;
		}
		// On the desktop Game Bar is itself the window in front while its overlay is
		// open, and that is where the widget's Pause button is pressed. What is meant
		// is the program that was in front before it. (In Xbox Mode Game Bar does not
		// become the window in front, so there the game is found directly.)
		if ((ProcessId == GetCurrentProcessId() || IsGameBarProcessId(ProcessId)) && gLastForegroundProcessId != 0)
		{
			DbgPrint(L"Game Bar or this app is in front; pausing the program that was in front before it (PID %d).", gLastForegroundProcessId);
			ProcessId = gLastForegroundProcessId;
		}
	}

	PauseProcessById(ProcessId);
}

// Searches the running processes for one matching the given executable name.
// Returns the PID of the first match, or 0 if not found.
u32 FindProcessIdByName(const wchar_t* ProcessName)
{
	HANDLE ProcessSnapshot = NULL;
	PROCESSENTRY32W ProcessEntry = { sizeof(PROCESSENTRY32W) };
	u32 ProcessId = 0;

	ProcessSnapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (ProcessSnapshot == INVALID_HANDLE_VALUE)
	{
		MsgBox(L"Failed to create snapshot of running processes! Error 0x%08lx", APPNAME L" Error", MB_OK | MB_ICONERROR, GetLastError());
		return(0);
	}

	if (Process32FirstW(ProcessSnapshot, &ProcessEntry) == FALSE)
	{
		MsgBox(L"Failed to retrieve list of running processes! Error 0x%08lx", APPNAME L" Error", MB_OK | MB_ICONERROR, GetLastError());
		CloseHandle(ProcessSnapshot);
		return(0);
	}

	do
	{
		if (_wcsicmp(ProcessEntry.szExeFile, ProcessName) == 0)
		{
			ProcessId = ProcessEntry.th32ProcessID;
			DbgPrint(L"Found process %s with PID %d.", ProcessEntry.szExeFile, ProcessId);
			break;
		}
	} while (Process32NextW(ProcessSnapshot, &ProcessEntry));

	CloseHandle(ProcessSnapshot);
	return(ProcessId);
}

// Returns TRUE if the given PID belongs to a known Xbox Game Bar / overlay process.
// These processes can momentarily become the foreground window (e.g. when the user
// opens the Game Bar overlay with Win+G), and we don't want to accidentally record
// them as the "game" to auto-pause on sleep, nor suspend Game Bar itself.
BOOL IsGameBarProcessId(u32 ProcessId)
{
	// Known Xbox Game Bar related executable names.
	static const wchar_t* GameBarProcessNames[] =
	{
		L"GameBar.exe",
		L"GameBarFTServer.exe",
		L"GameBarElevatedFT_Alias.exe",
		L"GameBarPresenceWriter.exe",
		L"XboxGameBarWidgets.exe",
		L"CouchSwitch.Widget.exe"      // This app's own widget, hosted by Game Bar.
	};

	HANDLE ProcessSnapshot = NULL;
	PROCESSENTRY32W ProcessEntry = { sizeof(PROCESSENTRY32W) };
	BOOL IsGameBar = FALSE;

	if (ProcessId == 0)
	{
		return(FALSE);
	}

	ProcessSnapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (ProcessSnapshot == INVALID_HANDLE_VALUE)
	{
		return(FALSE);
	}

	if (Process32FirstW(ProcessSnapshot, &ProcessEntry))
	{
		do
		{
			if (ProcessEntry.th32ProcessID == ProcessId)
			{
				for (size_t i = 0; i < _countof(GameBarProcessNames); i++)
				{
					if (_wcsicmp(ProcessEntry.szExeFile, GameBarProcessNames[i]) == 0)
					{
						IsGameBar = TRUE;
						break;
					}
				}
				break;
			}
		} while (Process32NextW(ProcessSnapshot, &ProcessEntry));
	}

	CloseHandle(ProcessSnapshot);
	return(IsGameBar);
}

// Suspends all threads of the given process and records it as the currently paused process.
void PauseProcessById(u32 ProcessId)
{
	PauseProcess(ProcessId, FALSE);
}

// Quiet: a failure is written to the log instead of shown in a message box. For the
// sleep and wake handlers, which must not stop at a dialog: nobody is there to close
// it, and what follows it (turning the TV off or on) would wait for that.
static void PauseProcess(u32 ProcessId, BOOL Quiet)
{
	if (ProcessId == GetCurrentProcessId())
	{
		DbgPrint(L"Ignoring pause request for our own settings window.");
		return;
	}
	// NtSuspendProcess only needs PROCESS_SUSPEND_RESUME. Requesting the minimum
	// rights (instead of PROCESS_ALL_ACCESS) lets us pause processes we could not
	// otherwise fully open, and follows least-privilege.
	HANDLE ProcessHandle = OpenProcess(PROCESS_SUSPEND_RESUME, FALSE, ProcessId);
	if (ProcessHandle == NULL)
	{
		if (Quiet)
		{
			TvLog(L"Could not pause process %lu (error %lu); it keeps running.", ProcessId, GetLastError());
		}
		else
		{
			MsgBox(L"Failed to open process %d! Error 0x%08lx", APPNAME L" Error", MB_OK | MB_ICONERROR, ProcessId, GetLastError());
		}
		return;
	}
	NtSuspendProcess(ProcessHandle);
	gIsPaused = TRUE;
	gPreviouslyPausedProcessId = ProcessId;
	GetProcessNameById(ProcessId, gPausedProcessName, _countof(gPausedProcessName));
	UpdateWidgetState();
	CloseHandle(ProcessHandle);
	DbgPrint(L"Process %d paused!", ProcessId);
}

// Called when the system is about to enter sleep/suspend. Automatically pauses the
// game process so that it is frozen while the machine sleeps and can be resumed on wake.
void HandleSystemSuspend(void)
{
	u32 ProcessId = 0;

	if (gConfig.PauseOnSleep == FALSE)
	{
		return;
	}

	// If something is already paused (e.g. the user paused manually), leave it as-is
	// and do not take ownership of the resume, so we don't accidentally un-pause on wake.
	if (gIsPaused)
	{
		DbgPrint(L"System suspending, but a process is already paused. Leaving it untouched.");
		return;
	}

	if (wcslen(gConfig.ProcessNameToPause) > 0)
	{
		DbgPrint(L"System suspending. Attempting to auto-pause named process %s...", gConfig.ProcessNameToPause);
		ProcessId = FindProcessIdByName(gConfig.ProcessNameToPause);
	}
	else
	{
		DbgPrint(L"System suspending. Attempting to auto-pause last foreground process %d...", gLastForegroundProcessId);
		ProcessId = gLastForegroundProcessId;
	}

	if (ProcessId == 0)
	{
		DbgPrint(L"No suitable process found to auto-pause on sleep.");
		return;
	}

	// Skip Steam itself, without falling back to an unrelated background app.
	// Manual pause and the normal wake path keep their existing behavior.
	wchar_t Name[MAX_PATH];
	GetProcessNameById(ProcessId, Name, _countof(Name));
	if (!_wcsicmp(Name, L"steam.exe") || !_wcsicmp(Name, L"steamwebhelper.exe") ||
		!_wcsicmp(Name, L"GameOverlayUI.exe") || !_wcsicmp(Name, L"GameOverlayUI64.exe") ||
		!_wcsicmp(Name, L"SteamService.exe"))
	{
		TvLog(L"Sleep: skipped auto-pause for %s (PID %lu).", Name, ProcessId);
		return;
	}

	PauseProcess(ProcessId, TRUE);
	if (gIsPaused)
	{
		gPausedBySleep = TRUE;
		DbgPrint(L"Auto-paused process %d due to system sleep.", ProcessId);
	}
}

// Called when the system resumes from sleep. Automatically un-pauses the process that
// we paused on sleep (but not one the user paused manually).
void HandleSystemResume(void)
{
	if (gConfig.PauseOnSleep == FALSE)
	{
		return;
	}

	if (gIsPaused && gPausedBySleep)
	{
		DbgPrint(L"System resumed. Auto-un-pausing process %d.", gPreviouslyPausedProcessId);
		UnpauseProcess(TRUE);
		gPausedBySleep = FALSE;
	}
}

// Creates the named event that lets the Xbox Game Bar widget toggle the pause state.
// See CreateWidgetSignalEvent for who may signal it.
HANDLE CreatePauseSignalEvent(void)
{
	return(CreateWidgetSignalEvent(PAUSE_SIGNAL_EVENT_NAME));
}

// TRUE when the events that exist were created with the widget's package named in them.
// FALSE while the widget is not installed: then only the user's own programs may signal,
// and the events are made again once the widget turns up (RepublishWidgetStateIfMissing).
static BOOL gWidgetEventsOpenToWidget = FALSE;

// The signed-in user's SID as text, for a security descriptor.
static BOOL CurrentUserSidString(wchar_t* Text, size_t TextCount)
{
	HANDLE Token = NULL;
	BYTE Buffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
	DWORD Size = 0;
	wchar_t* Sid = NULL;
	BOOL Ok = FALSE;

	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &Token))
	{
		return(FALSE);
	}
	if (GetTokenInformation(Token, TokenUser, Buffer, sizeof(Buffer), &Size) &&
		ConvertSidToStringSidW(((TOKEN_USER*)Buffer)->User.Sid, &Sid))
	{
		Ok = wcscpy_s(Text, TextCount, Sid) == 0;
		LocalFree(Sid);
	}
	CloseHandle(Token);
	return(Ok);
}

// The SID of the widget's package as text. A package's SID follows from its family name,
// which is the name of its folder under Packages. FALSE while the widget is not installed.
static BOOL WidgetPackageSidString(wchar_t* Text, size_t TextCount)
{
	static const wchar_t Marker[] = L"\\Packages\\";
	wchar_t Path[MAX_PATH];
	PSID Sid = NULL;
	wchar_t* SidText = NULL;
	BOOL Ok = FALSE;

	if (!GetWidgetStateFilePath(Path, _countof(Path)))
	{
		return(FALSE);
	}
	wchar_t* Family = wcsstr(Path, Marker);
	if (Family == NULL)
	{
		return(FALSE);
	}
	Family += _countof(Marker) - 1;
	wchar_t* End = wcschr(Family, L'\\');
	if (End == NULL)
	{
		return(FALSE);
	}
	*End = L'\0';
	if (FAILED(DeriveAppContainerSidFromAppContainerName(Family, &Sid)))
	{
		return(FALSE);
	}
	if (ConvertSidToStringSidW(Sid, &SidText))
	{
		Ok = wcscpy_s(Text, TextCount, SidText) == 0;
		LocalFree(SidText);
	}
	FreeSid(Sid);
	return(Ok);
}

// Creates one of the named events the Game Bar widget signals: the pause toggle, the
// switch-display request or a volume button.
//
// Signalling one makes this app pause a program, switch screens or change the TV's
// volume, so only two parties get EVENT_MODIFY_STATE | SYNCHRONIZE (0x100002): the
// signed-in user (for the tests and for anything the user runs), and the widget's own
// package. The widget runs inside an AppContainer and is not covered by the user's
// entry; other packaged apps are not let in. A low mandatory-integrity label
// (S:(ML;;NW;;;LW)) is applied as well: without it the low-integrity AppContainer cannot
// get write access, whatever the access list says. Returns the event handle, or NULL.
HANDLE CreateWidgetSignalEvent(const wchar_t* Name)
{
	SECURITY_ATTRIBUTES SecurityAttributes = { 0 };
	wchar_t User[SECURITY_MAX_SID_STRING_CHARACTERS];
	wchar_t Package[SECURITY_MAX_SID_STRING_CHARACTERS];
	wchar_t Descriptor[2 * SECURITY_MAX_SID_STRING_CHARACTERS + 96];
	SecurityAttributes.nLength = sizeof(SecurityAttributes);
	SecurityAttributes.bInheritHandle = FALSE;

	if (!CurrentUserSidString(User, _countof(User)))
	{
		DbgPrint(L"Could not find the user's SID for widget event '%s'! Error 0x%08lx", Name, GetLastError());
		return(NULL);
	}
	gWidgetEventsOpenToWidget = WidgetPackageSidString(Package, _countof(Package));
	if (gWidgetEventsOpenToWidget)
	{
		swprintf_s(Descriptor, _countof(Descriptor), L"D:(A;;0x100002;;;%s)(A;;0x100002;;;%s)S:(ML;;NW;;;LW)", User, Package);
	}
	else
	{
		swprintf_s(Descriptor, _countof(Descriptor), L"D:(A;;0x100002;;;%s)S:(ML;;NW;;;LW)", User);
	}

	if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
			Descriptor,
			SDDL_REVISION_1,
			&SecurityAttributes.lpSecurityDescriptor,
			NULL) == FALSE)
	{
		DbgPrint(L"Failed to build security descriptor for widget event '%s'! Error 0x%08lx", Name, GetLastError());
		return(NULL);
	}

	// Auto-reset, initially non-signaled: reading it with WaitForSingleObject(..., 0)
	// consumes a single signal so each widget button press toggles pausing exactly once.
	HANDLE Event = CreateEventW(&SecurityAttributes, FALSE, FALSE, Name);
	if (Event == NULL)
	{
		DbgPrint(L"Failed to create widget event '%s'! Error 0x%08lx", Name, GetLastError());
	}
	else
	{
		DbgPrint(L"Created event '%s' for the Game Bar widget.", Name);
	}

	LocalFree(SecurityAttributes.lpSecurityDescriptor);
	return(Event);
}

// Registers a private URI scheme (couchswitch:) under HKCU\Software\Classes that
// points at this executable, so the Game Bar widget can relaunch the app via
// Game Bar (XboxGameBarWidget.LaunchUriAsync) when it isn't running. Registering under
// HKCU needs no admin.
void RegisterWidgetLaunchProtocol(void)
{
	// The scheme registered under the app's former name is of no use any more.
	RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\" LEGACY_LAUNCH_PROTOCOL);

	wchar_t ExePath[MAX_PATH];
	if (GetModuleFileNameW(NULL, ExePath, _countof(ExePath)) == 0)
	{
		DbgPrint(L"Failed to get module file name for protocol registration! Error 0x%08lx", GetLastError());
		return;
	}

	wchar_t Command[MAX_PATH + 16];
	if (swprintf_s(Command, _countof(Command), L"\"%s\" \"%%1\"", ExePath) < 0)
	{
		return;
	}

	HKEY Key = NULL;
	// HKCU\Software\Classes\couchswitch
	if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\" WIDGET_LAUNCH_PROTOCOL,
			0, NULL, 0, KEY_WRITE, NULL, &Key, NULL) == ERROR_SUCCESS)
	{
		const wchar_t* Description = L"URL:" APPNAME L" Protocol";
		RegSetValueExW(Key, NULL, 0, REG_SZ, (const BYTE*)Description,
			(DWORD)((wcslen(Description) + 1) * sizeof(wchar_t)));
		// The presence of "URL Protocol" marks this key as a URI scheme handler.
		RegSetValueExW(Key, L"URL Protocol", 0, REG_SZ, (const BYTE*)L"", sizeof(wchar_t));
		RegCloseKey(Key);
	}

	// HKCU\Software\Classes\couchswitch\shell\open\command
	if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\" WIDGET_LAUNCH_PROTOCOL L"\\shell\\open\\command",
			0, NULL, 0, KEY_WRITE, NULL, &Key, NULL) == ERROR_SUCCESS)
	{
		RegSetValueExW(Key, NULL, 0, REG_SZ, (const BYTE*)Command,
			(DWORD)((wcslen(Command) + 1) * sizeof(wchar_t)));
		RegCloseKey(Key);
		DbgPrint(L"Registered '%s:' launch protocol -> %s", WIDGET_LAUNCH_PROTOCOL, ExePath);
	}
	else
	{
		DbgPrint(L"Failed to register launch protocol command key! Error 0x%08lx", GetLastError());
	}
}

// Xbox Mode (the full screen experience) starts a Run-key entry at sign-in only if that
// entry is switched on in its own list; otherwise the entry waits until the user leaves
// for the desktop. Windows Settings keeps the list in
// HKCU\Software\Microsoft\Windows\CurrentVersion\GamingConfiguration\Startup\Run:
// one DWORD per Run value name, 1 for "start it". This is not documented; it is what
// Windows itself writes there. An entry that already exists is left as it is unless
// Overwrite is set, so that switching the app off in that list is not undone every time
// the app starts.
static u32 UpdateXboxModeStartup(BOOL Enabled, BOOL Overwrite)
{
	HKEY Key = NULL;
	LONG Result = RegCreateKeyExW(HKEY_CURRENT_USER,
			L"Software\\Microsoft\\Windows\\CurrentVersion\\GamingConfiguration\\Startup\\Run",
			0, NULL, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, NULL, &Key, NULL);
	if (Result != ERROR_SUCCESS)
	{
		return((u32)Result);
	}

	if (Enabled)
	{
		DWORD On = 1;
		if (Overwrite || RegQueryValueExW(Key, APPNAME, NULL, NULL, NULL, NULL) == ERROR_FILE_NOT_FOUND)
		{
			Result = RegSetValueExW(Key, APPNAME, 0, REG_DWORD, (const BYTE*)&On, sizeof(On));
		}
	}
	else
	{
		Result = RegDeleteValueW(Key, APPNAME);
		if (Result == ERROR_FILE_NOT_FOUND)
		{
			Result = ERROR_SUCCESS;
		}
	}

	RegDeleteValueW(Key, LEGACY_APPNAME);
	RegCloseKey(Key);
	return((u32)Result);
}

// Registers or unregisters the app in the per-user "Run" key
// (HKCU\Software\Microsoft\Windows\CurrentVersion\Run) so Windows starts it
// automatically at sign-in, and in Xbox Mode's own startup list (see above) so that this
// also happens when the PC boots straight into Xbox Mode. Controlled by the Autostart
// registry setting.
u32 UpdateAutostartRegistration(const CONFIG* Config)
{
	HKEY Key = NULL;
	LONG Result = RegCreateKeyExW(HKEY_CURRENT_USER,
			L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
			0, NULL, 0, KEY_SET_VALUE, NULL, &Key, NULL);
	if (Result != ERROR_SUCCESS)
	{
		return((u32)Result);
	}

	if (Config->Autostart)
	{
		wchar_t ExePath[MAX_PATH];
		DWORD Length = GetModuleFileNameW(NULL, ExePath, _countof(ExePath));
		if (Length == 0 || Length >= _countof(ExePath))
		{
			Result = Length == 0 ? (LONG)GetLastError() : ERROR_INSUFFICIENT_BUFFER;
			RegCloseKey(Key);
			return((u32)Result);
		}

		// Quote the path in case it contains spaces.
		wchar_t Command[MAX_PATH + 16];
		swprintf_s(Command, _countof(Command), L"\"%s\" --background", ExePath);
		Result = RegSetValueExW(Key, APPNAME, 0, REG_SZ, (const BYTE*)Command,
			(DWORD)((wcslen(Command) + 1) * sizeof(wchar_t)));
	}
	else
	{
		Result = RegDeleteValueW(Key, APPNAME);
		if (Result == ERROR_FILE_NOT_FOUND)
		{
			Result = ERROR_SUCCESS;
		}
	}

	// Drop the startup entry left by the app's former name; it points at an exe that is gone.
	RegDeleteValueW(Key, LEGACY_APPNAME);
	RegCloseKey(Key);
	if (Result != ERROR_SUCCESS)
	{
		return((u32)Result);
	}
	return(UpdateXboxModeStartup(Config->Autostart != 0, FALSE));
}

// Resolves the Game Bar widget package's LocalState folder (which has a publisher-hash
// suffix on the package name) and writes the full path of the state file into PathOut.
// Returns TRUE if the folder was found. The folder exists only once the widget package
// has been installed for the current user.
static BOOL GetWidgetStateFilePath(wchar_t* PathOut, size_t PathOutCount)
{
	// The widget package's LocalState folder name carries a stable publisher-hash suffix,
	// so once we resolve the full path we cache it and skip re-enumerating the Packages
	// directory on every subsequent call.
	static wchar_t CachedPath[MAX_PATH] = { 0 };
	if (CachedPath[0] != L'\0')
	{
		wcsncpy_s(PathOut, PathOutCount, CachedPath, _TRUNCATE);
		return(TRUE);
	}

	wchar_t LocalAppData[MAX_PATH];
	if (FAILED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, LocalAppData)))
	{
		return(FALSE);
	}

	wchar_t SearchPattern[MAX_PATH];
	if (swprintf_s(SearchPattern, _countof(SearchPattern),
			L"%s\\Packages\\%s*", LocalAppData, WIDGET_PACKAGE_NAME_PREFIX) < 0)
	{
		return(FALSE);
	}

	WIN32_FIND_DATAW FindData = { 0 };
	HANDLE FindHandle = FindFirstFileW(SearchPattern, &FindData);
	if (FindHandle == INVALID_HANDLE_VALUE)
	{
		return(FALSE);
	}

	BOOL Found = FALSE;
	do
	{
		if (FindData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
		{
			if (swprintf_s(PathOut, PathOutCount, L"%s\\Packages\\%s\\LocalState\\%s",
					LocalAppData, FindData.cFileName, WIDGET_STATE_FILE_NAME) >= 0)
			{
				Found = TRUE;
				wcsncpy_s(CachedPath, _countof(CachedPath), PathOut, _TRUNCATE);
			}
			break;
		}
	} while (FindNextFileW(FindHandle, &FindData));

	FindClose(FindHandle);
	return(Found);
}

// Publishes the current pause state and paused process name so the Game Bar widget can
// reflect them. Writes a tiny UTF-16 file into the widget package's LocalState folder:
//   line 1: "0" (running) or "1" (paused)
//   line 2: the paused process's executable name (empty when running)
//   lines 3 to 6: the screen in use and the TV volume row, described below
//   line 7: the frame generation row, described below
//   lines 8 and 9: game PID, saved aspect mode, response sequence and result, then executable name
//   line 10: no target, detected game, unrecognized program or manually marked game
// The widget reads this via ApplicationData.Current.LocalFolder. Safe to call anytime;
// silently does nothing if the widget package isn't installed.
void UpdateWidgetState(void)
{
	if (gConfig.WidgetPause == FALSE)
	{
		return;
	}

	wchar_t FilePath[MAX_PATH];
	if (GetWidgetStateFilePath(FilePath, _countof(FilePath)) == FALSE)
	{
		return;
	}

	// Line 3 tells the widget which screen is in use ("tv" or "monitor") so its second
	// button can offer the other one; line 4 is 1 while a switch is still in progress.
	// Line 5 is 1 when a TV is set up, which is what the volume row needs. Line 6 is the
	// outcome of the last volume request: its number, 0 for a volume step or 1 for mute,
	// the result (0 is success), then the TV's volume and mute state (-1: not known).
	AcquireSRWLockShared(&gVolumeReportLock);
	VOLUME_REPORT Report = gVolumeReport;
	ReleaseSRWLockShared(&gVolumeReportLock);

	// Line 7 is the frame generation row: what Lossless Scaling allows right now (see
	// FRAMEGEN_NONE and the names after it), then the number of the last press that has
	// ended and how it ended (FRAMEGEN_SENT and the names after it).
	FRAMEGEN_REPORT FrameGen;
	FrameGenGetReport(&FrameGen);
	gFrameGenPublished = FrameGen.State;

	// Starts with the UTF-16 LE byte order mark so the widget can read it as Unicode.
	ASPECT_REPORT Aspect;
	GameFitReport(&Aspect);
	wchar_t Contents[320 + MAX_PATH];
	int Length = swprintf_s(Contents, _countof(Contents), L"\xFEFF%d\n%s\n%s\n%d\n%d\n%ld %d %d %d %d\n%d %ld %d\n%lu %lu %lu %lu\n%s\n%lu",
		gIsPaused ? 1 : 0, gIsPaused ? gPausedProcessName : L"",
		DisplayTvIsOnly(&gConfig.Tv) ? L"tv" : L"monitor", gSwitchBusy ? 1 : 0,
		TvIsConfigured(&gConfig.Tv) ? 1 : 0,
		Report.Sequence, Report.Kind, Report.Result, Report.Level, Report.Muted,
		FrameGen.State, FrameGen.Sequence, FrameGen.Result,
		Aspect.Pid, Aspect.Mode, Aspect.Sequence, Aspect.Result, Aspect.Name, Aspect.Kind);
	if (Length < 0)
	{
		return;
	}

	// The widget reads this file several times a second and holds it open for a moment
	// each time, so a write that finds it in use is tried again.
	HANDLE File = INVALID_HANDLE_VALUE;
	for (int Attempt = 0; Attempt < 5; Attempt++)
	{
		File = CreateFileW(FilePath, GENERIC_WRITE, FILE_SHARE_READ, NULL,
			CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
		if (File != INVALID_HANDLE_VALUE || GetLastError() != ERROR_SHARING_VIOLATION)
		{
			break;
		}
		Sleep(5);
	}
	if (File == INVALID_HANDLE_VALUE)
	{
		DbgPrint(L"Failed to write widget state file '%s'! Error 0x%08lx", FilePath, GetLastError());
		return;
	}

	DWORD Written = 0;
	WriteFile(File, Contents, (DWORD)(Length * sizeof(wchar_t)), &Written, NULL);
	CloseHandle(File);
}

// Called periodically from the main loop. The widget state file lives in the widget
// package's LocalState folder, which only exists once the widget is installed. If the
// widget is installed (or reinstalled) after we start, that folder appears with no state
// file, so the widget would show "Start" until the next pause toggle. Republish it, but
// only when the file is actually missing, so we don't rewrite it on every tick while idle.
void RepublishWidgetStateIfMissing(void)
{
	if (gConfig.WidgetPause == FALSE)
	{
		return;
	}

	wchar_t FilePath[MAX_PATH];
	if (GetWidgetStateFilePath(FilePath, _countof(FilePath)) == FALSE)
	{
		return; // Widget not installed yet; nothing to publish.
	}

	// The widget was installed after the events were made: make them again, so that the
	// widget's package is let in (see CreateWidgetSignalEvent).
	wchar_t Package[SECURITY_MAX_SID_STRING_CHARACTERS];
	if (!gWidgetEventsOpenToWidget && gPauseSignalEvent != NULL && WidgetPackageSidString(Package, _countof(Package)))
	{
		CloseHandle(gPauseSignalEvent);
		gPauseSignalEvent = CreatePauseSignalEvent();
		if (gSwitchSignalEvent != NULL)
		{
			CloseHandle(gSwitchSignalEvent);
		}
		gSwitchSignalEvent = CreateWidgetSignalEvent(SWITCH_SIGNAL_EVENT_NAME);
		if (gFrameGenSignalEvent != NULL)
		{
			CloseHandle(gFrameGenSignalEvent);
		}
		gFrameGenSignalEvent = CreateWidgetSignalEvent(FRAMEGEN_SIGNAL_EVENT_NAME);
		AspectSignals(TRUE);
		CloseVolumeSignalEvents();
		CreateVolumeSignalEvents();
	}

	if (GetFileAttributesW(FilePath) == INVALID_FILE_ATTRIBUTES)
	{
		UpdateWidgetState();
	}
}

// Deletes the widget state file (best effort) so the Game Bar widget shows the
// "not running / Start" state after the app exits.
void DeleteWidgetStateFile(void)
{
	wchar_t FilePath[MAX_PATH];
	if (GetWidgetStateFilePath(FilePath, _countof(FilePath)))
	{
		DeleteFileW(FilePath);
	}
}

// Looks up the executable name (e.g. "game.exe") for the given PID and copies it into
// Buffer. Buffer is set to an empty string if the process can't be found.
void GetProcessNameById(u32 ProcessId, wchar_t* Buffer, size_t BufferCount)
{
	HANDLE ProcessSnapshot = NULL;
	PROCESSENTRY32W ProcessEntry = { sizeof(PROCESSENTRY32W) };

	if (Buffer == NULL || BufferCount == 0)
	{
		return;
	}
	Buffer[0] = L'\0';

	ProcessSnapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (ProcessSnapshot == INVALID_HANDLE_VALUE)
	{
		return;
	}

	if (Process32FirstW(ProcessSnapshot, &ProcessEntry))
	{
		do
		{
			if (ProcessEntry.th32ProcessID == ProcessId)
			{
				wcsncpy_s(Buffer, BufferCount, ProcessEntry.szExeFile, _TRUNCATE);
				break;
			}
		} while (Process32NextW(ProcessSnapshot, &ProcessEntry));
	}

	CloseHandle(ProcessSnapshot);
}

void UnpausePreviouslyPausedProcess(void)
{
	UnpauseProcess(FALSE);
}

// Quiet: see PauseProcess.
static void UnpauseProcess(BOOL Quiet)
{
	HANDLE ProcessHandle = NULL;
	DbgPrint(L"Pause key pressed. Attempting to un-pause previously paused PID %d.", gPreviouslyPausedProcessId);

	// NtResumeProcess only needs PROCESS_SUSPEND_RESUME (see PauseProcessById).
	ProcessHandle = OpenProcess(PROCESS_SUSPEND_RESUME, FALSE, gPreviouslyPausedProcessId);
	if (ProcessHandle == NULL)
	{
		// Maybe the previously paused process was killed, no longer exists?
		if (Quiet)
		{
			TvLog(L"Could not resume process %lu (error %lu); it may have ended.", gPreviouslyPausedProcessId, GetLastError());
		}
		else
		{
			MsgBox(L"Failed to open process %d! Error 0x%08lx", APPNAME L" Error", MB_OK | MB_ICONERROR, gPreviouslyPausedProcessId, GetLastError());
		}
	}
	else
	{
		NtResumeProcess(ProcessHandle);
		DbgPrint(L"Un-pause successful.");
	}	
	gIsPaused = FALSE;
	gPausedBySleep = FALSE;
	gPreviouslyPausedProcessId = 0;
	gPausedProcessName[0] = L'\0';
	UpdateWidgetState();
	if (ProcessHandle)
	{
		CloseHandle(ProcessHandle);
	}
}

// The app used to be called UniversalPauseButton and kept its settings under that
// name. On the first start under the new name, bring them over (including the
// encrypted TV key) so nothing has to be set up again. The old key is left alone.
static void MigrateLegacySettings(void)
{
	HKEY NewKey = NULL;
	HKEY OldKey = NULL;

	if (RegOpenKeyExW(HKEY_CURRENT_USER, L"SOFTWARE\\" APPNAME, 0, KEY_READ, &NewKey) == ERROR_SUCCESS)
	{
		RegCloseKey(NewKey);
		return;   // Already has settings of its own.
	}
	if (RegOpenKeyExW(HKEY_CURRENT_USER, L"SOFTWARE\\" LEGACY_APPNAME, 0, KEY_READ, &OldKey) != ERROR_SUCCESS)
	{
		return;   // Nothing to bring over.
	}
	if (RegCreateKeyExW(HKEY_CURRENT_USER, L"SOFTWARE\\" APPNAME, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &NewKey, NULL) == ERROR_SUCCESS)
	{
		RegCopyTreeW(OldKey, NULL, NewKey);
		RegCloseKey(NewKey);
	}
	RegCloseKey(OldKey);
}

u32 LoadRegistrySettings(void)
{
	u32 Result = ERROR_SUCCESS;
	HKEY RegKey = NULL;

	typedef struct _REG_SETTING
	{
		wchar_t* Name;
		u32 DataType;
		void* DefaultValue;
		void* MinValue;
		void* MaxValue;
		void* Destination;
	} REG_SETTING;

	REG_SETTING Settings[] = {
		{	// Debug should always be the first setting loaded.
			.Name = L"Debug",
			.DataType = REG_DWORD,
			.DefaultValue = &(u32) { 0 },
			.MinValue = &(u32) { 0 },
			.MaxValue = &(u32) { 1 },
			.Destination = &gConfig.Debug
		},
		{
			.Name = L"TrayIcon",
			.DataType = REG_DWORD,
			.DefaultValue = &(u32) { 1 },
			.MinValue = &(u32) { 0 },
			.MaxValue = &(u32) { 1 },
			.Destination = &gConfig.TrayIcon
		},
		{
			.Name = L"PauseKey",
			.DataType = REG_DWORD,
			.DefaultValue = &(u32) { 'P' },
			.MinValue = &(u32) { 1 },
			.MaxValue = &(u32) { 0xFE },
			.Destination = &gConfig.PauseKey
		},
		{
			.Name = L"PauseKeyModifiers",
			.DataType = REG_DWORD,
			.DefaultValue = &(u32) { MOD_CONTROL | MOD_SHIFT },
			.MinValue = &(u32) { 0 },
			.MaxValue = &(u32) { 0x000F },  // MOD_ALT|MOD_CONTROL|MOD_SHIFT|MOD_WIN
			.Destination = &gConfig.PauseKeyModifiers
		},
		{
			.Name = L"ProcessNameToPause",
			.DataType = REG_SZ,
			.DefaultValue = &(wchar_t[128]) { L"" },
			.MinValue = NULL,
			.MaxValue = NULL,
			.Destination = &gConfig.ProcessNameToPause
		},
		{
			.Name = L"PauseOnSleep",
			.DataType = REG_DWORD,
			.DefaultValue = &(u32) { 1 },
			.MinValue = &(u32) { 0 },
			.MaxValue = &(u32) { 1 },
			.Destination = &gConfig.PauseOnSleep
		},
		{
			.Name = L"WidgetPause",
			.DataType = REG_DWORD,
			.DefaultValue = &(u32) { 1 },
			.MinValue = &(u32) { 0 },
			.MaxValue = &(u32) { 1 },
			.Destination = &gConfig.WidgetPause
		},
		{
			.Name = L"Autostart",
			.DataType = REG_DWORD,
			.DefaultValue = &(u32) { 0 },
			.MinValue = &(u32) { 0 },
			.MaxValue = &(u32) { 1 },
			.Destination = &gConfig.Autostart
		},
		{
			.Name = L"SteamSelectKeys",
			.DataType = REG_DWORD,
			.DefaultValue = &(u32) { 0 },
			.MinValue = &(u32) { 0 },
			.MaxValue = &(u32) { 1 },
			.Destination = &gConfig.SteamSelectKeys
		},
		{
			.Name = L"SteamHideXboxButton",
			.DataType = REG_DWORD,
			.DefaultValue = &(u32) { 0 },
			.MinValue = &(u32) { 0 },
			.MaxValue = &(u32) { 1 },
			.Destination = &gConfig.SteamHideXboxButton
		},
		{
			.Name = L"BtControllerWake",
			.DataType = REG_DWORD,
			.DefaultValue = &(u32) { 0 },
			.MinValue = &(u32) { 0 },
			.MaxValue = &(u32) { 1 },
			.Destination = &gConfig.BtControllerWake
		},
		{
			.Name = L"XboxModeSkipRestartPrompt",
			.DataType = REG_DWORD,
			.DefaultValue = &(u32) { 0 },
			.MinValue = &(u32) { 0 },
			.MaxValue = &(u32) { 1 },
			.Destination = &gConfig.XboxModeSkipRestartPrompt
		},
		{
			.Name = L"HideIdleCursor",
			.DataType = REG_DWORD,
			.DefaultValue = &(u32) { 1 },
			.MinValue = &(u32) { 0 },
			.MaxValue = &(u32) { 1 },
			.Destination = &gConfig.HideIdleCursor
		},
		{
			.Name = L"CursorIdleTimeoutMs",
			.DataType = REG_DWORD,
			.DefaultValue = &(u32) { 2000 },
			.MinValue = &(u32) { 200 },
			.MaxValue = &(u32) { 60000 },
			.Destination = &gConfig.CursorIdleTimeoutMs
		},
		{
			.Name = L"HideCursorOnlyInXboxMode",
			.DataType = REG_DWORD,
			.DefaultValue = &(u32) { 1 },
			.MinValue = &(u32) { 0 },
			.MaxValue = &(u32) { 1 },
			.Destination = &gConfig.HideCursorOnlyInXboxMode
		},
	};
	MigrateLegacySettings();
	Result = RegCreateKeyExW(HKEY_CURRENT_USER, L"SOFTWARE\\" APPNAME, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &RegKey, NULL);
	if (Result != ERROR_SUCCESS)
	{
		MsgBox(L"Failed to load registry settings!\nError: 0x%08lx", L"Error", MB_OK | MB_ICONERROR, Result);
		goto Exit;
	}

	for (u32 s = 0; s < _countof(Settings); s++)
	{
		switch (Settings[s].DataType)
		{
			case REG_DWORD:
			{
				u32 BytesRead = sizeof(u32);
				Result = RegGetValueW(
					RegKey,
					NULL,
					Settings[s].Name,
					RRF_RT_DWORD,
					NULL,
					Settings[s].Destination,
					&BytesRead);
				if (Result != ERROR_SUCCESS)
				{
					if (Result == ERROR_FILE_NOT_FOUND)
					{
						Result = ERROR_SUCCESS;
						*(u32*)Settings[s].Destination = *(u32*)Settings[s].DefaultValue;
					}
					else
					{
						MsgBox(L"Failed to load registry value '%s'!\nError: 0x%08lx", L"Error", MB_OK | MB_ICONERROR, Settings[s].Name, Result);
						goto Exit;
					}
				}
				else
				{
					if (*(u32*)Settings[s].Destination < *(u32*)Settings[s].MinValue || *(u32*)Settings[s].Destination > *(u32*)Settings[s].MaxValue)
					{
						MsgBox(L"Registry value '%s' was out of range! Using default of %d.", L"Error", MB_OK | MB_ICONWARNING, Settings[s].Name, *(u32*)Settings[s].DefaultValue);
						*(u32*)Settings[s].Destination = *(u32*)Settings[s].DefaultValue;
					}
				}

				// Enable the debug console as early as possible if configured.
				// This is so the debug console can report on the other registry settings.
				if (Settings[s].Destination == &gConfig.Debug)
				{
					if (gConfig.Debug)
					{
						if (AllocConsole() == FALSE)
						{
							MsgBox(L"Failed to allocate debug console!\nError: 0x%08lx", L"Error", MB_OK | MB_ICONERROR, GetLastError());
							goto Exit;
						}
						gDbgConsole = GetStdHandle(STD_OUTPUT_HANDLE);
						if (gDbgConsole == INVALID_HANDLE_VALUE)
						{
							MsgBox(L"Failed to get stdout debug console handle!\nError: 0x%08lx", L"Error", MB_OK | MB_ICONERROR, GetLastError());
							goto Exit;
						}
						DbgPrint(L"%s version %s.", APPNAME, VERSION);
						DbgPrint(L"To disable this debug console, delete the 'Debug' reg setting at HKCU\\SOFTWARE\\%s", APPNAME);
					}
				}

				DbgPrint(L"Using value 0n%d (0x%x) for registry setting '%s'.", *(u32*)Settings[s].Destination, *(u32*)Settings[s].Destination, Settings[s].Name);

				break;
			}
			case REG_SZ:
			{
				u32 BytesRead = 128 * sizeof(wchar_t);
				Result = RegGetValueW(
					RegKey,
					NULL,
					Settings[s].Name,
					RRF_RT_REG_SZ,
					NULL,
					Settings[s].Destination,
					&BytesRead);
				if (Result != ERROR_SUCCESS)
				{
					if (Result == ERROR_FILE_NOT_FOUND)
					{
						Result = ERROR_SUCCESS;						
					}
					else
					{
						MsgBox(L"Failed to load registry value '%s'!\nError: 0x%08lx", L"Error", MB_OK | MB_ICONERROR, Settings[s].Name, Result);
						goto Exit;
					}
				}

				DbgPrint(L"Using value '%s' for registry setting '%s'.", Settings[s].Destination, Settings[s].Name);

				break;
			}
			default:
			{
				MsgBox(L"Registry value '%s' was not of the expected data type!", L"Error", MB_OK | MB_ICONERROR, Settings[s].Name);
				goto Exit;
			}
		}
	}

	// The TV settings live in the same key; missing values keep their defaults.
	TvLoadConfig(RegKey, &gConfig.Tv);

	// This setting acts through the user's environment (see SteamKeys.c). If the mapping
	// is already there, for instance set up by hand, show the setting as on.
	if (SteamKeysXboxButtonHidden())
	{
		gConfig.SteamHideXboxButton = 1;
	}
	// The same goes for this one, which acts through an answer that Windows keeps (see Display.c).
	if (XboxModeRestartPromptSkipped())
	{
		gConfig.XboxModeSkipRestartPrompt = 1;
	}

Exit:
	if (RegKey != NULL)
	{
		RegCloseKey(RegKey);
	}
	return(Result);
}

void MsgBox(const wchar_t* Message, const wchar_t* Caption, u32 Flags, ...)
{
	wchar_t FormattedMessage[1024] = { 0 };
	va_list Args = NULL;

	va_start(Args, Flags);
	_vsnwprintf_s(FormattedMessage, _countof(FormattedMessage), _TRUNCATE, Message, Args);
	va_end(Args);
	DbgPrint(FormattedMessage);
	MessageBoxW(NULL, FormattedMessage, Caption, Flags);
}

void DbgPrint(const wchar_t* Message, ...)
{
	if (gConfig.Debug == FALSE || gDbgConsole == INVALID_HANDLE_VALUE)
	{
		return;
	}

	wchar_t FormattedMessage[1024] = { 0 };
	u32 MsgLen = 0;
	wchar_t TimeString[64] = { 0 };
	SYSTEMTIME Time;
	va_list Args = NULL;

	va_start(Args, Message);
	_vsnwprintf_s(FormattedMessage, _countof(FormattedMessage), _TRUNCATE, Message, Args);
	va_end(Args);

	MsgLen = (u32)wcslen(FormattedMessage);
	FormattedMessage[MsgLen] = '\n';
	FormattedMessage[MsgLen + 1] = '\0';

	GetLocalTime(&Time);
	_snwprintf_s(TimeString, _countof(TimeString), _TRUNCATE, L"[%02d.%02d.%04d %02d.%02d.%02d.%03d] ", Time.wMonth, Time.wDay, Time.wYear, Time.wHour, Time.wMinute, Time.wSecond, Time.wMilliseconds);
	WriteConsoleW(gDbgConsole, TimeString, (u32)wcslen(TimeString), NULL, NULL);
	WriteConsoleW(gDbgConsole, FormattedMessage, (u32)wcslen(FormattedMessage), NULL, NULL);	
}

BOOL SetTrayIconEnabled(BOOL Enabled)
{
	if (Enabled == gTrayIconVisible)
	{
		return(TRUE);
	}
	if (Enabled)
	{
		gTrayNotifyIconData.cbSize = sizeof(gTrayNotifyIconData);
		gTrayNotifyIconData.hWnd = gMainWindow;
		gTrayNotifyIconData.uID = 1982;
		gTrayNotifyIconData.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
		gTrayNotifyIconData.uCallbackMessage = WM_TRAYICON;
		wcscpy_s(gTrayNotifyIconData.szTip, _countof(gTrayNotifyIconData.szTip), APPNAME L" - Settings");
		gTrayNotifyIconData.hIcon = LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDI_ICON1));
		if (gTrayNotifyIconData.hIcon == NULL || !Shell_NotifyIconW(NIM_ADD, &gTrayNotifyIconData))
		{
			return(FALSE);
		}
	}
	else if (!Shell_NotifyIconW(NIM_DELETE, &gTrayNotifyIconData))
	{
		DbgPrint(L"Failed to remove tray icon.");
		return(FALSE);
	}
	gTrayIconVisible = Enabled;
	return(TRUE);
}

typedef struct _SETTING_FIELD
{
	const wchar_t* Name;
	size_t Offset;
	int Control;
} SETTING_FIELD;

#define WIDE_STRING_IMPL(Text) L##Text
#define WIDE_STRING(Text) WIDE_STRING_IMPL(Text)
#define SETTING_FIELD_ENTRY(Name, Control) { WIDE_STRING(#Name), offsetof(CONFIG, Name), Control }
static const SETTING_FIELD gSettingFields[] = {
	SETTING_FIELD_ENTRY(Debug, IDC_DEBUG),
	SETTING_FIELD_ENTRY(TrayIcon, IDC_TRAY_ICON),
	SETTING_FIELD_ENTRY(PauseOnSleep, IDC_PAUSE_ON_SLEEP),
	SETTING_FIELD_ENTRY(WidgetPause, IDC_WIDGET_PAUSE),
	SETTING_FIELD_ENTRY(Autostart, IDC_AUTOSTART),
	SETTING_FIELD_ENTRY(SteamSelectKeys, IDC_STEAM_SELECT),
	SETTING_FIELD_ENTRY(SteamHideXboxButton, IDC_STEAM_XBOX),
	SETTING_FIELD_ENTRY(BtControllerWake, IDC_BT_WAKE),
	SETTING_FIELD_ENTRY(XboxModeSkipRestartPrompt, IDC_XBOX_RESTART),
	SETTING_FIELD_ENTRY(HideIdleCursor, IDC_HIDE_CURSOR),
	SETTING_FIELD_ENTRY(CursorIdleTimeoutMs, 0),
	SETTING_FIELD_ENTRY(HideCursorOnlyInXboxMode, 0),
	SETTING_FIELD_ENTRY(PauseKey, 0),
	SETTING_FIELD_ENTRY(PauseKeyModifiers, 0),
};
#undef SETTING_FIELD_ENTRY
#undef WIDE_STRING
#undef WIDE_STRING_IMPL

static u32 WriteRegistrySettings(const CONFIG* Config)
{
	HKEY Key = NULL;
	LONG Result = RegCreateKeyExW(HKEY_CURRENT_USER, L"SOFTWARE\\" APPNAME,
		0, NULL, 0, KEY_SET_VALUE, NULL, &Key, NULL);
	if (Result != ERROR_SUCCESS)
	{
		return((u32)Result);
	}
	for (u32 i = 0; i < _countof(gSettingFields); i++)
	{
		Result = RegSetValueExW(Key, gSettingFields[i].Name, 0, REG_DWORD,
			(const BYTE*)Config + gSettingFields[i].Offset, sizeof(u32));
		if (Result != ERROR_SUCCESS)
		{
			break;
		}
	}
	if (Result == ERROR_SUCCESS)
	{
		Result = RegSetValueExW(Key, L"ProcessNameToPause", 0, REG_SZ,
			(const BYTE*)Config->ProcessNameToPause,
			(DWORD)((wcslen(Config->ProcessNameToPause) + 1) * sizeof(wchar_t)));
	}
	if (Result == ERROR_SUCCESS)
	{
		Result = (LONG)TvSaveConfig(Key, &Config->Tv);
	}
	RegCloseKey(Key);
	return((u32)Result);
}

BOOL SaveSettings(const CONFIG* Config)
{
	BOOL HotkeyChanged = !gHotkeyRegistered || Config->PauseKey != gConfig.PauseKey ||
		Config->PauseKeyModifiers != gConfig.PauseKeyModifiers;
	int NewHotkeyId = gHotkeyId == 1 ? 2 : 1;
	BOOL HotkeyPrepared = FALSE;
	BOOL ConsolePrepared = FALSE;
	BOOL RegistryTouched = FALSE;
	HWINEVENTHOOK ForegroundHook = NULL;
	HANDLE PauseEvent = NULL;
	u32 Result = ERROR_SUCCESS;
	const wchar_t* Operation = L"apply settings";

	// Prepare fallible resources first; keep the old hotkey alive until commit.
	if (HotkeyChanged)
	{
		Operation = L"register the shortcut (it may already be in use)";
		if (!RegisterHotKey(NULL, NewHotkeyId, MOD_NOREPEAT | Config->PauseKeyModifiers, Config->PauseKey))
		{
			Result = GetLastError();
			goto Failed;
		}
		HotkeyPrepared = TRUE;
	}
	if (Config->WidgetPause && gPauseSignalEvent == NULL)
	{
		Operation = L"enable the Game Bar widget";
		PauseEvent = CreatePauseSignalEvent();
		if (PauseEvent == NULL)
		{
			Result = GetLastError();
			goto Failed;
		}
	}
	if ((Config->PauseOnSleep || Config->SteamSelectKeys) && gForegroundHook == NULL)
	{
		Operation = L"track foreground app changes";
		ForegroundHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
			NULL, ForegroundChangeProc, 0, 0, WINEVENT_OUTOFCONTEXT);
		if (ForegroundHook == NULL)
		{
			Result = GetLastError();
			goto Failed;
		}
	}
	if (Config->Debug && !gConfig.Debug)
	{
		Operation = L"open the debug console";
		if (!AllocConsole())
		{
			Result = GetLastError();
			goto Failed;
		}
		ConsolePrepared = TRUE;
		gDbgConsole = GetStdHandle(STD_OUTPUT_HANDLE);
		if (gDbgConsole == NULL || gDbgConsole == INVALID_HANDLE_VALUE)
		{
			Result = GetLastError();
			goto Failed;
		}
	}
	Operation = L"update the tray icon";
	if (!SetTrayIconEnabled(Config->TrayIcon))
	{
		Result = ERROR_GEN_FAILURE;
		goto Failed;
	}
	Operation = L"save settings to the registry";
	RegistryTouched = TRUE;
	Result = WriteRegistrySettings(Config);
	if (Result != ERROR_SUCCESS)
	{
		goto Failed;
	}
	Operation = L"update Windows startup registration";
	Result = UpdateAutostartRegistration(Config);
	if (Result != ERROR_SUCCESS)
	{
		goto Failed;
	}
	if (Config->Autostart && !gConfig.Autostart)
	{
		// Turned on here just now: that outranks an entry switched off in Xbox Mode's own list.
		Result = UpdateXboxModeStartup(TRUE, TRUE);
		if (Result != ERROR_SUCCESS)
		{
			goto Failed;
		}
	}
	Operation = L"change the Xbox button setting (the environment variable SDL_GAMECONTROLLERCONFIG may already hold other mappings)";
	Result = SteamKeysHideXboxButton(Config->SteamHideXboxButton);
	if (Result != ERROR_SUCCESS)
	{
		goto Failed;
	}
	Operation = L"change Xbox Mode's restart prompt";
	Result = XboxModeSkipRestartPrompt(Config->XboxModeSkipRestartPrompt);
	if (Result != ERROR_SUCCESS)
	{
		goto Failed;
	}
	if (Config->BtControllerWake || gConfig.BtControllerWake)
	{
		// Last, because it cannot be taken back without asking for administrator rights
		// again. Done when the setting changes, and also while it stays on if something is
		// left to do: the wake switch can only be turned on after the restart that the list
		// needs. Nothing is touched while the setting is off and stays off.
		BT_WAKE_STATE BtState;
		BtWakeQuery(&BtState);
		if (BtWakeNeedsChange(&BtState, Config->BtControllerWake))
		{
			Operation = L"turn Bluetooth controller wake on or off (it needs administrator rights)";
			Result = BtWakeChange(Config->BtControllerWake, gSettingsWindow);
			if (Result == ERROR_SUCCESS_REBOOT_REQUIRED)
			{
				Result = ERROR_SUCCESS;   // The settings window says that a restart is needed.
			}
			if (Result != ERROR_SUCCESS)
			{
				goto Failed;
			}
		}
	}

	if (HotkeyPrepared)
	{
		UnregisterHotKey(NULL, gHotkeyId);
		gHotkeyId = NewHotkeyId;
		gHotkeyRegistered = TRUE;
	}
	if (ForegroundHook != NULL)
	{
		gForegroundHook = ForegroundHook;
	}
	if (PauseEvent != NULL)
	{
		gPauseSignalEvent = PauseEvent;
		if (gSwitchSignalEvent == NULL)
		{
			gSwitchSignalEvent = CreateWidgetSignalEvent(SWITCH_SIGNAL_EVENT_NAME);
		}
		if (gFrameGenSignalEvent == NULL)
		{
			gFrameGenSignalEvent = CreateWidgetSignalEvent(FRAMEGEN_SIGNAL_EVENT_NAME);
		}
		AspectSignals(TRUE);
		CreateVolumeSignalEvents();
		RegisterWidgetLaunchProtocol();
	}
	if (!Config->PauseOnSleep && gPausedBySleep && gIsPaused)
	{
		UnpausePreviouslyPausedProcess();
	}
	if (!Config->WidgetPause && gPauseSignalEvent != NULL)
	{
		CloseHandle(gPauseSignalEvent);
		gPauseSignalEvent = NULL;
		if (gSwitchSignalEvent != NULL)
		{
			CloseHandle(gSwitchSignalEvent);
			gSwitchSignalEvent = NULL;
		}
		if (gFrameGenSignalEvent != NULL)
		{
			CloseHandle(gFrameGenSignalEvent);
			gFrameGenSignalEvent = NULL;
		}
		AspectSignals(FALSE);
		CloseVolumeSignalEvents();
		DeleteWidgetStateFile();
	}
	if (!Config->Debug && gConfig.Debug)
	{
		if (!FreeConsole())
		{
			MsgBox(L"Failed to close the debug console. Error 0x%08lx", APPNAME L" Error", MB_OK | MB_ICONWARNING, GetLastError());
		}
		gDbgConsole = INVALID_HANDLE_VALUE;
	}
	gConfig = *Config;
	SteamKeysEnable(gConfig.SteamSelectKeys);
	CursorHideApply(gConfig.HideIdleCursor, gConfig.CursorIdleTimeoutMs, gConfig.HideCursorOnlyInXboxMode);
	if (gConfig.WidgetPause)
	{
		UpdateWidgetState();
	}
	DbgPrint(L"Settings saved and applied.");
	return(TRUE);

Failed:
	if (RegistryTouched)
	{
		u32 RestoreResult = WriteRegistrySettings(&gConfig);
		u32 AutostartResult = UpdateAutostartRegistration(&gConfig);
		SteamKeysHideXboxButton(gConfig.SteamHideXboxButton);
		XboxModeSkipRestartPrompt(gConfig.XboxModeSkipRestartPrompt);
		if (RestoreResult != ERROR_SUCCESS || AutostartResult != ERROR_SUCCESS)
		{
			MsgBox(L"Could not fully restore saved settings (registry: 0x%08lx, startup: 0x%08lx). Please save again before restarting.",
				APPNAME L" Error", MB_OK | MB_ICONERROR, RestoreResult, AutostartResult);
		}
	}
	if (!SetTrayIconEnabled(gConfig.TrayIcon))
	{
		MsgBox(L"Could not restore the tray icon. Run the app again to reopen Settings.", APPNAME L" Error", MB_OK | MB_ICONERROR);
	}
	if (HotkeyPrepared) UnregisterHotKey(NULL, NewHotkeyId);
	if (ForegroundHook != NULL) UnhookWinEvent(ForegroundHook);
	if (PauseEvent != NULL) CloseHandle(PauseEvent);
	if (ConsolePrepared)
	{
		FreeConsole();
		gDbgConsole = INVALID_HANDLE_VALUE;
	}
	wchar_t Error[512];
	swprintf_s(Error, _countof(Error), L"Could not %s.\nError: 0x%08lx\nChanges were not applied.", Operation, Result);
	MessageBoxW(gSettingsWindow, Error, APPNAME L" - Settings", MB_OK | MB_ICONERROR);
	return(FALSE);
}

static BOOL ReadSettingsNumber(HWND Window, int Control, u32 Minimum, u32 Maximum, u32* Value)
{
	BOOL Valid = FALSE;
	UINT Number = GetDlgItemInt(Window, Control, &Valid, FALSE);
	wchar_t Text[32];
	GetDlgItemTextW(Window, Control, Text, _countof(Text));
	for (size_t i = 0; Text[i] != L'\0'; i++)
	{
		if (Text[i] < L'0' || Text[i] > L'9') Valid = FALSE;
	}
	if (!Valid || Number < Minimum || Number > Maximum)
	{
		wchar_t Error[128];
		swprintf_s(Error, _countof(Error), L"Enter a whole number from %lu to %lu.", Minimum, Maximum);
		MessageBoxW(Window, Error, APPNAME L" - Settings", MB_OK | MB_ICONWARNING);
		SetFocus(GetDlgItem(Window, Control));
		SendDlgItemMessageW(Window, Control, EM_SETSEL, 0, -1);
		return(FALSE);
	}
	*Value = Number;
	return(TRUE);
}

static BOOL ReadSettingsControls(HWND Window, CONFIG* Config)
{
	*Config = gConfig;
	for (u32 i = 0; i < _countof(gSettingFields); i++)
	{
		if (gSettingFields[i].Control != 0)
		{
			*(u32*)((BYTE*)Config + gSettingFields[i].Offset) =
				IsDlgButtonChecked(Window, gSettingFields[i].Control) == BST_CHECKED;
		}
	}
	LRESULT Selection = SendDlgItemMessageW(Window, IDC_PAUSE_KEY, CB_GETCURSEL, 0, 0);
	if (Selection == CB_ERR)
	{
		MessageBoxW(Window, L"Select a pause shortcut key.", APPNAME L" - Settings", MB_OK | MB_ICONWARNING);
		return(FALSE);
	}
	Config->PauseKey = (u32)SendDlgItemMessageW(Window, IDC_PAUSE_KEY, CB_GETITEMDATA, (WPARAM)Selection, 0);
	Config->PauseKeyModifiers =
		(IsDlgButtonChecked(Window, IDC_MOD_CTRL) == BST_CHECKED ? MOD_CONTROL : 0) |
		(IsDlgButtonChecked(Window, IDC_MOD_SHIFT) == BST_CHECKED ? MOD_SHIFT : 0) |
		(IsDlgButtonChecked(Window, IDC_MOD_ALT) == BST_CHECKED ? MOD_ALT : 0) |
		(IsDlgButtonChecked(Window, IDC_MOD_WIN) == BST_CHECKED ? MOD_WIN : 0);
	GetDlgItemTextW(Window, IDC_PROCESS_NAME, Config->ProcessNameToPause, _countof(Config->ProcessNameToPause));
	return(TRUE);
}

// Next to the Bluetooth box: what Windows currently does about it (nothing while it is off).
static void ShowBtWakeStatus(HWND Window)
{
	wchar_t Text[160] = L"";
	if (gConfig.BtControllerWake)
	{
		BT_WAKE_STATE State;
		BtWakeQuery(&State);
		BtWakeDescribe(&State, Text, _countof(Text));
	}
	SetDlgItemTextW(Window, IDC_BT_WAKE_STATUS, Text);
}

INT_PTR CALLBACK SettingsCallback(HWND Window, UINT Message, WPARAM WParam, LPARAM LParam)
{
	UNREFERENCED_PARAMETER(LParam);
	switch (Message)
	{
		case WM_INITDIALOG:
		{
			gSettingsWindow = Window;
			SendMessageW(Window, WM_SETICON, ICON_SMALL, (LPARAM)LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDI_ICON1)));
			for (u32 i = 0; i < _countof(gSettingFields); i++)
			{
				if (gSettingFields[i].Control != 0)
				{
					CheckDlgButton(Window, gSettingFields[i].Control,
						*(const u32*)((const BYTE*)&gConfig + gSettingFields[i].Offset) ? BST_CHECKED : BST_UNCHECKED);
				}
			}
			for (UINT Key = 1; Key <= 0xFE; Key++)
			{
				wchar_t Name[80] = { 0 };
				wchar_t Label[112];
				UINT ScanCode = MapVirtualKeyW(Key, MAPVK_VK_TO_VSC_EX);
				LONG KeyData = (LONG)((ScanCode & 0xFF) << 16);
				if ((ScanCode & 0xFF00) != 0) KeyData |= 1 << 24;
				if (ScanCode != 0) GetKeyNameTextW(KeyData, Name, _countof(Name));
				if (Name[0] == L'\0') wcscpy_s(Name, _countof(Name), L"Virtual key");
				swprintf_s(Label, _countof(Label), L"%s (0x%02X)", Name, Key);
				LRESULT Index = SendDlgItemMessageW(Window, IDC_PAUSE_KEY, CB_ADDSTRING, 0, (LPARAM)Label);
				SendDlgItemMessageW(Window, IDC_PAUSE_KEY, CB_SETITEMDATA, (WPARAM)Index, Key);
				if (Key == gConfig.PauseKey)
				{
					SendDlgItemMessageW(Window, IDC_PAUSE_KEY, CB_SETCURSEL, (WPARAM)Index, 0);
				}
			}
			CheckDlgButton(Window, IDC_MOD_CTRL, gConfig.PauseKeyModifiers & MOD_CONTROL ? BST_CHECKED : BST_UNCHECKED);
			CheckDlgButton(Window, IDC_MOD_SHIFT, gConfig.PauseKeyModifiers & MOD_SHIFT ? BST_CHECKED : BST_UNCHECKED);
			CheckDlgButton(Window, IDC_MOD_ALT, gConfig.PauseKeyModifiers & MOD_ALT ? BST_CHECKED : BST_UNCHECKED);
			CheckDlgButton(Window, IDC_MOD_WIN, gConfig.PauseKeyModifiers & MOD_WIN ? BST_CHECKED : BST_UNCHECKED);
			SetDlgItemTextW(Window, IDC_PROCESS_NAME, gConfig.ProcessNameToPause);
			SendDlgItemMessageW(Window, IDC_PROCESS_NAME, EM_SETLIMITTEXT, _countof(gConfig.ProcessNameToPause) - 1, 0);
			ShowBtWakeStatus(Window);
			return(TRUE);
		}
		case WM_COMMAND:
		{
			switch (LOWORD(WParam))
			{
				case IDC_WINDOW_LAYOUT:
					WindowLayoutSettings(Window);
					return(TRUE);
				case IDC_TV_SETTINGS:
					OpenTvSettings(Window);
					return(TRUE);
				case IDOK:
				case IDC_APPLY:
				{
					CONFIG Config;
					if (ReadSettingsControls(Window, &Config) && SaveSettings(&Config))
					{
						SetDlgItemTextW(Window, IDC_SETTINGS_STATUS, L"Saved. All changes are active.");
						ShowBtWakeStatus(Window);
						if (LOWORD(WParam) == IDOK) DestroyWindow(Window);
					}
					return(TRUE);
				}
				case IDCANCEL:
					DestroyWindow(Window);
					return(TRUE);
			}
			if (HIWORD(WParam) == BN_CLICKED || HIWORD(WParam) == EN_CHANGE || HIWORD(WParam) == CBN_SELCHANGE)
			{
				SetDlgItemTextW(Window, IDC_SETTINGS_STATUS, L"Changes take effect when saved. No restart required.");
			}
			break;
		}
		case WM_CLOSE:
			DestroyWindow(Window);
			return(TRUE);
		case WM_DESTROY:
			gSettingsWindow = NULL;
			return(TRUE);
	}
	return(FALSE);
}

void OpenSettings(void)
{
	if (gSettingsWindow == NULL)
	{
		gSettingsWindow = CreateDialogParamW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDD_SETTINGS),
			NULL, SettingsCallback, 0);
		if (gSettingsWindow == NULL)
		{
			MsgBox(L"Failed to open Settings! Error 0x%08lx", APPNAME L" Error", MB_OK | MB_ICONERROR, GetLastError());
			return;
		}
	}
	ShowWindow(gSettingsWindow, IsIconic(gSettingsWindow) ? SW_RESTORE : SW_SHOW);
	SetForegroundWindow(gSettingsWindow);
}

LRESULT CALLBACK SysTrayCallback(_In_ HWND Window, _In_ UINT Message, _In_ WPARAM WParam, _In_ LPARAM LParam)
{
	static BOOL WaitingForDesk;
	LRESULT Result = 0;

	switch (Message)
	{
		case WM_APP_SETTINGS:
			OpenSettings();
			break;
		case WM_APP_STEAM_WARNING:
			SteamWarningFinished();
			break;
		case WM_APP_TV_STATE:
			// A TV worker finished (for example a screen switch): tell the widget.
			UpdateWidgetState();
			break;
		case WM_EMERGENCY_TV:
			if (!gSwitchBusy) StartTvJob(TV_JOB_RECOVER_TV);
			break;
		case WM_APP_CONTROLLER:
			TvHandleControllerAfterWake((LONG)WParam);
			break;
		case WM_STREAM_FOREGROUND:
			Result = (LRESULT)SteamStreamForeground(TRUE);
			break;
		case WM_STREAM_GUARD:
			SteamGuardStreamApp((STREAM_APP){ (HWND)WParam, (DWORD)LParam });
			break;
		case WM_LAYOUT_BEFORE:
			WaitingForDesk = FALSE;
			MonitorReturnCancel();
			WindowLayoutMessage(Window, Message, &gConfig.Tv);
			break;
		case WM_LAYOUT_AFTER:
			SetTimer(Window, RECOVERY_PAD_TIMER, 750, NULL);
			GameFitSchedule(Window, 750);
			WaitingForDesk = WParam && MonitorReturnStart(Window, &gConfig.Tv);
			if (!WaitingForDesk) WindowLayoutMessage(Window, Message, &gConfig.Tv);
			break;
		case WM_DESK_SETTLED:
			if (WaitingForDesk && MonitorReturnFinished(WParam))
			{
				WaitingForDesk = FALSE;
				WindowLayoutMessage(Window, (LParam & DESK_STABLE) ? WM_DESK_SETTLED : WM_LAYOUT_AFTER, &gConfig.Tv);
				if (LParam & DESK_RECHECK_RATE) FrameGenFollowScreen(&gConfig.Tv);
				UpdateWidgetState();
			}
			break;
		case WM_SETTINGCHANGE:
			if (WParam == SPI_SETWORKAREA)
				WindowLayoutMessage(Window, WM_SETTINGCHANGE, &gConfig.Tv);
			Result = DefWindowProcW(Window, Message, WParam, LParam);
			break;
		case WM_TIMER:
			if (WParam == RECOVERY_PAD_TIMER)
			{
				KillTimer(Window, RECOVERY_PAD_TIMER);
				int Target = DisplayCurrentTarget(&gConfig.Tv);
				if (Target == DISPLAY_TARGET_UNKNOWN) SetTimer(Window, RECOVERY_PAD_TIMER, 2000, NULL);
				else SteamKeysRecovery(Target == DISPLAY_TARGET_VIRTUAL ? Window : NULL);
			}
			else if (WParam == GAME_FIT_TIMER)
			{
				if (GameFitTick(Window, &gConfig.Tv, SteamStreamForeground(TRUE))) UpdateWidgetState();
			}
			else if (WParam == GAMEBAR_LAYOUT_TIMER || WParam == LAYOUT_WAKE_TIMER || WParam == LAYOUT_STEAM_TIMER)
				WindowLayoutMessage(Window, (UINT)WParam, &gConfig.Tv);
			else if (Message == WM_TIMER && WParam == LAYOUT_FOCUS_TIMER)
			{
				KillTimer(Window, LAYOUT_FOCUS_TIMER);
				WindowLayoutForeground(NULL, GetForegroundWindow());
			}
			else if (Message != WM_TIMER || WParam == LAYOUT_TIMER)
				WindowLayoutMessage(Window, Message, &gConfig.Tv);
			else Result = DefWindowProcW(Window, Message, WParam, LParam);
			break;
		case WM_DISPLAYCHANGE:
			SetTimer(Window, RECOVERY_PAD_TIMER, 750, NULL);
			GameFitSchedule(Window, 750);
			WindowLayoutMessage(Window, Message, &gConfig.Tv);
			// The set of screens changed, so the widget's "Switch to ..." label may be stale.
			UpdateWidgetState();
			Result = DefWindowProcW(Window, Message, WParam, LParam);
			break;
		case WM_ENDSESSION:
			// WParam: the session really is ending. ENDSESSION_LOGOFF: sign-out, not shutdown.
			if (WParam != 0 && ((u32)LParam & ENDSESSION_LOGOFF) == 0)
			{
				TvHandleShutdown();
			}
			Result = DefWindowProcW(Window, Message, WParam, LParam);
			break;
		case WM_CLOSE:
			gIsRunning = FALSE;
			PostQuitMessage(0);
			break;
		case WM_TRAYICON:
		{
			if (LParam == WM_LBUTTONUP)
			{
				OpenSettings();
			}
			else if (LParam == WM_RBUTTONUP && !gTrayMenuVisible)
			{
				HMENU Menu = CreatePopupMenu();
				if (Menu == NULL)
				{
					MsgBox(L"Failed to create tray menu! Error 0x%08lx", APPNAME L" Error", MB_OK | MB_ICONERROR, GetLastError());
					break;
				}
				// Screen switching works without a configured TV (it then only moves the
				// picture and toggles Xbox Mode); the TV power items need one.
				AppendMenuW(Menu, MF_STRING | (gSwitchBusy ? MF_GRAYED : 0), IDM_SWITCH_DISPLAY,
					DisplayTvIsOnly(&gConfig.Tv) ? L"Switch to monitor" : L"Switch to TV");
				if (TvIsConfigured(&gConfig.Tv))
				{
					AppendMenuW(Menu, MF_STRING, IDM_TV_ON, L"TV on");
					AppendMenuW(Menu, MF_STRING, IDM_TV_OFF, L"TV off");
				}
				AppendMenuW(Menu, MF_SEPARATOR, 0, NULL);
				AppendMenuW(Menu, MF_STRING, IDM_SETTINGS, L"Settings...");
				AppendMenuW(Menu, MF_STRING, IDM_TV_SETTINGS, L"TV and display...");
				AppendMenuW(Menu, MF_STRING, IDM_STEAM_WARNING, L"Steam Xbox warning...");
				AppendMenuW(Menu, MF_SEPARATOR, 0, NULL);
				AppendMenuW(Menu, MF_STRING, IDM_EXIT, L"Exit");
				SetMenuDefaultItem(Menu, IDM_SETTINGS, FALSE);
				POINT Position;
				GetCursorPos(&Position);
				gTrayMenuVisible = TRUE;
				SetForegroundWindow(Window);
				UINT Command = (UINT)TrackPopupMenu(Menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
					Position.x, Position.y, 0, Window, NULL);
				DestroyMenu(Menu);
				gTrayMenuVisible = FALSE;
				PostMessageW(Window, WM_NULL, 0, 0);
				if (Command == IDM_SETTINGS)
				{
					OpenSettings();
				}
				else if (Command == IDM_TV_SETTINGS)
				{
					OpenTvSettings(NULL);
				}
				else if (Command == IDM_STEAM_WARNING)
				{
					SteamWarningOpen(Window);
				}
				else if (Command == IDM_SWITCH_DISPLAY)
				{
					StartTvJob(TV_JOB_SWITCH_TOGGLE);
				}
				else if (Command == IDM_TV_ON)
				{
					StartTvJob(TV_JOB_ON);
				}
				else if (Command == IDM_TV_OFF)
				{
					StartTvJob(TV_JOB_OFF);
				}
				else if (Command == IDM_EXIT)
				{
					PostMessageW(Window, WM_CLOSE, 0, 0);
				}
			}
			break;
		}
		case WM_POWERBROADCAST:
		{
			switch (WParam)
			{
				case PBT_APMSUSPEND:
				{
					// System is about to enter a low-power (sleep/suspend) state.
					// The TV first: its command has to be on its way before the network
					// goes down, and Windows leaves very little time. Freezing the game
					// needs no network.
					TvHandleSuspend(FALSE);
					WindowLayoutPower(Window, FALSE);
					HandleSystemSuspend();
					break;
				}
				case PBT_APMRESUMEAUTOMATIC:
				case PBT_APMRESUMESUSPEND:
				{
					// System has resumed from a low-power state.
					HandleSystemResume();
					TvHandleResume(WParam == PBT_APMRESUMESUSPEND);
					if (WParam == PBT_APMRESUMEAUTOMATIC) WindowLayoutPower(Window, TRUE);
					// Suspend cancelled the monitor check. Release the pending
					// layout after wake instead of waiting for its watchdog.
					if (WaitingForDesk)
					{
						WaitingForDesk = FALSE;
						WindowLayoutMessage(Window, WM_LAYOUT_AFTER, &gConfig.Tv);
					}
					break;
				}
				default:
				{
					break;
				}
			}
			Result = TRUE;
			break;
		}
		default:
		{
			Result = DefWindowProcW(Window, Message, WParam, LParam);
			break;
		}
	}
	return(Result);
}

// ---------------------------------------------------------------------------
// TV integration glue. The TV itself is in Tv.c and the screens in Display.c;
// this part decides *when* to use them and wires them to the rest of the app.
// ---------------------------------------------------------------------------

static void TvLogToDebugConsole(const wchar_t* Line)
{
	DbgPrint(L"%s", Line);
}

// Worker for one TV job. Runs off the main thread because talking to the TV can take
// seconds (and waking it after the PC resumes, the better part of a minute).
// Is a game stream the reason to leave the TV off after this wake or start?
//
// A stream whose start hook ran certainly is. A client that merely looks connected may
// be a leftover: when the PC goes to sleep in the middle of a stream, the streaming
// host still lists that client for some seconds after the wake, until it notices that
// it is gone. So such a client only counts once it has stayed for STREAM_SETTLE_MS.
static BOOL StreamKeepsTvOff(void)
{
	ULONGLONG Deadline = GetTickCount64() + STREAM_SETTLE_MS;
	for (;;)
	{
		if (TvStreamHookIsSet())
		{
			return(TRUE);
		}
		if (TvStreamHostState(NULL) != TV_STREAM_HOST_CLIENT)
		{
			return(FALSE);
		}
		if (GetTickCount64() >= Deadline)
		{
			return(TRUE);
		}
		Sleep(1000);
	}
}

static DWORD WINAPI TvJobThread(LPVOID Parameter)
{
	TV_JOB* Job = (TV_JOB*)Parameter;

	switch (Job->Kind)
	{
		case TV_JOB_ON:
			TvTurnOn(&Job->Tv, 20000, L"tray menu", FALSE);
			break;
		case TV_JOB_OFF:
			TvTurnOff(&Job->Tv, 3000, L"tray menu");
			break;
		case TV_JOB_ON_AFTER_BOOT:
		{
			// The app usually starts before the shell and the screens have settled: Xbox
			// Mode may not be up yet, and a monitor that is slow to wake can leave the TV
			// as Windows' only display for a moment. So with the restriction on, wait (up
			// to two minutes) until "Xbox Mode with the TV as the only display" has held
			// steadily for ten seconds. If the picture is on the monitor, the TV stays off.
			const int Required = Job->Tv.OnlyInXboxTvMode ? 5 : 1;
			ULONGLONG Deadline = GetTickCount64() + 120000;
			int Steady = 0;
			while (Steady < Required && GetTickCount64() < Deadline)
			{
				Steady = TvAutomationAllowed(&Job->Tv) ? Steady + 1 : 0;
				if (Steady < Required)
				{
					Sleep(2000);
				}
			}
			if (Steady < Required)
			{
				wchar_t State[320];
				DisplayDescribe(&Job->Tv, State, _countof(State));
				TvLog(L"PC start: leaving the TV alone (%s).", State);
				break;
			}
		}
		// fall through
		case TV_JOB_ON_AFTER_WAKE:
			if (Job->Wake != gWakeCount) break;
			if (Job->Kind == TV_JOB_ON_AFTER_WAKE && Job->Tv.WakeOnlyForUser)
				StreamWaitForLaunch();
			if (Job->Wake != gWakeCount) break;
			if (StreamKeepsTvOff())
			{
				wchar_t Stream[200];
				TvStreamDescribe(Stream, _countof(Stream));
				TvLog(L"A game stream is running; leaving the TV off (%s).", Stream);
			}
			else if (Job->Wake == gWakeCount)
			{
				TvTurnOn(&Job->Tv, 45000, Job->Kind == TV_JOB_ON_AFTER_BOOT ? L"PC start" : L"PC wake", TRUE);
			}
			break;
		case TV_JOB_RECOVER_TV:
		case TV_JOB_SWITCH_TOGGLE:
		case TV_JOB_SWITCH_TV:
		case TV_JOB_SWITCH_MONITOR:
			if (InterlockedCompareExchange(&gSwitchBusy, 1, 0) != 0)
			{
				TvLog(L"A screen switch is already in progress.");
				break;
			}
			PostMessageW(gMainWindow, WM_APP_TV_STATE, 0, 0);
			if (Job->Kind == TV_JOB_RECOVER_TV)
			{
				if (!StreamEmergencyTv(&Job->Tv)) TvLog(L"Emergency TV recovery did not complete.");
			}
			else DisplaySwitchMode(&Job->Tv,
				Job->Kind == TV_JOB_SWITCH_TV ? DISPLAY_TARGET_TV :
				Job->Kind == TV_JOB_SWITCH_MONITOR ? DISPLAY_TARGET_MONITOR : DISPLAY_TARGET_TOGGLE);
			InterlockedExchange(&gSwitchBusy, 0);
			break;
	}

	PostMessageW(gMainWindow, WM_APP_TV_STATE, 0, 0);
	free(Job);
	return(0);
}

void StartTvJob(int Kind)
{
	TV_JOB* Job = (TV_JOB*)malloc(sizeof(TV_JOB));
	if (Job == NULL)
	{
		return;
	}
	Job->Kind = Kind;
	Job->Wake = gWakeCount;
	Job->Tv = gConfig.Tv;
	HANDLE Thread = CreateThread(NULL, 0, TvJobThread, Job, 0, NULL);
	if (Thread == NULL)
	{
		TvLog(L"Could not start a TV worker thread (error %lu).", GetLastError());
		free(Job);
		return;
	}
	CloseHandle(Thread);
}

// ---- TV volume from the Game Bar widget -------------------------------------

void CreateVolumeSignalEvents(void)
{
	static const wchar_t* const Names[VOLUME_EVENT_COUNT] = {
		VOLUME_DOWN_SIGNAL_EVENT_NAME, VOLUME_UP_SIGNAL_EVENT_NAME, MUTE_SIGNAL_EVENT_NAME };
	for (int i = 0; i < VOLUME_EVENT_COUNT; i++)
	{
		if (gVolumeEvents[i] == NULL)
		{
			gVolumeEvents[i] = CreateWidgetSignalEvent(Names[i]);
		}
	}
}

void CloseVolumeSignalEvents(void)
{
	for (int i = 0; i < VOLUME_EVENT_COUNT; i++)
	{
		if (gVolumeEvents[i] != NULL)
		{
			CloseHandle(gVolumeEvents[i]);
			gVolumeEvents[i] = NULL;
		}
	}
}

// Hands the outcome of a volume request to the main thread, which publishes it.
static void ReportVolume(int Kind, int Result, int Level, int Muted)
{
	AcquireSRWLockExclusive(&gVolumeReportLock);
	gVolumeReport.Sequence++;
	gVolumeReport.Kind = Kind;
	gVolumeReport.Result = Result;
	gVolumeReport.Level = Level;
	gVolumeReport.Muted = Muted;
	ReleaseSRWLockExclusive(&gVolumeReportLock);
	PostMessageW(gMainWindow, WM_APP_TV_STATE, 0, 0);
}

// Takes one of the waiting volume steps. Returns 1 for up, -1 for down, 0 for none.
static LONG TakeVolumeStep(void)
{
	for (;;)
	{
		LONG Steps = gVolumeSteps;
		if (Steps == 0)
		{
			return(0);
		}
		LONG Direction = Steps > 0 ? 1 : -1;
		if (InterlockedCompareExchange(&gVolumeSteps, Steps - Direction, Steps) == Steps)
		{
			return(Direction);
		}
	}
}

// Sends the waiting volume presses to the TV, one request at a time, until none is left.
static DWORD WINAPI TvVolumeThread(LPVOID Parameter)
{
	TV_CONFIG* Tv = (TV_CONFIG*)Parameter;

	for (;;)
	{
		int Kind = VOLUME_KIND_MUTE;
		int Result;
		if (InterlockedExchange(&gMuteToggles, 0) & 1)
		{
			// Two presses cancel out, so only an odd number of them reaches the TV.
			Result = TvIsConfigured(Tv) ? TvMuteToggle(Tv) : TV_ERR_CONFIG;
		}
		else
		{
			LONG Direction = TakeVolumeStep();
			if (Direction == 0)
			{
				// Nothing is waiting. A press that came in just now saw this worker still
				// marked as running and started no other, so look again after giving the
				// mark up, and carry on if the mark can be taken back.
				InterlockedExchange(&gVolumeBusy, 0);
				if ((gVolumeSteps == 0 && gMuteToggles == 0) ||
					InterlockedCompareExchange(&gVolumeBusy, 1, 0) != 0)
				{
					break;
				}
				continue;
			}
			Kind = VOLUME_KIND_STEP;
			Result = TvIsConfigured(Tv) ? TvVolumeStep(Tv, Direction > 0) : TV_ERR_CONFIG;
		}

		if (Result != TV_OK)
		{
			// The presses still waiting would fail the same way, each after its own timeout.
			InterlockedExchange(&gVolumeSteps, 0);
			InterlockedExchange(&gMuteToggles, 0);
			TvLog(L"TV volume: %s.", TvDescribeError(Result));
			ReportVolume(Kind, Result, -1, -1);
		}
		else if (gVolumeSteps == 0 && gMuteToggles == 0)
		{
			// The last of a run of presses: ask the TV where the volume is now. A TV that
			// leaves the sound to a soundbar does not say, and the widget copes with that.
			// Neither does a TV in standby, which took the remote-control key and did
			// nothing with it, so then make sure that the TV is on at all.
			int Level = -1;
			int Muted = -1;
			BOOL IsOn = TRUE;
			if (TvGetVolume(Tv, &Level, &Muted) != TV_OK && TvGetPower(Tv, &IsOn) == TV_OK && !IsOn)
			{
				TvLog(L"TV volume: %s.", TvDescribeError(TV_ERR_OFF));
				ReportVolume(Kind, TV_ERR_OFF, -1, -1);
			}
			else
			{
				ReportVolume(Kind, TV_OK, Level, Muted);
			}
		}
	}

	free(Tv);
	return(0);
}

// The widget asked for a volume step or for mute. Called on the main thread.
void HandleVolumeSignal(int Which)
{
	if (Which == VOLUME_EVENT_MUTE)
	{
		InterlockedIncrement(&gMuteToggles);
	}
	else
	{
		// Only this thread adds steps, the worker only takes them away, so the limit holds.
		LONG Direction = Which == VOLUME_EVENT_UP ? 1 : -1;
		if (gVolumeSteps * Direction < VOLUME_MAX_PENDING)
		{
			InterlockedExchangeAdd(&gVolumeSteps, Direction);
		}
	}

	if (InterlockedCompareExchange(&gVolumeBusy, 1, 0) != 0)
	{
		return;   // The worker is running and picks this up.
	}
	TV_CONFIG* Tv = (TV_CONFIG*)malloc(sizeof(TV_CONFIG));
	HANDLE Thread = NULL;
	if (Tv != NULL)
	{
		*Tv = gConfig.Tv;
		Thread = CreateThread(NULL, 0, TvVolumeThread, Tv, 0, NULL);
	}
	if (Thread == NULL)
	{
		TvLog(L"Could not start the TV volume worker (error %lu).", GetLastError());
		free(Tv);
		InterlockedExchange(&gVolumeSteps, 0);
		InterlockedExchange(&gMuteToggles, 0);
		InterlockedExchange(&gVolumeBusy, 0);
		return;
	}
	CloseHandle(Thread);
}

static void PowerClockRead(POWER_CLOCK* Clock)
{
	FILETIME Now;
	GetSystemTimeAsFileTime(&Now);
	Clock->Wall = ((ULONGLONG)Now.dwHighDateTime << 32) | Now.dwLowDateTime;
	QueryUnbiasedInterruptTime(&Clock->Awake);
}

static ULONGLONG AwakeMsBetween(const POWER_CLOCK* From, const POWER_CLOCK* To)
{
	return((To->Awake - From->Awake) / 10000);
}

// TRUE when the PC was asleep for a moment between the two readings.
static BOOL SleptBetween(const POWER_CLOCK* From, const POWER_CLOCK* To)
{
	return(To->Wall > From->Wall && To->Wall - From->Wall > To->Awake - From->Awake + 1500ULL * 10000);
}

// The power manager calls this itself, on a thread of its own, when the PC is about to
// sleep. Waking up is left to the window messages: there is time enough for those.
static ULONG CALLBACK PowerNoticeCallback(PVOID Context, ULONG Type, PVOID Setting)
{
	UNREFERENCED_PARAMETER(Context);
	UNREFERENCED_PARAMETER(Setting);
	if (Type == PBT_APMSUSPEND)
	{
		TvHandleSuspend(TRUE);
	}
	return(ERROR_SUCCESS);
}

// Asks for the direct sleep notice, next to the window message (see gPowerLock).
void TvPowerNoticeStart(void)
{
	static DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS Parameters = { PowerNoticeCallback, NULL };
	gPowerNotice = RegisterSuspendResumeNotification(&Parameters, DEVICE_NOTIFY_CALLBACK);
	if (gPowerNotice == NULL)
	{
		TvLog(L"Windows gave no direct sleep notice (error %lu); the window message is used alone.", GetLastError());
	}
}

void TvPowerNoticeStop(void)
{
	if (gPowerNotice != NULL)
	{
		UnregisterSuspendResumeNotification(gPowerNotice);
		gPowerNotice = NULL;
	}
}

// The PC is about to sleep. Whether the TV takes part is decided now, while the
// screens are still up, and remembered for the wake-up: right after resume the TV is
// off, so Windows cannot reliably tell whether it is "the only display".
// Direct: called by the power manager, not for the window message. Both come for one
// sleep; the first deals with the TV and the second waits until that is done, so that
// neither of them lets Windows go on before the TV has its command.
void TvHandleSuspend(BOOL Direct)
{
	POWER_CLOCK Notice;
	POWER_CLOCK Now;
	SYSTEMTIME NoticeTime;
	PowerClockRead(&Notice);
	GetLocalTime(&NoticeTime);

	AcquireSRWLockExclusive(&gPowerLock);
	// The other notice of a sleep that has been dealt with. It can even come after the
	// wake messages, when the sleep was faster than the thread that brings it; the time
	// the PC was awake since the first notice tells that it still belongs to that sleep.
	BOOL OtherNoticeOfLastSleep = gSleepReport.First.Awake != 0 && !gSleepReport.SecondSeen &&
		Direct != gSleepReport.Direct && AwakeMsBetween(&gSleepReport.First, &Notice) < 10000;
	if (gSleepHandled || OtherNoticeOfLastSleep)
	{
		gSleepReport.Second = Notice;
		gSleepReport.SecondSeen = TRUE;
		ReleaseSRWLockExclusive(&gPowerLock);
		return;
	}
	gSleepHandled = TRUE;
	SteamPictureSuspend(TRUE);
	MonitorReturnCancel();
	ZeroMemory(&gSleepReport, sizeof(gSleepReport));
	gSleepReport.Direct = Direct;
	gSleepReport.Time = NoticeTime;
	gSleepReport.First = Notice;

	TV_CONFIG Tv = gConfig.Tv;
	gTvResumeHandled = FALSE;
	InterlockedIncrement(&gWakeCount);   // Stops a watcher left over from the last wake.
	gControllerWatched = FALSE;
	// Never let stream cleanup power on the TV. A later user wake is a
	// separate event, governed by the current screen.
	BOOL StreamWakeTv = FALSE;
	BOOL StreamSleep = StreamSuspend(&Tv, &StreamWakeTv);
	TvStreamClear();
	gTvFollowsPc = StreamSleep ? StreamWakeTv : TvAutomationAllowed(&Tv);
	if (StreamSleep)
	{
		TvLog(L"PC sleep during stream: TV left alone. TV wake policy: %s.",
			!gTvFollowsPc || !Tv.OnOnResume ? L"leave TV off" :
			Tv.WakeOnlyForUser ? L"wait for a user wake" : L"turn TV on at resume");
	}
	else if (!gTvFollowsPc)
	{
		if (TvIsConfigured(&Tv))
		{
			wchar_t State[320];
			DisplayDescribe(&Tv, State, _countof(State));
			TvLog(L"PC sleep: leaving the TV alone (%s).", State);
		}
	}
	else if (Tv.OffOnSleep)
	{
		// Synchronous on purpose: once this returns, Windows goes on to sleep.
		// Only a TV that shows this PC is turned off: someone may be watching something
		// else on it. A TV that does not answer cannot be turned off anyway.
		BOOL ShowsPc = TvIsOnPcInputWithin(&Tv, 700);
		PowerClockRead(&Now);
		if (SleptBetween(&Notice, &Now))
		{
			// The sleep cut in before the TV answered, and the PC is awake again. Turning
			// the TV off now would be turning it off on whoever woke the PC.
			TvLog(L"PC sleep: the PC was asleep before the TV could be turned off; leaving it on.");
		}
		else if (ShowsPc)
		{
			TvTurnOff(&Tv, 1500, L"PC sleep");
		}
		else
		{
			TvLog(L"PC sleep: the TV is off, showing something else, or not answering; leaving it alone.");
		}
		PowerClockRead(&Now);
		gSleepReport.Valid = TRUE;
		gSleepReport.WorkMs = AwakeMsBetween(&Notice, &Now);
		gSleepReport.CutShort = SleptBetween(&Notice, &Now);
	}
	ReleaseSRWLockExclusive(&gPowerLock);
}

// One line after the wake about how the sleep before it went. gPowerLock is held.
static void LogSleepReport(void)
{
	const SLEEP_REPORT* Report = &gSleepReport;
	if (!Report->Valid)
	{
		return;
	}

	const wchar_t* Other = Report->Direct ? L"the window message" : L"the power manager's notice";
	wchar_t Second[96];
	if (!Report->SecondSeen)
	{
		swprintf_s(Second, _countof(Second), L"%s did not come before the wake", Other);
	}
	else if (SleptBetween(&Report->First, &Report->Second))
	{
		swprintf_s(Second, _countof(Second), L"%s came only after the wake", Other);
	}
	else
	{
		swprintf_s(Second, _countof(Second), L"%s came %llu ms later", Other, AwakeMsBetween(&Report->First, &Report->Second));
	}
	TvLog(L"The sleep notice came at %02d:%02d:%02d.%03d %s; %s. The TV was dealt with %llu ms after it%s.",
		Report->Time.wHour, Report->Time.wMinute, Report->Time.wSecond, Report->Time.wMilliseconds,
		Report->Direct ? L"from the power manager" : L"as a window message", Second, Report->WorkMs,
		Report->CutShort ? L" - too late: the PC was asleep by then, and that only finished after the wake" : L"");
	gSleepReport.Valid = FALSE;
}

// Waits, after a wake that Windows calls unattended, for a controller to come on. One that
// was on all along (a wired one, say) says nothing about a person being there.
static DWORD WINAPI ControllerWatchThread(LPVOID Parameter)
{
	LONG Wake = (LONG)(LONG_PTR)Parameter;
	DWORD Before = SteamKeysConnectedPads();
	ULONGLONG Deadline = GetTickCount64() + CONTROLLER_WATCH_MS;

	while (gWakeCount == Wake && GetTickCount64() < Deadline)
	{
		Sleep(500);
		DWORD Now = SteamKeysConnectedPads();
		if ((Now & ~Before) != 0)
		{
			PostMessageW(gMainWindow, WM_APP_CONTROLLER, (WPARAM)Wake, 0);
			break;
		}
		Before &= Now;   // One that went away and comes back counts as coming on.
	}
	return(0);
}

// A controller came on after an unattended wake: treat it like the key press or mouse move
// that Windows would have reported itself.
void TvHandleControllerAfterWake(LONG Wake)
{
	if (Wake != gWakeCount || gTvResumeHandled)
	{
		return;   // The PC has slept again since, or Windows noticed the person after all.
	}
	TvLog(L"A controller came on after the wake: someone is there.");
	// Without a key press or mouse move Windows goes back to sleep after two minutes.
	SetThreadExecutionState(ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);
	TvHandleResume(TRUE);
}

// Windows sends PBT_APMRESUMEAUTOMATIC on every wake, and PBT_APMRESUMESUSPEND as well
// once it knows a person is there (they pressed a key, moved the mouse, used the power
// button). A wake by the network or a timer - Wake-on-LAN for a stream, say - gets only
// the first. ByUser tells the two apart.
void TvHandleResume(BOOL ByUser)
{
	// A sleep notice that is still being dealt with goes first: see gPowerLock.
	AcquireSRWLockExclusive(&gPowerLock);
	if (gSleepHandled)
	{
		StreamResume();
		SetTimer(gMainWindow, RECOVERY_PAD_TIMER, 750, NULL);
		SteamPictureSuspend(FALSE);
	}
	gSleepHandled = FALSE;
	LogSleepReport();
	TvResume(ByUser);
	ReleaseSRWLockExclusive(&gPowerLock);
}

static void TvResume(BOOL ByUser)
{
	if (gTvResumeHandled)
	{
		return;
	}
	if (gConfig.Tv.WakeOnlyForUser && !ByUser)
	{
		if (gTvFollowsPc)
		{
			TvLog(L"PC woke without a person present (network or timer); TV left off for now.");
			if (gConfig.Tv.OnOnResume && !gControllerWatched)
			{
				// A wake by a controller looks the same to Windows. Watch for one.
				HANDLE Thread = CreateThread(NULL, 0, ControllerWatchThread, (LPVOID)(LONG_PTR)gWakeCount, 0, NULL);
				if (Thread != NULL)
				{
					gControllerWatched = TRUE;
					CloseHandle(Thread);
				}
			}
		}
		return;   // Not handled yet: the "person is there" message may still come.
	}
	gTvResumeHandled = TRUE;
	if (gTvFollowsPc && gConfig.Tv.OnOnResume)
	{
		TvLog(L"PC wake: %s, checking for streams before turning on the TV.",
			ByUser ? L"user present" : L"automatic resume");
		StartTvJob(TV_JOB_ON_AFTER_WAKE);
	}
}

void TvHandleShutdown(void)
{
	StreamSuspend(NULL, NULL);
	if (!TvIsConfigured(&gConfig.Tv) || !gConfig.Tv.OffOnShutdown)
	{
		return;
	}
	if (!TvAutomationAllowed(&gConfig.Tv))
	{
		TvLog(L"PC shutdown: leaving the TV alone.");
		return;
	}
	// As on sleep: only a TV that shows this PC is turned off.
	if (!TvIsOnPcInputWithin(&gConfig.Tv, 1000))
	{
		TvLog(L"PC shutdown: the TV is off, showing something else, or not answering; leaving it alone.");
		return;
	}
	TvTurnOff(&gConfig.Tv, 1500, L"PC shutdown");
}

// Returns TRUE (and sets ExitCode) when CmdLine is a one-shot command, which has then
// been carried out. Returns FALSE for a normal start.
BOOL RunOneShotCommand(const wchar_t* CmdLine, int* ExitCode)
{
	enum
	{
		CMD_TV_ON, CMD_TV_OFF, CMD_TV_INPUT, CMD_VOLUME_UP, CMD_VOLUME_DOWN, CMD_MUTE,
		CMD_SWITCH, CMD_SWITCH_TV, CMD_SWITCH_MONITOR, CMD_DISPLAY_CHECK, CMD_GAMEBAR_CHECK, CMD_WINDOWS_CHECK, CMD_STEAM_CHECK, CMD_STEAM_FIT,
		CMD_STREAM_START, CMD_TABLET_START, CMD_TABLET_END, CMD_RECOVER_TV, CMD_STREAM_END, CMD_STREAM_DESKTOP, CMD_STREAM_RECHECK, CMD_STREAM_CHECK, CMD_CURSOR_CHECK, CMD_SLEEP_CHECK, CMD_IMPORT,
		CMD_FRAMEGEN_CHECK, CMD_FRAMEGEN_TRAY, CMD_FRAMEGEN_TOGGLE, CMD_FRAMEGEN_TARGET, CMD_FRAMEGEN_TARGET_ELEVATED,
		CMD_BT_WAKE_STATUS, CMD_BT_WAKE_ENABLE, CMD_BT_WAKE_DISABLE,
	};
	static const struct { const wchar_t* Name; int Command; } Commands[] = {
		{ L"--tv-on", CMD_TV_ON },
		{ L"--tv-off", CMD_TV_OFF },
		{ L"--tv-input", CMD_TV_INPUT },
		{ L"--tv-volume-up", CMD_VOLUME_UP },
		{ L"--tv-volume-down", CMD_VOLUME_DOWN },
		{ L"--tv-mute", CMD_MUTE },
		{ L"--switch-display", CMD_SWITCH },
		{ L"--switch-tv", CMD_SWITCH_TV },
		{ L"--switch-monitor", CMD_SWITCH_MONITOR },
		{ L"--display-check", CMD_DISPLAY_CHECK },
		{ L"--windows-check", CMD_WINDOWS_CHECK },
		{ L"--gamebar-check", CMD_GAMEBAR_CHECK },
		{ L"--steam-check", CMD_STEAM_CHECK },
		{ L"--steam-fit", CMD_STEAM_FIT },
		{ L"--stream-start", CMD_STREAM_START },
		{ L"--stream-tablet-start", CMD_TABLET_START },
		{ L"--stream-tablet-end", CMD_TABLET_END },
		{ L"--recover-tv", CMD_RECOVER_TV },
		{ L"--stream-desktop", CMD_STREAM_DESKTOP },
		{ L"--stream-end", CMD_STREAM_END },
		{ L"--stream-recheck", CMD_STREAM_RECHECK },
		{ L"--stream-check", CMD_STREAM_CHECK },
		{ L"--cursor-check", CMD_CURSOR_CHECK },
		{ L"--sleep-check", CMD_SLEEP_CHECK },
		{ L"--framegen-check", CMD_FRAMEGEN_CHECK },
		{ L"--framegen-tray", CMD_FRAMEGEN_TRAY },
		{ L"--framegen-toggle", CMD_FRAMEGEN_TOGGLE },
		{ L"--framegen-target", CMD_FRAMEGEN_TARGET },
		{ L"--framegen-target-elevated", CMD_FRAMEGEN_TARGET_ELEVATED },
		{ L"--tv-import", CMD_IMPORT },
		{ L"--bt-wake-status", CMD_BT_WAKE_STATUS },
		{ L"--bt-wake-enable", CMD_BT_WAKE_ENABLE },
		{ L"--bt-wake-disable", CMD_BT_WAKE_DISABLE },
	};

	int Command = -1;
	const wchar_t* Argument = L"";
	for (size_t i = 0; i < _countof(Commands); i++)
	{
		size_t Length = wcslen(Commands[i].Name);
		if (_wcsnicmp(CmdLine, Commands[i].Name, Length) == 0 && (CmdLine[Length] == L'\0' || CmdLine[Length] == L' '))
		{
			Command = Commands[i].Command;
			Argument = CmdLine + Length;
			while (*Argument == L' ') Argument++;
			break;
		}
	}
	if (Command < 0)
	{
		return(FALSE);
	}

	if (Command == CMD_BT_WAKE_STATUS)
	{
		// Read-only: what Windows currently does about Bluetooth controllers and wake.
		BT_WAKE_STATE State;
		wchar_t Text[160];
		BtWakeQuery(&State);
		BtWakeDescribe(&State, Text, _countof(Text));
		TvLog(L"Bluetooth controller wake: %s (on the list: %s; controllers paired: %lu, known to Windows: %lu, allowed to wake: %lu, switch on: %lu, switch can be turned on now: %lu)",
			Text, State.ListInstalled ? L"yes" : L"no", State.Paired, State.Present, State.Capable, State.Armed, State.Switchable);
		*ExitCode = State.Armed > 0 ? 0 : 1;
		return(TRUE);
	}
	if (Command == CMD_BT_WAKE_ENABLE || Command == CMD_BT_WAKE_DISABLE)
	{
		// What the Settings window runs with administrator rights. It is about Windows, not
		// about this app's settings, so those are not loaded: the administrator may be
		// another account. The exit code is the result that BtWakeChange hands back.
		*ExitCode = (int)BtWakeApply(Command == CMD_BT_WAKE_ENABLE);
		return(TRUE);
	}

	if (Command == CMD_FRAMEGEN_TARGET_ELEVATED)
	{
		// What --framegen-target runs with administrator rights when Lossless Scaling runs
		// with them: end it, write its settings, start it again. Everything it needs is in
		// its arguments, so this app's settings are not loaded: the administrator may be
		// another account.
		*ExitCode = FrameGenSetTargetElevated(Argument);
		return(TRUE);
	}

	*ExitCode = 1;
	if (LoadRegistrySettings() != ERROR_SUCCESS)
	{
		return(TRUE);
	}
	TvLogSink = TvLogToDebugConsole;
	const TV_CONFIG* Tv = &gConfig.Tv;
	int Result = TV_OK;

	switch (Command)
	{
		case CMD_TV_ON:
			*ExitCode = TvTurnOn(Tv, 20000, L"command line", FALSE) ? 0 : 1;
			break;
		case CMD_TV_OFF:
			*ExitCode = TvTurnOff(Tv, 3000, L"command line") ? 0 : 1;
			break;
		case CMD_TV_INPUT:
			Result = TvIsConfigured(Tv) ? TvSetInput(Tv) : TV_ERR_CONFIG;
			break;
		case CMD_VOLUME_UP:
		case CMD_VOLUME_DOWN:
			Result = TvIsConfigured(Tv) ? TvVolumeStep(Tv, Command == CMD_VOLUME_UP) : TV_ERR_CONFIG;
			break;
		case CMD_MUTE:
			Result = TvIsConfigured(Tv) ? TvMuteToggle(Tv) : TV_ERR_CONFIG;
			break;
		case CMD_SWITCH:
		case CMD_SWITCH_TV:
		case CMD_SWITCH_MONITOR:
			*ExitCode = DisplaySwitchMode(Tv,
				Command == CMD_SWITCH_TV ? DISPLAY_TARGET_TV :
				Command == CMD_SWITCH_MONITOR ? DISPLAY_TARGET_MONITOR : DISPLAY_TARGET_TOGGLE) ? 0 : 1;
			break;
		case CMD_STEAM_FIT:
			*ExitCode = SteamFitBigPicture(SteamBigPictureWindow()) ? 0 : 1;
			break;
		case CMD_STEAM_CHECK:
		{
			// Read-only: what the Select-button feature can see right now.
			wchar_t State[512];
			SteamKeysDescribe(State, _countof(State));
			TvLog(L"Steam check: %s.", State);
			*ExitCode = 0;
			break;
		}
		case CMD_GAMEBAR_CHECK:
			GameBarLayoutCheck();
			*ExitCode = 0;
			break;
		case CMD_WINDOWS_CHECK:
			WindowLayoutCheck();
			*ExitCode = 0;
			break;
		case CMD_DISPLAY_CHECK:
		{
			// Dry run: asks Windows whether each switch would be accepted, changes nothing.
			wchar_t State[320];
			DisplayDescribe(Tv, State, _countof(State));
			LONG ToTv = DisplaySwitch(Tv, TRUE, TRUE);
			LONG ToMonitor = DisplaySwitch(Tv, FALSE, TRUE);
			TvLog(L"Display check: %s. TV connected: %s, monitor connected: %s. Switch to TV: %s (%ld). Switch to monitor: %s (%ld).",
				State,
				DisplayTargetConnected(Tv, TRUE) ? L"yes" : L"no",
				DisplayTargetConnected(Tv, FALSE) ? L"yes" : L"no",
				ToTv == ERROR_SUCCESS ? L"ok" : L"refused", ToTv,
				ToMonitor == ERROR_SUCCESS ? L"ok" : L"refused", ToMonitor);
			*ExitCode = (ToTv == ERROR_SUCCESS && ToMonitor == ERROR_SUCCESS) ? 0 : 1;
			break;
		}
		case CMD_STREAM_START:
			*ExitCode = StreamStart(Tv);
			break;
		case CMD_TABLET_START:
			*ExitCode = StreamTabletStart(Tv);
			break;
		case CMD_TABLET_END:
			*ExitCode = StreamTabletEnd(Tv);
			break;
		case CMD_RECOVER_TV:
			*ExitCode = StreamEmergencyTv(Tv) ? 0 : 1;
			break;
		case CMD_STREAM_DESKTOP:
			*ExitCode = StreamDesktop();
			break;
		case CMD_STREAM_END:
			*ExitCode = StreamEnd(Tv);
			break;
		case CMD_STREAM_RECHECK:
			*ExitCode = 0;
			StreamRecheck(Tv, _wcstoui64(Argument, NULL, 10));
			break;
		case CMD_STREAM_CHECK:
		{
			// Read-only: does the stream guard see a stream right now? Exit code 0 if so.
			wchar_t Stream[200];
			TvStreamDescribe(Stream, _countof(Stream));
			TvLog(L"Stream check: %s. The TV is %s.", Stream,
				TvStreamIsActive() ? L"kept off after a wake or start" : L"free to turn on");
			*ExitCode = TvStreamIsActive() ? 0 : 1;
			break;
		}
		case CMD_CURSOR_CHECK:
		{
			// Read-only: would the resting pointer be hidden right now?
			wchar_t Pointer[200];
			CursorHideDescribe(gConfig.HideIdleCursor, gConfig.HideCursorOnlyInXboxMode, Pointer, _countof(Pointer));
			TvLog(L"Pointer check: %s.", Pointer);
			*ExitCode = 0;
			break;
		}
		case CMD_FRAMEGEN_CHECK:
		{
			// Read-only: is Lossless Scaling there for the widget's frame generation row, is
			// it scaling, and what is its shortcut? Exit code 0 if a press would go out.
			wchar_t State[512];
			FrameGenDescribe(State, _countof(State));
			TvLog(L"Frame generation check: %s.", State);
			*ExitCode = (FrameGenState() == FRAMEGEN_OFF || FrameGenState() == FRAMEGEN_ON) ? 0 : 1;
			break;
		}
		case CMD_FRAMEGEN_TRAY:
			*ExitCode = FrameGenTray() ? 0 : 1;
			break;
		case CMD_FRAMEGEN_TOGGLE:
			// Presses Lossless Scaling's shortcut now, for whatever is in front.
			*ExitCode = FrameGenSendNow() == FRAMEGEN_SENT ? 0 : 1;
			break;
		case CMD_FRAMEGEN_TARGET:
		{
			// Windows PowerShell Start-Process appends a space to named arguments.
			wchar_t Value[32];
			if (wcslen(Argument) >= _countof(Value))
			{
				*ExitCode = FRAMEGEN_TARGET_FAILED;
				break;
			}
			wcscpy_s(Value, _countof(Value), Argument);
			StrTrimW(Value, L" \t");
			Argument = Value;
			if (_wcsicmp(Argument, L"follow") == 0)
			{
				*ExitCode = FrameGenApplyScreenTarget(Tv);
				break;
			}
			// Named targets also apply HDR when enabled. A number only changes FPS.
			int Screen = _wcsicmp(Argument, L"tv") == 0 ? DISPLAY_TARGET_TV :
				_wcsicmp(Argument, L"monitor") == 0 ? DISPLAY_TARGET_MONITOR :
				_wcsicmp(Argument, L"tablet") == 0 ? DISPLAY_TARGET_VIRTUAL : DISPLAY_TARGET_UNKNOWN;
			if (Screen != DISPLAY_TARGET_UNKNOWN)
			{
				*ExitCode = FrameGenSetDisplay(Tv, Screen, TRUE);
				break;
			}
			u32 Rate = wcstoul(Argument, NULL, 10);
			if (Rate < 10 || Rate > 1000)
			{
				TvLog(L"Lossless Scaling's target frame rate: \"%s\" is not tv, monitor, tablet or a number from 10 to 1000.", Argument);
				*ExitCode = FRAMEGEN_TARGET_FAILED;
				break;
			}
			*ExitCode = FrameGenSetTarget(Rate);
			break;
		}
		case CMD_SLEEP_CHECK:
		{
			// Read-only: what would going to sleep do about the TV right now, and how long
			// do the questions take that come before the TV is turned off? Windows leaves
			// little time for them. Exit code 0 if the TV would be turned off.
			wchar_t State[320];
			DisplayDescribe(Tv, State, _countof(State));
			ULONGLONG Start = GetTickCount64();
			BOOL Follows = TvAutomationAllowed(Tv);
			ULONGLONG AfterMode = GetTickCount64();
			BOOL Showing = Follows && TvIsOnPcInputWithin(Tv, 700);
			ULONGLONG AfterTv = GetTickCount64();
			TvLog(L"Sleep check: %s. The TV takes part: %s (%llu ms). It shows this PC: %s (%llu ms). Going to sleep now would %s.",
				State, Follows ? L"yes" : L"no", AfterMode - Start,
				!Follows ? L"not asked" : Showing ? L"yes" : L"no", AfterTv - AfterMode,
				!Follows || !Tv->OffOnSleep ? L"leave the TV alone" : Showing ? L"turn the TV off" : L"leave the TV alone");
			*ExitCode = (Follows && Tv->OffOnSleep && Showing) ? 0 : 1;
			break;
		}
		case CMD_IMPORT:
		{
			// Takes over the settings of the earlier standalone tool (cec-mote-win),
			// including its encrypted pre-shared key.
			wchar_t Path[MAX_PATH];
			wcsncpy_s(Path, _countof(Path), Argument, _TRUNCATE);
			StrTrimW(Path, L" \t");
			PathUnquoteSpacesW(Path);
			CONFIG Config = gConfig;
			if (!TvImportCecMote(Path, &Config.Tv))
			{
				TvLog(L"Import failed: could not read TV settings from %s.", Path);
				break;
			}
			u32 Saved = WriteRegistrySettings(&Config);
			if (Saved != ERROR_SUCCESS)
			{
				TvLog(L"Import failed: could not save the settings (error %lu).", Saved);
				break;
			}
			TvLog(L"Imported TV settings from %s (TV at %s, HDMI %lu).", Path, Config.Tv.Host, Config.Tv.HdmiPort);
			*ExitCode = 0;
			break;
		}
	}

	if (Result != TV_OK)
	{
		TvLog(L"%s failed: %s.", CmdLine, TvDescribeError(Result));
	}
	else if (Command == CMD_TV_INPUT || Command == CMD_VOLUME_UP || Command == CMD_VOLUME_DOWN || Command == CMD_MUTE)
	{
		*ExitCode = 0;
	}
	return(TRUE);
}

// ---- "TV and display" settings dialog -------------------------------------

static void SetTvStatus(HWND Window, const wchar_t* Format, ...)
{
	wchar_t Text[400];
	va_list Args;
	va_start(Args, Format);
	_vsnwprintf_s(Text, _countof(Text), _TRUNCATE, Format, Args);
	va_end(Args);
	SetDlgItemTextW(Window, IDC_TV_STATUS, Text);
}

// Reads the dialog into Tv, starting from the saved settings. An empty key box keeps
// the key that is already saved.
static BOOL ReadTvControls(HWND Window, TV_CONFIG* Tv)
{
	static const struct { int Control; size_t Offset; } Checks[] = {
		{ IDC_TV_ENABLED, offsetof(TV_CONFIG, Enabled) },
		{ IDC_TV_OFF_SLEEP, offsetof(TV_CONFIG, OffOnSleep) },
		{ IDC_TV_ON_RESUME, offsetof(TV_CONFIG, OnOnResume) },
		{ IDC_TV_ON_STARTUP, offsetof(TV_CONFIG, OnAtStartup) },
		{ IDC_TV_OFF_SHUTDOWN, offsetof(TV_CONFIG, OffOnShutdown) },
		{ IDC_TV_XBOX_ONLY, offsetof(TV_CONFIG, OnlyInXboxTvMode) },
		{ IDC_TV_WAKE_USER_ONLY, offsetof(TV_CONFIG, WakeOnlyForUser) },
		{ IDC_TABLET_HDR, offsetof(TV_CONFIG, TabletHdr) },
		{ IDC_LS_HDR_TABLET, offsetof(TV_CONFIG, LsHdrOnTablet) },
		{ IDC_STREAM_TV, offsetof(TV_CONFIG, StreamOnTv) },
		{ IDC_LS_TARGET_FOLLOWS, offsetof(TV_CONFIG, LsTargetFollowsScreen) },
		{ IDC_LS_HDR_FOLLOWS, offsetof(TV_CONFIG, LsHdrFollowsScreen) },
		{ IDC_LS_HDR_TV, offsetof(TV_CONFIG, LsHdrOnTv) },
		{ IDC_LS_HDR_MONITOR, offsetof(TV_CONFIG, LsHdrOnMonitor) },
	};
	wchar_t Key[128];
	wchar_t OldHost[_countof(Tv->Host)];

	*Tv = gConfig.Tv;
	wcscpy_s(OldHost, _countof(OldHost), Tv->Host);
	for (size_t i = 0; i < _countof(Checks); i++)
	{
		*(DWORD*)((BYTE*)Tv + Checks[i].Offset) = IsDlgButtonChecked(Window, Checks[i].Control) == BST_CHECKED;
	}
	GetDlgItemTextW(Window, IDC_TV_HOST, Tv->Host, _countof(Tv->Host));
	StrTrimW(Tv->Host, L" \t");
	GetDlgItemTextW(Window, IDC_TV_MONITOR_ID, Tv->MonitorId, _countof(Tv->MonitorId));
	StrTrimW(Tv->MonitorId, L" \t");
	if (Tv->MonitorId[0] == L'\0')
	{
		wcscpy_s(Tv->MonitorId, _countof(Tv->MonitorId), L"SNY");
	}
	if (!ReadSettingsNumber(Window, IDC_TV_HDMI, 1, 16, &Tv->HdmiPort) ||
		!ReadSettingsNumber(Window, IDC_TABLET_WIDTH, 640, 8192, &Tv->TabletWidth) ||
		!ReadSettingsNumber(Window, IDC_TABLET_HEIGHT, 480, 8192, &Tv->TabletHeight) ||
		!ReadSettingsNumber(Window, IDC_TABLET_HZ, 24, 480, &Tv->TabletHz) ||
		!ReadSettingsNumber(Window, IDC_LS_TARGET_TABLET, 10, 1000, &Tv->LsTargetOnTablet) ||
		!ReadSettingsNumber(Window, IDC_LS_TARGET_TV, 10, 1000, &Tv->LsTargetOnTv) ||
		!ReadSettingsNumber(Window, IDC_LS_TARGET_MONITOR, 10, 1000, &Tv->LsTargetOnMonitor))
	{
		return(FALSE);
	}
	if (Tv->Enabled && Tv->Host[0] == L'\0')
	{
		MessageBoxW(Window, L"Enter the TV's IP address, or use Find.", APPNAME L" - TV", MB_OK | MB_ICONWARNING);
		SetFocus(GetDlgItem(Window, IDC_TV_HOST));
		return(FALSE);
	}
	GetDlgItemTextW(Window, IDC_TV_PSK, Key, _countof(Key));
	if (Key[0] != L'\0' && !TvSetPsk(Tv, Key))
	{
		SecureZeroMemory(Key, sizeof(Key));
		MessageBoxW(Window, L"Could not encrypt the pre-shared key.", APPNAME L" - TV", MB_OK | MB_ICONERROR);
		return(FALSE);
	}
	SecureZeroMemory(Key, sizeof(Key));
	// A different TV has a different MAC address; look it up again below.
	if (_wcsicmp(OldHost, Tv->Host) != 0)
	{
		Tv->Mac[0] = L'\0';
	}
	return(TRUE);
}

// The dialog and worker each own a reference. Cancel drops the dialog's
// reference immediately. A late reply can never reach a reopened dialog.
typedef struct _TV_CHECK
{
	volatile LONG Owners;
	int Command;
	TV_CONFIG Tv;
	wchar_t Model[64];
	BOOL IsOn;
	int Power;
	int System;
} TV_CHECK;

static void ReleaseTvCheck(TV_CHECK* Check)
{
	if (InterlockedDecrement(&Check->Owners) == 0) free(Check);
}

static DWORD WINAPI TvCheckThread(LPVOID Parameter)
{
	TV_CHECK* Check = (TV_CHECK*)Parameter;
	TV_CONFIG* Tv = &Check->Tv;
	if (Check->Command == IDC_TV_FIND)
	{
		TvDiscover(Tv->Host, _countof(Tv->Host), 3500);
	}
	else if (Check->Command == IDC_TV_TEST)
	{
		Check->Power = TvGetPower(Tv, &Check->IsOn);
		if (Check->Power == TV_OK)
		{
			Check->System = TvQuerySystem(Tv, Check->Model, _countof(Check->Model), NULL, 0);
		}
	}
	else if (TvQuerySystem(Tv, NULL, 0, Tv->Mac, _countof(Tv->Mac)) != TV_OK || !Tv->Mac[0])
	{
		TvLookupMac(Tv->Host, Tv->Mac, _countof(Tv->Mac));
	}
	ReleaseTvCheck(Check);
	return(0);
}

static void SaveTvSettings(HWND Window, const TV_CONFIG* Tv)
{
	CONFIG Config = gConfig;
	Config.Tv = *Tv;
	u32 Result = WriteRegistrySettings(&Config);
	if (Result != ERROR_SUCCESS)
	{
		SetTvStatus(Window, L"Could not save the settings (error 0x%08lx).", Result);
		return;
	}
	gConfig.Tv = *Tv;
	UpdateWidgetState();
	TvLog(L"TV settings saved.");
	FrameGenFollowScreen(&gConfig.Tv);
	EndDialog(Window, IDOK);
}

static void SetTvControlsEnabled(HWND Window, BOOL Enabled)
{
	for (HWND Item = GetWindow(Window, GW_CHILD); Item; Item = GetWindow(Item, GW_HWNDNEXT))
	{
		if (GetDlgCtrlID(Item) != IDCANCEL && (GetWindowLongW(Item, GWL_STYLE) & WS_TABSTOP))
		{
			EnableWindow(Item, Enabled);
		}
	}
}

#define TV_CHECK_TIMER 1

static void StartTvCheck(HWND Window, int Command)
{
	TV_CONFIG Tv = { 0 };
	if (Command != IDC_TV_FIND && !ReadTvControls(Window, &Tv)) return;
	if (Command == IDOK && (!Tv.Host[0] || Tv.Mac[0]))
	{
		SaveTvSettings(Window, &Tv);
		return;
	}

	TV_CHECK* Check = calloc(1, sizeof(*Check));
	if (Check && SetTimer(Window, TV_CHECK_TIMER, 50, NULL))
	{
		Check->Command = Command;
		Check->Tv = Tv;
		Check->Owners = 2;
		HANDLE Thread = CreateThread(NULL, 0, TvCheckThread, Check, 0, NULL);
		if (Thread)
		{
			CloseHandle(Thread);
			SetWindowLongPtrW(Window, DWLP_USER, (LONG_PTR)Check);
			SetTvControlsEnabled(Window, FALSE);
			SetTvStatus(Window, Command == IDC_TV_FIND ? L"Searching for a Sony TV..." :
				Command == IDC_TV_TEST ? L"Testing the connection..." : L"Looking up the TV's MAC address...");
			return;
		}
		KillTimer(Window, TV_CHECK_TIMER);
	}
	free(Check);
	SetTvStatus(Window, L"Could not start the TV check. Please try again.");
}

static void FinishTvCheck(HWND Window, const TV_CHECK* Check)
{
	SetTvControlsEnabled(Window, TRUE);
	if (Check->Command == IDOK)
	{
		SaveTvSettings(Window, &Check->Tv);
		return;
	}
	SetFocus(GetDlgItem(Window, Check->Command));
	if (Check->Command == IDC_TV_FIND)
	{
		if (Check->Tv.Host[0])
		{
			SetDlgItemTextW(Window, IDC_TV_HOST, Check->Tv.Host);
			SetTvStatus(Window, L"Found a Sony TV at %s.", Check->Tv.Host);
		}
		else
		{
			SetTvStatus(Window, L"No Sony TV found. Make sure it is on and on the same network, or type its address.");
		}
	}
	else if (Check->Power != TV_OK)
	{
		SetTvStatus(Window, L"Connection failed: %s.", TvDescribeError(Check->Power));
	}
	else if (Check->System != TV_OK)
	{
		SetTvStatus(Window, L"The TV answers, but %s.", TvDescribeError(Check->System));
	}
	else
	{
		SetTvStatus(Window, L"Connected, key accepted. %s%sThe TV is %s.",
			Check->Model, Check->Model[0] ? L". " : L"", Check->IsOn ? L"on" : L"in standby");
	}
}

INT_PTR CALLBACK TvSettingsCallback(HWND Window, UINT Message, WPARAM WParam, LPARAM LParam)
{
	UNREFERENCED_PARAMETER(LParam);
	TV_CHECK* Check = (TV_CHECK*)GetWindowLongPtrW(Window, DWLP_USER);
	switch (Message)
	{
		case WM_TIMER:
			if (WParam != TV_CHECK_TIMER || !Check) return(FALSE);
			if (InterlockedCompareExchange(&Check->Owners, 1, 1) == 1)
			{
				KillTimer(Window, TV_CHECK_TIMER);
				SetWindowLongPtrW(Window, DWLP_USER, 0);
				FinishTvCheck(Window, Check);
				ReleaseTvCheck(Check);
			}
			return(TRUE);
		case WM_DESTROY:
			if (Check)
			{
				KillTimer(Window, TV_CHECK_TIMER);
				SetWindowLongPtrW(Window, DWLP_USER, 0);
				ReleaseTvCheck(Check);
			}
			break;
		case WM_INITDIALOG:
		{
			const TV_CONFIG* Tv = &gConfig.Tv;
			SendMessageW(Window, WM_SETICON, ICON_SMALL, (LPARAM)LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDI_ICON1)));
			CheckDlgButton(Window, IDC_TV_ENABLED, Tv->Enabled ? BST_CHECKED : BST_UNCHECKED);
			CheckDlgButton(Window, IDC_TV_OFF_SLEEP, Tv->OffOnSleep ? BST_CHECKED : BST_UNCHECKED);
			CheckDlgButton(Window, IDC_TV_ON_RESUME, Tv->OnOnResume ? BST_CHECKED : BST_UNCHECKED);
			CheckDlgButton(Window, IDC_TV_ON_STARTUP, Tv->OnAtStartup ? BST_CHECKED : BST_UNCHECKED);
			CheckDlgButton(Window, IDC_TV_OFF_SHUTDOWN, Tv->OffOnShutdown ? BST_CHECKED : BST_UNCHECKED);
			CheckDlgButton(Window, IDC_TV_XBOX_ONLY, Tv->OnlyInXboxTvMode ? BST_CHECKED : BST_UNCHECKED);
			CheckDlgButton(Window, IDC_TV_WAKE_USER_ONLY, Tv->WakeOnlyForUser ? BST_CHECKED : BST_UNCHECKED);
			SetDlgItemInt(Window, IDC_TABLET_WIDTH, Tv->TabletWidth, FALSE);
			SetDlgItemInt(Window, IDC_TABLET_HEIGHT, Tv->TabletHeight, FALSE);
			SetDlgItemInt(Window, IDC_TABLET_HZ, Tv->TabletHz, FALSE);
			CheckDlgButton(Window, IDC_TABLET_HDR, Tv->TabletHdr ? BST_CHECKED : BST_UNCHECKED);
			CheckDlgButton(Window, IDC_STREAM_TV, Tv->StreamOnTv ? BST_CHECKED : BST_UNCHECKED);
			CheckDlgButton(Window, IDC_LS_TARGET_FOLLOWS, Tv->LsTargetFollowsScreen ? BST_CHECKED : BST_UNCHECKED);
			CheckDlgButton(Window, IDC_LS_HDR_FOLLOWS, Tv->LsHdrFollowsScreen ? BST_CHECKED : BST_UNCHECKED);
			CheckDlgButton(Window, IDC_LS_HDR_TV, Tv->LsHdrOnTv ? BST_CHECKED : BST_UNCHECKED);
			EnableWindow(GetDlgItem(Window, IDC_LS_HDR_TV), Tv->LsHdrFollowsScreen);
			CheckDlgButton(Window, IDC_LS_HDR_MONITOR, Tv->LsHdrOnMonitor ? BST_CHECKED : BST_UNCHECKED);
			CheckDlgButton(Window, IDC_LS_HDR_TABLET, Tv->LsHdrOnTablet ? BST_CHECKED : BST_UNCHECKED);
			EnableWindow(GetDlgItem(Window, IDC_LS_HDR_MONITOR), Tv->LsHdrFollowsScreen);
			EnableWindow(GetDlgItem(Window, IDC_LS_HDR_TABLET), Tv->LsHdrFollowsScreen);
			SetDlgItemInt(Window, IDC_LS_TARGET_TV, Tv->LsTargetOnTv, FALSE);
			SendDlgItemMessageW(Window, IDC_LS_TARGET_TV, EM_SETLIMITTEXT, 4, 0);
			SetDlgItemInt(Window, IDC_LS_TARGET_MONITOR, Tv->LsTargetOnMonitor, FALSE);
			SetDlgItemInt(Window, IDC_LS_TARGET_TABLET, Tv->LsTargetOnTablet, FALSE);
			SendDlgItemMessageW(Window, IDC_LS_TARGET_MONITOR, EM_SETLIMITTEXT, 4, 0);
			SendDlgItemMessageW(Window, IDC_LS_TARGET_TABLET, EM_SETLIMITTEXT, 4, 0);
			SetDlgItemTextW(Window, IDC_TV_HOST, Tv->Host);
			SendDlgItemMessageW(Window, IDC_TV_HOST, EM_SETLIMITTEXT, _countof(Tv->Host) - 1, 0);
			SendDlgItemMessageW(Window, IDC_TV_PSK, EM_SETLIMITTEXT, 100, 0);
			SetDlgItemInt(Window, IDC_TV_HDMI, Tv->HdmiPort, FALSE);
			SendDlgItemMessageW(Window, IDC_TV_HDMI, EM_SETLIMITTEXT, 2, 0);
			SetDlgItemTextW(Window, IDC_TV_MONITOR_ID, Tv->MonitorId);
			SendDlgItemMessageW(Window, IDC_TV_MONITOR_ID, EM_SETLIMITTEXT, _countof(Tv->MonitorId) - 1, 0);
			SetDlgItemTextW(Window, IDC_TV_PSK_HINT, Tv->PskProtected[0] != L'\0' ?
				L"A key is saved. Leave empty to keep it." : L"Set on the TV under IP control.");
			wchar_t State[320];
			DisplayDescribe(Tv, State, _countof(State));
			SetTvStatus(Window, L"Now: %s.", State);
			return(TRUE);
		}
		case WM_COMMAND:
		{
			switch (LOWORD(WParam))
			{
				case IDC_LS_HDR_FOLLOWS:
				{
					BOOL Match = IsDlgButtonChecked(Window, IDC_LS_HDR_FOLLOWS) == BST_CHECKED;
					EnableWindow(GetDlgItem(Window, IDC_LS_HDR_TV), Match);
					EnableWindow(GetDlgItem(Window, IDC_LS_HDR_MONITOR), Match);
					EnableWindow(GetDlgItem(Window, IDC_LS_HDR_TABLET), Match);
					return(TRUE);
				}
				case IDC_TV_FIND:
				case IDC_TV_TEST:
				case IDOK:
					if (!Check) StartTvCheck(Window, LOWORD(WParam));
					return(TRUE);
				case IDCANCEL:
					EndDialog(Window, IDCANCEL);
					return(TRUE);
			}
			break;
		}
		case WM_CLOSE:
			EndDialog(Window, IDCANCEL);
			return(TRUE);
	}
	return(FALSE);
}

void OpenTvSettings(HWND Owner)
{
	static BOOL IsOpen = FALSE;
	if (IsOpen)
	{
		return;
	}
	IsOpen = TRUE;
	if (DialogBoxParamW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDD_TV_SETTINGS), Owner, TvSettingsCallback, 0) == -1)
	{
		MsgBox(L"Failed to open the TV settings! Error 0x%08lx", APPNAME L" Error", MB_OK | MB_ICONERROR, GetLastError());
	}
	IsOpen = FALSE;
}
