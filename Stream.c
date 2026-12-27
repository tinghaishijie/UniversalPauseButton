// The Sunshine hooks and resident watcher share session markers only.
// The ordinary route stays on the TV. Only a tablet session owns a virtual output.
#include <Windows.h>
#include <shellapi.h>
#include <stdio.h>
#include "Display.h"
#include "FrameGen.h"
#include "SteamKeys.h"
#include "Stream.h"
#include "TabletDisplay.h"
#include "WindowLayout.h"

#define STATE_FILE L"stream.display"
#define BACKUP_FILE L"stream.tablet"
#define STATE_VERSION 0x43535431u
#define SLEEP_FILE L"stream.sleep"
#define WATCH_FILE L"stream.watch"
#define WATCH_EVENT L"Local\\CouchSwitch.StreamChanged"

typedef struct
{
	DWORD HostPid;
	BOOL Fake;
	BOOL Tablet; // Only true when this session reserved a previously absent panel.
	FILETIME HostCreated;
	DWORD Version;
	TABLET_ID Panel;
} STREAM_STATE;

// An unavailable or ambiguous host identity is not evidence of a restart.
static BOOL HostReplaced(const STREAM_STATE* State)
{
	DWORD Pid;
	FILETIME Created;
	return State->HostPid && TvStreamHostIdentity(&Pid, &Created) &&
		(Pid != State->HostPid || CompareFileTime(&Created, &State->HostCreated) != 0);
}

static BOOL FileExists(const wchar_t* Name)
{
	wchar_t Path[MAX_PATH];
	return(TvDataPath(Name, Path, _countof(Path)) && GetFileAttributesW(Path) != INVALID_FILE_ATTRIBUTES);
}

static void Remove(const wchar_t* Name)
{
	wchar_t Path[MAX_PATH];
	if (TvDataPath(Name, Path, _countof(Path))) DeleteFileW(Path);
}

static BOOL Mark(const wchar_t* Name)
{
	wchar_t Path[MAX_PATH];
	if (!TvDataPath(Name, Path, _countof(Path))) return(FALSE);
	HANDLE File = CreateFileW(Path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);
	if (File == INVALID_HANDLE_VALUE) return(FALSE);
	CloseHandle(File);
	return(TRUE);
}

// Bind watcher timers to a particular file in case a poll misses the gap
// between Undo and the next Do.
static ULONGLONG FileTimeStamp(const wchar_t* Name)
{
	wchar_t Path[MAX_PATH];
	WIN32_FILE_ATTRIBUTE_DATA Info;
	if (!TvDataPath(Name, Path, _countof(Path)) ||
		!GetFileAttributesExW(Path, GetFileExInfoStandard, &Info)) return(0);
	ULARGE_INTEGER Stamp;
	Stamp.LowPart = Info.ftLastWriteTime.dwLowDateTime;
	Stamp.HighPart = Info.ftLastWriteTime.dwHighDateTime;
	return(Stamp.QuadPart);
}

static ULONGLONG SessionTime(void)
{
	ULONGLONG Stamp = FileTimeStamp(STATE_FILE);
	return Stamp ? Stamp : FileTimeStamp(BACKUP_FILE);
}

BOOL StreamPending(void)
{
	return FileExists(STATE_FILE) || FileExists(BACKUP_FILE);
}

static BOOL SaveState(const wchar_t* Name, const STREAM_STATE* State, BOOL Replace)
{
	wchar_t Path[MAX_PATH], Temp[MAX_PATH];
	if (!TvDataPath(Name, Path, _countof(Path)) ||
		!TvDataPath(STATE_FILE L".tmp", Temp, _countof(Temp))) return FALSE;
	HANDLE File = CreateFileW(Temp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
	if (File == INVALID_HANDLE_VALUE) return FALSE;
	DWORD Bytes;
	BOOL Saved = WriteFile(File, State, sizeof(*State), &Bytes, NULL) &&
		Bytes == sizeof(*State) && FlushFileBuffers(File);
	CloseHandle(File);
	return Saved && MoveFileExW(Temp, Path, MOVEFILE_WRITE_THROUGH | (Replace ? MOVEFILE_REPLACE_EXISTING : 0));
}

static BOOL ReadState(const wchar_t* Name, STREAM_STATE* State, BOOL Legacy)
{
	wchar_t Path[MAX_PATH];
	if (!TvDataPath(Name, Path, _countof(Path))) return FALSE;
	HANDLE File = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
	if (File == INVALID_HANDLE_VALUE) return FALSE;
	DWORD Bytes = 0;
	ZeroMemory(State, sizeof(*State));
	LARGE_INTEGER Size;
	BOOL Ok = GetFileSizeEx(File, &Size) && Size.QuadPart <= sizeof(*State) &&
		ReadFile(File, State, sizeof(*State), &Bytes, NULL) && Bytes == Size.LowPart;
	CloseHandle(File);
	if (!Ok || State->Fake != (DisplayFakeMode() >= 0) || (State->Tablet != 0 && State->Tablet != 1)) return FALSE;
	// Old versions used the first word as a boolean or reserved field.
	if (Legacy && State->HostPid <= 1 && (Bytes == 8 || Bytes == 12))
	{
		State->HostPid = 0;
		return TRUE;
	}
	return Bytes == sizeof(*State) && State->Version == STATE_VERSION;
}

static BOOL LoadState(STREAM_STATE* State)
{
	if (ReadState(STATE_FILE, State, TRUE))
	{
		// A crash can interrupt the second rename after panel creation.
		STREAM_STATE Backup;
		if (State->Tablet && !State->Fake && !State->Panel.Device[0] &&
			ReadState(BACKUP_FILE, &Backup, FALSE) && Backup.Tablet &&
			State->HostPid == Backup.HostPid && !CompareFileTime(&State->HostCreated, &Backup.HostCreated) &&
			FileTimeStamp(BACKUP_FILE) >= FileTimeStamp(STATE_FILE))
			*State = Backup;
		return TRUE;
	}
	return ReadState(BACKUP_FILE, State, FALSE) && State->Tablet;
}

static void ClearState(void)
{
	Remove(BACKUP_FILE);
	Remove(STATE_FILE);
	Remove(SLEEP_FILE);
}

// An empty watch file is the original TV format. Keep the tablet selection
// across sleep even when the active display has been returned to the TV.
static BOOL WriteWatch(BOOL Tablet)
{
	if (!Tablet) return Mark(WATCH_FILE);
	wchar_t Path[MAX_PATH];
	if (!TvDataPath(WATCH_FILE, Path, _countof(Path))) return FALSE;
	HANDLE File = CreateFileW(Path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);
	if (File == INVALID_HANDLE_VALUE) return FALSE;
	DWORD Bytes;
	BOOL Ok = WriteFile(File, "T", 1, &Bytes, NULL) && Bytes == 1;
	CloseHandle(File);
	return Ok;
}

static BOOL TabletWatch(void)
{
	wchar_t Path[MAX_PATH];
	WIN32_FILE_ATTRIBUTE_DATA Info;
	return TvDataPath(WATCH_FILE, Path, _countof(Path)) &&
		GetFileAttributesExW(Path, GetFileExInfoStandard, &Info) && Info.nFileSizeLow == 1;
}

static HANDLE LockStream(void)
{
	HANDLE Lock = CreateMutexW(NULL, FALSE, L"Local\\CouchSwitch.StreamLock");
	if (!Lock) return(NULL);
	DWORD Wait = WaitForSingleObject(Lock, 45000);
	if (Wait == WAIT_OBJECT_0 || Wait == WAIT_ABANDONED) return(Lock);
	CloseHandle(Lock);
	return(NULL);
}

static void UnlockStream(HANDLE Lock)
{
	ReleaseMutex(Lock);
	CloseHandle(Lock);
}

// The detached frame-rate worker can outlive a switch. Do not read a
// transient 800x600 desktop in the middle of a restore or the next Do.
int StreamSettledTarget(const TV_CONFIG* Tv)
{
	HANDLE Lock = LockStream();
	if (!Lock) return(DISPLAY_TARGET_UNKNOWN);
	int Target = DisplayCurrentTarget(Tv);
	if (DisplayFakeMode() >= 0 && StreamPending())
	{
		STREAM_STATE State;
		if (LoadState(&State) && State.Tablet) Target = DISPLAY_TARGET_VIRTUAL;
		else if (Tv->StreamOnTv) Target = DISPLAY_TARGET_TV;
	}
	UnlockStream(Lock);
	return(Target);
}

static void NotifyWatcher(void)
{
	HANDLE Event = OpenEventW(EVENT_MODIFY_STATE, FALSE, WATCH_EVENT);
	if (Event)
	{
		SetEvent(Event);
		CloseHandle(Event);
	}
}

BOOL StreamSleepRequested(void)
{
	return(FileExists(SLEEP_FILE));
}

typedef enum { END_SILENT, END_UNDO } END_REASON;
static LONG EnsureTvOutput(const TV_CONFIG* Tv);

static BOOL ReturnFromTablet(const TV_CONFIG* Tv, BOOL Fake, const TABLET_ID* Owned)
{
	if (Fake)
	{
		TvLog(L"Test mode: release tablet and return to TV.");
		FrameGenFollowScreen(Tv);
		return TRUE;
	}
	WindowLayoutBefore();
	// Do not disconnect the last working screen if HDMI isn't available.
	LONG Result = EnsureTvOutput(Tv);
	BOOL Ok = Result == ERROR_SUCCESS && (!Owned || TabletRelease(Owned));
	if (Ok && !DisplayTvIsOnly(Tv)) Ok = EnsureTvOutput(Tv) == ERROR_SUCCESS;
	WindowLayoutAfter(FALSE);
	if (Ok)
	{
		TvLog(L"Stream: TV output verified after tablet return.");
		SteamFitBigPicture(SteamBigPictureWindow());
		FrameGenFollowScreen(Tv);
	}
	else TvLog(L"Stream: TV return incomplete (route %ld). Keeping tablet ownership for retry.", Result);
	return Ok;
}

// Power-on needs an explicit Undo or manual recovery. Never infer a
// quit from an idle client, a failed handshake, host exit or sleep cleanup.
static BOOL FinishSession(const TV_CONFIG* Tv, END_REASON Reason, STREAM_STATE State)
{
	BOOL Wake = Reason == END_UNDO && TvIsConfigured(Tv) &&
		!StreamSleepRequested() && (State.Tablet || DisplayTvIsOnly(Tv));
	BOOL Ready = TRUE;
	if (Wake)
	{
		Sleep(750);
		if (StreamSleepRequested()) return TRUE;
		Ready = TvWakeUnless(Tv, 15000, L"stream ended", StreamSleepRequested);
		if (Ready && State.Tablet && !State.Fake && !DisplayTargetConnected(Tv, TRUE) && !StreamSleepRequested())
		{
			TvSetInput(Tv);
			// Power acknowledgement can precede the HDMI hotplug notification.
			for (int i = 0; i < 20 && !StreamSleepRequested() && !DisplayTargetConnected(Tv, TRUE); i++)
				Sleep(250);
		}
	}
	if (Reason == END_UNDO && StreamSleepRequested()) return TRUE;
	if (State.Tablet && !ReturnFromTablet(Tv, State.Fake, State.Panel.Device[0] ? &State.Panel : NULL)) return FALSE;
	if (Wake && Ready) Ready = TvSelectPcUnless(Tv, L"stream ended", StreamSleepRequested);
	if (Wake && !Ready && !StreamSleepRequested())
		TvLog(L"Stream: TV power or HDMI %lu could not be confirmed.", Tv->HdmiPort);
	if (Reason == END_UNDO && StreamSleepRequested()) return TRUE;
	TvStreamClear();
	ClearState();
	TvLog(L"Stream: %s. Keeping the current Windows output.",
		Reason == END_UNDO ? L"session ended" : L"guard cleared");
	return Ready;
}

static BOOL Finish(const TV_CONFIG* Tv, END_REASON Reason)
{
	if (!StreamPending()) return TRUE;
	STREAM_STATE State;
	return LoadState(&State) && FinishSession(Tv, Reason, State);
}

// A network probe may finish after Undo has already powered the TV back on.
// Serialize the final check and power change with Begin and Finish.
void StreamRecheck(const TV_CONFIG* Tv, ULONGLONG Started)
{
	// A quick disconnect followed by a new launch must invalidate the
	// previous delayed check, even while its network query is in flight.
	if (!Started) return;
	for (int i = 0; i < 10; i++)
	{
		Sleep(1000);
		if (Started != FileTimeStamp(L"stream.active") || StreamSleepRequested()) return;
	}
	if (!TvStreamHookIsSet() || !TvIsShowingPc(Tv)) return;
	HANDLE Lock = LockStream();
	if (!Lock) return;
	if (Started == FileTimeStamp(L"stream.active") && TvStreamHookIsSet() &&
		!StreamSleepRequested() && TvIsShowingPcWithin(Tv, 500) && !StreamSleepRequested())
		TvTurnOff(Tv, 3000, L"stream started, second check");
	UnlockStream(Lock);
}

static void CheckTvLater(void)
{
	wchar_t Exe[MAX_PATH], Command[MAX_PATH + 64];
	STARTUPINFOW Startup = { sizeof(Startup) };
	PROCESS_INFORMATION Process = { 0 };
	DWORD Length = GetModuleFileNameW(NULL, Exe, _countof(Exe));
	if (!Length || Length >= _countof(Exe)) return;
	ULONGLONG Started = FileTimeStamp(L"stream.active");
	if (!Started) return;
	swprintf_s(Command, _countof(Command), L"\"%s\" --stream-recheck %llu", Exe, Started);
	if (CreateProcessW(Exe, Command, NULL, NULL, FALSE, DETACHED_PROCESS, NULL, NULL, &Startup, &Process))
	{
		CloseHandle(Process.hThread);
		CloseHandle(Process.hProcess);
	}
}

static STREAM_APP StreamForeground(void)
{
	HWND Tray = FindWindowW(L"CouchSwitch_WndClass", L"CouchSwitch_Systray_Window");
	DWORD_PTR Reply = 0;
	STREAM_APP App = { 0 };
	if (Tray && SendMessageTimeoutW(Tray, WM_STREAM_FOREGROUND, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 450, &Reply))
		App.Window = (HWND)Reply;
	else App.Window = SteamStreamForeground(FALSE);
	if (App.Window && !GetWindowThreadProcessId(App.Window, &App.Pid)) App.Window = NULL;
	return App;
}

// Opening Big Picture and giving it focus are separate decisions.
static void OpenBigPicture(STREAM_APP App, BOOL EnteringXbox)
{
	if (DisplayFakeMode() >= 0)
	{
		TvLog(L"Test mode: would open Steam Big Picture.");
		return;
	}
	HWND Window = SteamBigPictureWindow();
	if (App.Window)
	{
		TvLog(L"Stream: keeping foreground app (PID %lu), Big Picture %s.", App.Pid,
			Window ? L"already open" : L"requested");
		// The configured Xbox home app can also launch Steam asynchronously.
		if (!Window || EnteringXbox)
		{
			HWND Tray = FindWindowW(L"CouchSwitch_WndClass", L"CouchSwitch_Systray_Window");
			if (Tray) SendMessageTimeoutW(Tray, WM_STREAM_GUARD, (WPARAM)App.Window, App.Pid,
				SMTO_ABORTIFHUNG | SMTO_BLOCK, 450, NULL);
		}
		if (Window)
		{
			if (IsIconic(Window)) ShowWindowAsync(Window, SW_SHOWNOACTIVATE);
			return;
		}
	}
	else if (Window && Window == GetForegroundWindow()) return;
	if ((INT_PTR)ShellExecuteW(NULL, L"open", L"steam://open/bigpicture", NULL, NULL,
		App.Window ? SW_SHOWNOACTIVATE : SW_SHOWNORMAL) <= 32)
	{
		TvLog(L"Stream: Steam Big Picture launch failed.");
		return;
	}
	for (int i = 0; i < 20 && !FileExists(SLEEP_FILE); i++)
	{
		Sleep(150);
		Window = SteamBigPictureWindow();
		if (!Window) continue;
		if (App.Window) return;
		if (IsIconic(Window)) ShowWindowAsync(Window, SW_RESTORE);
		if (Window == GetForegroundWindow() || SetForegroundWindow(Window)) return;
	}
	TvLog(App.Window ? L"Stream: waiting for Steam Big Picture to open." : L"Stream: Steam Big Picture not in front yet.");
}

// Sunshine runs the application command after its prep commands. On a
// resume without Do it does not relaunch the app, so we open Steam ourselves.
static BOOL HostLaunchesBigPicture(void)
{
	wchar_t App[128];
	DWORD Length = GetEnvironmentVariableW(L"SUNSHINE_APP_NAME", App, _countof(App));
	return(Length && Length < _countof(App) && _wcsicmp(App, L"Steam Big Picture") == 0);
}

// The encoder request never selects a Windows display mode.
static void DescribeClientMode(BOOL Tablet)
{
	wchar_t Hdr[12];
	DWORD Width = 0, Height = 0, Fps = 0;
	wchar_t Value[16];
	const wchar_t* Names[] = { L"SUNSHINE_CLIENT_WIDTH", L"SUNSHINE_CLIENT_HEIGHT", L"SUNSHINE_CLIENT_FPS" };
	DWORD* Fields[] = { &Width, &Height, &Fps };
	for (int i = 0; i < 3; i++)
	{
		DWORD Length = GetEnvironmentVariableW(Names[i], Value, _countof(Value));
		if (!Length || Length >= _countof(Value)) return;
		*Fields[i] = wcstoul(Value, NULL, 10);
	}
	DWORD Size = GetEnvironmentVariableW(L"SUNSHINE_CLIENT_HDR", Hdr, _countof(Hdr));
	if (!Size || Size >= _countof(Hdr)) return;
	BOOL HdrOn = _wcsicmp(Hdr, L"true") == 0 || wcscmp(Hdr, L"1") == 0;
	TvLog(L"Stream: client requested %lux%lu at %lu FPS, HDR %s. %s",
		Width, Height, Fps, HdrOn ? L"on" : L"off", Tablet ? L"Using tablet profile." : L"Keeping TV display settings.");
}

static BOOL TvOutputActive(const TV_CONFIG* Tv)
{
	return(DisplayFakeMode() >= 0 ? StreamPending() : DisplayTvIsOnly(Tv));
}

// Use the already active TV without touching Windows' display configuration.
// Otherwise select the physical TV group with its remembered mode.
static LONG EnsureTvOutput(const TV_CONFIG* Tv)
{
	BOOL Fake = DisplayFakeMode() >= 0;
	if (DisplayTvIsOnly(Tv)) return ERROR_SUCCESS;
	if (!DisplayTargetConnected(Tv, TRUE)) return ERROR_NOT_FOUND;
	LONG Result = DisplaySwitch(Tv, TRUE, FALSE);
	if (Result != ERROR_SUCCESS || Fake) return Result;
	int Stable = 0;
	for (int i = 0; i < 20; ++i)
	{
		Sleep(150);
		Stable = DisplayTvIsOnly(Tv) ? Stable + 1 : 0;
		if (Stable == 2) return ERROR_SUCCESS;
	}
	return ERROR_TIMEOUT;
}

static int CancelStart(const TV_CONFIG* Tv, LONG Error)
{
	TvLog(L"Stream: output not confirmed (%ld). Cancelling preparation.", Error);
	WindowLayoutAfter(FALSE);
	Remove(WATCH_FILE);
	Finish(Tv, END_SILENT);
	TvStreamClear();
	return 1;
}

// Record the Windows device identity only after our own create request.
// A panel that already existed at launch never enters this path.
static LONG ConnectTablet(const TV_CONFIG* Tv, BOOL Create)
{
	BOOL Created;
	LONG Result = TabletConnect(Tv, Create, &Created);
	if (!Created) return Result;
	STREAM_STATE State;
	if (!LoadState(&State) || !State.Tablet) return ERROR_INVALID_DATA;
	if (!State.Fake && !TabletIdentity(&State.Panel))
	{
		TvLog(L"Stream: cannot identify the newly created Zako display.");
		return Result == ERROR_SUCCESS ? ERROR_NOT_FOUND : Result;
	}
	// Keep a separate copy so a missing or truncated session file is recoverable.
	if (!SaveState(BACKUP_FILE, &State, TRUE) || !SaveState(STATE_FILE, &State, TRUE))
	{
		TvLog(L"Stream: cannot persist tablet recovery data.");
		return ERROR_WRITE_FAULT;
	}
	return Result;
}

static int Begin(const TV_CONFIG* Tv, BOOL Resume, BOOL Tablet)
{
	BOOL Fake = DisplayFakeMode() >= 0;
	BOOL WasTv = DisplayTvIsOnly(Tv);
	BOOL HostLaunch = !Resume && HostLaunchesBigPicture();
	BOOL ContinueTablet = FALSE;
	if (!StreamPending() && FileExists(WATCH_FILE) && TabletWatch() != Tablet)
	{
		TvLog(L"Stream: an existing paused profile must be quit first.");
		return 1;
	}
	if (StreamPending())
	{
		STREAM_STATE Previous;
		if (!LoadState(&Previous)) return 1;
		if (HostReplaced(&Previous))
		{
			Remove(WATCH_FILE);
			if (!Finish(Tv, END_SILENT)) return 1;
			WasTv = DisplayTvIsOnly(Tv);
		}
		else if (Previous.Tablet != Tablet && FileExists(WATCH_FILE))
		{
			TvLog(L"Stream: end the current session before changing display profiles.");
			return 1;
		}
		if (Previous.Tablet == Tablet && !StreamSleepRequested() && TvStreamHookIsSet() && FileExists(WATCH_FILE))
		{
			// Ordinary resumes must not switch, reopen Steam or restart LS.
			if (Tablet ? (Fake || DisplayCurrentTarget(Tv) == DISPLAY_TARGET_VIRTUAL) :
				(!Tv->StreamOnTv || TvOutputActive(Tv)))
			{
				if (Resume)
				{
					TvLog(L"Stream: client resumed; keeping the existing session.");
					if (TvIsShowingPcWithin(Tv, 500) && !StreamSleepRequested())
						TvTurnOff(Tv, 3000, L"stream resumed");
				}
				return 0;
			}
			ContinueTablet = Tablet;
		}
		if (!ContinueTablet && StreamPending() && (!Finish(Tv, END_SILENT) || StreamPending())) return 1;
	}
	if (Tablet && !ContinueTablet && (!DisplayTargetConnected(Tv, TRUE) || TabletAvailability() != ERROR_NOT_FOUND))
	{
		TvLog(L"Stream: no TV return path or tablet already in use. Leaving existing displays alone.");
		return 1;
	}
	TvStreamSet();
	if (!Tablet && !Tv->StreamOnTv && !TvAutomationAllowed(Tv) &&
		!(TvIsConfigured(Tv) && TvXboxModeOrUnrestricted(Tv) && TvIsShowingPc(Tv)))
		return 0;

	if (!ContinueTablet && (Tablet || Tv->StreamOnTv || WasTv))
	{
		STREAM_STATE State = {0};
		State.Version = STATE_VERSION;
		State.Fake = Fake;
		State.Tablet = Tablet;
		if (!TvStreamHostIdentity(&State.HostPid, &State.HostCreated))
			TvLog(L"Stream: host identity unavailable. Using host exit detection.");
		if (!SaveState(STATE_FILE, &State, FALSE))
		{
			TvLog(L"Stream: could not record session. Leaving screens alone.");
			TvStreamClear();
			return 1;
		}
		if (!WriteWatch(Tablet))
		{
			ClearState();
			Remove(WATCH_FILE);
			TvStreamClear();
			return 1;
		}
		NotifyWatcher();
	}
	if (Tablet || Tv->StreamOnTv)
	{
		if (!Resume) DescribeClientMode(Tablet);
		STREAM_APP App = {0};
		if (!HostLaunch && !Fake) App = StreamForeground();
		BOOL Change = Tablet || !WasTv;
		if (Change)
		{
			WindowLayoutBefore();
			LONG Error = Tablet ? ConnectTablet(Tv, !ContinueTablet || TabletAvailability() == ERROR_NOT_FOUND) : EnsureTvOutput(Tv);
			if (Error != ERROR_SUCCESS) return CancelStart(Tv, Error);
		}
		if (!Tablet) TvLog(Change ? L"Stream: switched to the TV output." : L"Stream: keeping the active TV output.");
		if (StreamSleepRequested()) return 0;
		BOOL EnteringXbox = !XboxModeQuery();
		if (EnteringXbox && !XboxModeSet(TRUE, 5000))
			TvLog(L"Stream: Xbox Mode not confirmed. Continuing with Steam Big Picture.");
		if (StreamSleepRequested()) return 0;
		LASTINPUTINFO Before = { sizeof(Before) };
		BOOL CheckFocus = App.Window && GetLastInputInfo(&Before);
		if (!HostLaunch) OpenBigPicture(App, EnteringXbox);
		else TvLog(L"Stream: Sunshine will launch Steam Big Picture.");
		if (StreamSleepRequested()) return 0;
		if (!Fake)
		{
			if (Change || EnteringXbox) Sleep(600);
			if (StreamSleepRequested()) return 0;
			if (Tablet ? !TabletActive(Tv) : !DisplayTvIsOnly(Tv))
			{
				if (!Change) WindowLayoutBefore();
				Change = TRUE;
				LONG Error = Tablet ? ConnectTablet(Tv, FALSE) : EnsureTvOutput(Tv);
				if (Error != ERROR_SUCCESS) return CancelStart(Tv, Error);
			}
			if (Change) SteamFitBigPicture(SteamBigPictureWindow());
			LASTINPUTINFO Now = { sizeof(Now) };
			if (CheckFocus && GetLastInputInfo(&Now) && Now.dwTime == Before.dwTime)
				SteamReturnToApp(App);
		}
		if (Change)
		{
			WindowLayoutAfter(FALSE);
			FrameGenFollowScreen(Tv);
		}
	}
	if (TvIsShowingPcWithin(Tv, 500)) TvTurnOff(Tv, 3000, L"stream started");
	if (TvIsConfigured(Tv)) CheckTvLater();
	return 0;
}

static int StartMode(const TV_CONFIG* Tv, BOOL Tablet)
{
	HANDLE Lock = LockStream();
	if (!Lock) return(1);
	int Result = Begin(Tv, FALSE, Tablet);
	UnlockStream(Lock);
	return(Result);
}

int StreamStart(const TV_CONFIG* Tv) { return StartMode(Tv, FALSE); }
int StreamTabletStart(const TV_CONFIG* Tv) { return StartMode(Tv, TRUE); }

// Compatibility with a running host that still caches the old apps.json.
// New Desktop entries have no command. Idle clients must remain resumable;
// only Undo or loss of Sunshine ends this legacy placeholder.
int StreamDesktop(void)
{
	if (!FileExists(WATCH_FILE) && !TvStreamHookIsSet()) return 0;
	TvLog(L"Stream: cached Desktop command supports pause and resume.");
	unsigned Missing = 0;
	while (FileExists(WATCH_FILE) || TvStreamHookIsSet())
	{
		if (TvStreamHostState(NULL) != TV_STREAM_HOST_NONE) Missing = 0;
		else if (++Missing >= 3) break;
		Sleep(750);
	}
	return 0;
}

static int EndMode(const TV_CONFIG* Tv, BOOL Tablet)
{
	HANDLE Lock = LockStream();
	if (!Lock) return(1);
	STREAM_STATE State;
	BOOL Known = LoadState(&State);
	if (Known ? State.Tablet != Tablet : (FileExists(WATCH_FILE) && TabletWatch() != Tablet))
	{
		TvLog(L"Stream: ignored an Undo for a different profile.");
		UnlockStream(Lock);
		return 0;
	}
	// With both records lost, the matching hook and watch still authorize
	// a return to TV, but cannot identify a panel for driver removal.
	BOOL LostTablet = !Known && Tablet && TabletWatch() && TvStreamHookIsSet() &&
		DisplayCurrentTarget(Tv) == DISPLAY_TARGET_VIRTUAL;
	Remove(WATCH_FILE);
	// Sunshine runs Undo synchronously before its capture loop has
	// completely stopped. Defer TV power handling during sleep
	// rather than blocking Undo across the next launch.
	BOOL Ok = TRUE;
	if (StreamSleepRequested())
		TvLog(L"Stream: sleep Undo deferred to resident recovery after resume.");
	else if (LostTablet)
	{
		STREAM_STATE Lost = {0};
		Lost.Tablet = TRUE;
		Lost.Fake = DisplayFakeMode() >= 0;
		Ok = FinishSession(Tv, END_UNDO, Lost);
		if (!Ok && !StreamPending() && DisplayCurrentTarget(Tv) == DISPLAY_TARGET_VIRTUAL) Mark(STATE_FILE);
	}
	else if (Known)
		Ok = FinishSession(Tv, TvStreamHookIsSet() ? END_UNDO : END_SILENT, State);
	TvStreamClear();
	UnlockStream(Lock);
	NotifyWatcher();
	return(Ok ? 0 : 1);
}

int StreamEnd(const TV_CONFIG* Tv) { return EndMode(Tv, FALSE); }
int StreamTabletEnd(const TV_CONFIG* Tv) { return EndMode(Tv, TRUE); }

// Never wait for another process's mutex, the shell, or the network in a power
// callback. The watcher can finish the work after Windows has thawed the session.
static volatile LONG Suspending;
static volatile LONG64 IgnoreClientUntil;
static volatile LONG64 ResumeTick;
static volatile LONG64 RecoveryDue;

// The stream mutex serializes the last identity/foreground check with new Do
// and Undo commands. Only a saved panel identity authorizes driver removal.
static BOOL RecoverOutput(const TV_CONFIG* Tv, BOOL Manual)
{
	if (Suspending) return FALSE;
	STREAM_STATE State;
	BOOL Known = LoadState(&State);
	int Host = TvStreamHostState(NULL);
	if (!Manual)
	{
		if (Known) return TRUE;
		if (Host == TV_STREAM_HOST_CLIENT) return !StreamSleepRequested();
		// No valid state, but a live host with both pause markers may still
		// own a resumable session. Only an explicit request can override it.
		if (Host == TV_STREAM_HOST_IDLE && FileExists(WATCH_FILE) &&
			TvStreamHookIsSet() && !StreamSleepRequested()) return TRUE;
	}

	int Target = DisplayCurrentTarget(Tv);
	if (Target == DISPLAY_TARGET_UNKNOWN) return FALSE;
	if (Target != DISPLAY_TARGET_VIRTUAL)
	{
		if (!Manual && !Known && (StreamPending() || StreamSleepRequested()))
		{
			Remove(WATCH_FILE);
			TvStreamClear();
			ClearState();
		}
		return TRUE;
	}
	if (Manual && Known && !State.Tablet) return FALSE;
	TvLog(L"Stream: %s TV recovery from Zako.", Manual ? L"manual" : L"orphaned output requires");
	if (Manual)
	{
		// A failed silent return after resume can leave the sleep marker
		// in place indefinitely if the TV only advertises HDMI when on.
		if (Suspending) return FALSE;
		Remove(SLEEP_FILE);
		if (Suspending || StreamSleepRequested())
		{
			Mark(SLEEP_FILE);
			return FALSE;
		}
		if (!Known)
		{
			ZeroMemory(&State, sizeof(State));
			State.Tablet = TRUE;
			State.Fake = DisplayFakeMode() >= 0;
		}
		Remove(WATCH_FILE);
		BOOL Ok = FinishSession(Tv, END_UNDO, State);
		if (!Ok && !StreamPending() && DisplayCurrentTarget(Tv) == DISPLAY_TARGET_VIRTUAL) Mark(STATE_FILE);
		TvStreamClear();
		NotifyWatcher();
		return Ok;
	}
	// With neither valid record, never issue a driver destroy command.
	BOOL Ok = ReturnFromTablet(Tv, DisplayFakeMode() >= 0, NULL);
	if (Ok)
	{
		Remove(WATCH_FILE);
		TvStreamClear();
		ClearState();
	}
	return Ok;
}

BOOL StreamEmergencyTv(const TV_CONFIG* Tv)
{
	HANDLE Lock = LockStream();
	if (!Lock) return FALSE;
	BOOL Ok = RecoverOutput(Tv, TRUE);
	UnlockStream(Lock);
	return Ok;
}

static void ScheduleRecoveryCheck(DWORD Delay)
{
	InterlockedExchange64(&RecoveryDue, (LONG64)GetTickCount64() + Delay);
	NotifyWatcher();
}

// Opt-in portable installation only. Never restart a service or launch an
// arbitrary process found by name. The normal Windows launch policy applies.
static wchar_t HostExe[MAX_PATH], HostDir[MAX_PATH], HostLog[MAX_PATH];
static volatile LONG64 SleepLogOffset = -1;
static volatile LONG64 HostCrashedAt;

static void ConfigureHostRecovery(void)
{
	wchar_t Fake[MAX_PATH];
	DWORD Size = GetEnvironmentVariableW(L"COUCHSWITCH_FAKE_STREAM", Fake, _countof(Fake));
	if (Size || DisplayFakeMode() >= 0)
	{
		if (Size && Size + 5 < _countof(Fake)) swprintf_s(HostLog, _countof(HostLog), L"%s.log", Fake);
		return;
	}
	wchar_t Path[MAX_PATH];
	Size = sizeof(Path);
	if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\CouchSwitch", L"SunshinePortablePath",
		RRF_RT_REG_SZ, NULL, Path, &Size) != ERROR_SUCCESS) return;
	wchar_t* Name = wcsrchr(Path, L'\\');
	if (!Name || _wcsicmp(Name + 1, L"sunshine.exe") || Path[1] != L':' || Path[2] != L'\\') return;
	if (GetFileAttributesW(Path) == INVALID_FILE_ATTRIBUTES) return;
	*Name = 0;
	if (wcslen(Path) + 24 >= MAX_PATH) return;
	wcscpy_s(HostDir, _countof(HostDir), Path);
	swprintf_s(HostLog, _countof(HostLog), L"%s\\config\\sunshine.log", Path);
	*Name = L'\\';
	wcscpy_s(HostExe, _countof(HostExe), Path);
}

static void RememberHostLog(void)
{
	WIN32_FILE_ATTRIBUTE_DATA File;
	LARGE_INTEGER Size;
	Size.QuadPart = -1;
	if (HostLog[0] && GetFileAttributesExW(HostLog, GetFileExInfoStandard, &File))
	{
		Size.LowPart = File.nFileSizeLow;
		Size.HighPart = (LONG)File.nFileSizeHigh;
	}
	InterlockedExchange64(&SleepLogOffset, Size.QuadPart);
}

// Moonlight can cause a user-present notification even before Sunshine
// starts the Do command. Consider only new requests since this sleep.
static BOOL HostReceivedRequest(void)
{
	LONGLONG Offset = InterlockedCompareExchange64(&SleepLogOffset, 0, 0);
	if (Offset < 0) return(FALSE);
	HANDLE File = CreateFileW(HostLog, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (File == INVALID_HANDLE_VALUE) return(FALSE);
	LARGE_INTEGER Size, Start;
	BOOL Found = FALSE;
	if (GetFileSizeEx(File, &Size))
	{
		Start.QuadPart = Size.QuadPart < Offset ? 0 : Offset;
		if (Size.QuadPart - Start.QuadPart > 65536) Start.QuadPart = Size.QuadPart - 65536;
		char Text[65537];
		DWORD Bytes = 0;
		if (Size.QuadPart > Start.QuadPart && SetFilePointerEx(File, Start, NULL, FILE_BEGIN) &&
			ReadFile(File, Text, sizeof(Text) - 1, &Bytes, NULL))
		{
			Text[Bytes] = 0;
			Found = strstr(Text, "Launch request from IP:") != NULL || strstr(Text, "Resume request from IP:") != NULL;
		}
	}
	CloseHandle(File);
	return(Found);
}

// A launch request buys the client time, but cannot veto waking the TV.
// The TV worker rechecks the actual hook and active client after this wait.
void StreamWaitForLaunch(void)
{
	ULONGLONG Wake = (ULONGLONG)InterlockedCompareExchange64(&ResumeTick, 0, 0);
	if (!HostLog[0] || !Wake || GetTickCount64() - Wake >= 8000) return;
	BOOL Requested = FALSE;
	while (!Suspending && GetTickCount64() - Wake < 8000)
	{
		if (TvStreamHookIsSet()) return;
		if (GetTickCount64() - Wake >= 2200)
		{
			if ((ULONGLONG)InterlockedCompareExchange64(&HostCrashedAt, 0, 0) >= Wake) return;
			if (!Requested)
			{
				if (!HostReceivedRequest()) return;
				Requested = TRUE;
				TvLog(L"PC wake: waiting for the Sunshine launch to establish a stream.");
			}
		}
		Sleep(150);
	}
}

static void CheckHostExit(HANDLE Process)
{
	DWORD Code;
	if (!GetExitCodeProcess(Process, &Code) || (Code & 0xC0000000UL) != 0xC0000000UL)
		return; // Normal exit, deliberate stop or update.
	InterlockedExchange64(&HostCrashedAt, (LONG64)GetTickCount64());
	TvLog(L"Stream: portable Sunshine crashed (0x%08lx). Checking for a replacement.", Code);
	Sleep(1300);
	if (Suspending || TvStreamHostState(NULL) != TV_STREAM_HOST_NONE) return;
	SHELLEXECUTEINFOW Launch = { sizeof(Launch) };
	Launch.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
	Launch.lpFile = HostExe;
	Launch.lpDirectory = HostDir;
	Launch.nShow = SW_HIDE;
	if (ShellExecuteExW(&Launch)) TvLog(L"Stream: restarted portable Sunshine after a crash.");
	else TvLog(L"Stream: portable Sunshine restart failed (%lu).", GetLastError());
}

BOOL StreamSuspend(const TV_CONFIG* Tv, BOOL* FollowOnWake)
{
	InterlockedExchange(&Suspending, TRUE);
	if (FollowOnWake) *FollowOnWake = FALSE;
	if (Tv) RememberHostLog();
	if (!StreamPending() && !TabletWatch()) return(FALSE);
	if (!Mark(SLEEP_FILE)) TvLog(L"Stream: failed to record sleep.");
	// A tablet session returns to the TV on wake, even when it started
	// at the desk. The caller still checks user presence and reconnection.
	if (Tv && FollowOnWake)
	{
		STREAM_STATE State;
		BOOL Tablet = LoadState(&State) ? State.Tablet : TabletWatch();
		*FollowOnWake = Tablet ?
			TvIsConfigured(Tv) && TvXboxModeOrUnrestricted(Tv) : TvAutomationAllowed(Tv);
	}
	NotifyWatcher();
	return(TRUE);
}

void StreamResume(void)
{
	LONG64 Now = (LONG64)GetTickCount64();
	InterlockedExchange64(&ResumeTick, Now);
	InterlockedExchange64(&IgnoreClientUntil, Now + 20000);
	InterlockedExchange(&Suspending, FALSE);
	ScheduleRecoveryCheck(3000);
}

static TV_CONFIG CurrentSettings(void)
{
	TV_CONFIG Tv;
	HKEY Key;
	TvDefaults(&Tv);
	if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\CouchSwitch", 0, KEY_READ, &Key) == ERROR_SUCCESS)
	{
		TvLoadConfig(Key, &Tv);
		RegCloseKey(Key);
	}
	return(Tv);
}

// A Sunshine app can stay launched across several client connections. After a
// disconnect keep watching until Undo, so a resume without a Do works as well.
// Outside a session the worker sleeps after a single startup or wake check.
static DWORD WINAPI WatchThread(void* Parameter)
{
	HANDLE Event = (HANDLE)Parameter;
	BOOL Seen = FALSE, Paused = FALSE;
	ULONGLONG Last = GetTickCount64(), Session = 0, HostGone = 0;
	HANDLE Observed = NULL;
	for (;;)
	{
		if (!Suspending && Observed && WaitForSingleObject(Observed, 0) == WAIT_OBJECT_0)
		{
			CheckHostExit(Observed);
			CloseHandle(Observed);
			Observed = NULL;
		}
		ULONGLONG Stamp = SessionTime();
		BOOL Pending = Stamp != 0;
		if (Session != Stamp)
		{
			if (Pending && Observed)
			{
				CloseHandle(Observed);
				Observed = NULL;
			}
			Session = Stamp;
			if (Pending && !Observed && HostExe[0])
			{
				Observed = TvOpenStreamHost(HostExe);
				if (Observed) TvLog(L"Stream: watching portable Sunshine for abnormal exit.");
			}
			HostGone = 0;
			Last = GetTickCount64();
			Seen = Paused = FALSE;
		}
		if (!Pending && Observed && GetTickCount64() - Last >= 60000)
		{
			CloseHandle(Observed);
			Observed = NULL;
		}
		LONG64 Due = InterlockedCompareExchange64(&RecoveryDue, 0, 0);
		if (Due && !Suspending && (LONG64)GetTickCount64() >= Due &&
			InterlockedCompareExchange64(&RecoveryDue, 0, Due) == Due)
		{
			HANDLE Lock = LockStream();
			TV_CONFIG Current = CurrentSettings();
			BOOL Done = Lock && RecoverOutput(&Current, FALSE);
			if (Lock) UnlockStream(Lock);
			if (!Done) ScheduleRecoveryCheck(5000);
			continue;
		}
		if (!Pending && !Due && !FileExists(WATCH_FILE))
		{
			// The host may crash just after closing the old session on wake.
			HANDLE Waits[] = { Event, Observed };
			WaitForMultipleObjects(Observed && !Suspending ? 2 : 1, Waits, FALSE, Observed ? 60000 : INFINITE);
			continue;
		}
		if (Suspending)
		{
			// The capture device must remain valid while Sunshine unwinds.
			// Sleep only records intent. Do all display work after resume.
			WaitForSingleObject(Event, INFINITE);
			continue;
		}
		BOOL Sleeping = FileExists(SLEEP_FILE);
		int Host = TvStreamHostState(NULL);
		BOOL Client = Host == TV_STREAM_HOST_CLIENT;
		if (Pending && Sleeping)
		{
			// Allow capture teardown and the display driver to settle. Some
			// hosts retain stale UDP sockets, so cap the grace period.
			ULONGLONG Wake = (ULONGLONG)InterlockedCompareExchange64(&ResumeTick, 0, 0);
			ULONGLONG SinceWake = GetTickCount64() - Wake;
			if (Wake && (SinceWake < (Client ? 3000ULL : 2200ULL) ||
				(SinceWake < 8000 && HostReceivedRequest())))
			{
				WaitForSingleObject(Event, 150);
				continue;
			}
		}
		if (!Pending && Host == TV_STREAM_HOST_NONE)
		{
			HANDLE Lock = LockStream();
			if (Lock)
			{
				if (!StreamPending() && TvStreamHostState(NULL) == TV_STREAM_HOST_NONE) Remove(WATCH_FILE);
				UnlockStream(Lock);
			}
		}
		if (!Client) InterlockedExchange64(&IgnoreClientUntil, 0);
		ULONGLONG Now = GetTickCount64();
		if (Pending && Client && !Sleeping)
		{
			Last = Now;
			Seen = TRUE;
		}
		// UDP sockets close on pause too. Never discard the guard or the
		// session profile while the Sunshine app can resume.
		if (Pending && !Sleeping && !Paused && Host == TV_STREAM_HOST_IDLE &&
			Now - Last >= (Seen ? 1800ULL : 45000ULL))
		{
			Paused = TRUE;
			TvLog(L"Stream: waiting for resume or explicit exit. TV stays off.");
		}
		if (Host != TV_STREAM_HOST_NONE) HostGone = 0;
		else if (!HostGone) HostGone = Now;
		BOOL Exited = HostGone && Now - HostGone >= 1800;
		// A replacement host may start before even one poll sees an empty
		// process list. Never infer an exit just from the client going idle.
		STREAM_STATE Bound;
		BOOL Replaced = Pending && !Client && Host == TV_STREAM_HOST_IDLE &&
			LoadState(&Bound) && HostReplaced(&Bound);
		BOOL Cleanup = Pending && !FileExists(WATCH_FILE) && !TvStreamHookIsSet();
		BOOL Ended = Pending && (Sleeping || Cleanup || Exited || Replaced);
		BOOL Resume = (!Pending || Paused) && Client && Now >= (ULONGLONG)InterlockedCompareExchange64(&IgnoreClientUntil, 0, 0);
		if (Ended || Resume)
		{
			HANDLE Lock = LockStream();
			if (Lock)
			{
				TV_CONFIG Tv = CurrentSettings();

				if (Ended && !Suspending && SessionTime() == Session &&
					(StreamSleepRequested() == Sleeping) &&
					(Sleeping || Cleanup || TvStreamHostState(NULL) != TV_STREAM_HOST_CLIENT))
				{
					// Revalidate under the lock. A new Do may have superseded
					// the old owner, or a client may already be streaming.
					if (Replaced && (!LoadState(&Bound) || !HostReplaced(&Bound)))
					{
						UnlockStream(Lock);
						continue;
					}
					if (Exited || Replaced)
					{
						TvLog(L"Stream: Sunshine %s, retiring the old session.", Replaced ? L"restarted" : L"stopped");
						Remove(WATCH_FILE);
						TvStreamClear();
					}
					BOOL Finished = LoadState(&Bound) ? Finish(&Tv, END_SILENT) : RecoverOutput(&Tv, FALSE);
					if (!Finished && StreamPending())
					{
						UnlockStream(Lock);
						WaitForSingleObject(Event, 5000);
						continue;
					}
				}
				else if (Resume && !Suspending && SessionTime() == Session && !StreamSleepRequested() && FileExists(WATCH_FILE) &&
					TvStreamHostState(NULL) == TV_STREAM_HOST_CLIENT)
				{
					if (Begin(&Tv, TRUE, TabletWatch()) == 0)
					{
						Session = SessionTime();
						Paused = FALSE;
						Seen = Session != 0;
						if (!Seen)
						{
							// The user may have disabled TV switching and
							// moved to a monitor while disconnected.
							Remove(WATCH_FILE);
							TvStreamClear();
						}
					}
				}
				Last = GetTickCount64();
				UnlockStream(Lock);
			}
		}
		WaitForSingleObject(Event, Pending && !Paused ? 600 : 1500);
	}
}

void StreamWatchStart(void)
{
	ConfigureHostRecovery();
	ScheduleRecoveryCheck(3000);
	// No launch can survive sign-out. Recover a previous session without a TV wake.
	wchar_t Path[MAX_PATH];
	WIN32_FILE_ATTRIBUTE_DATA Info;
	if (TvDataPath(WATCH_FILE, Path, _countof(Path)) && GetFileAttributesExW(Path, GetFileExInfoStandard, &Info))
	{
		ULARGE_INTEGER Stamp;
		Stamp.LowPart = Info.ftLastWriteTime.dwLowDateTime;
		Stamp.HighPart = Info.ftLastWriteTime.dwHighDateTime;
		if (Stamp.QuadPart < TvSessionStartTime())
		{
			Remove(WATCH_FILE);
			if (StreamPending()) Mark(SLEEP_FILE);
		}
	}
	HANDLE Event = CreateEventW(NULL, FALSE, FALSE, WATCH_EVENT);
	HANDLE Thread = Event ? CreateThread(NULL, 0, WatchThread, Event, 0, NULL) : NULL;
	if (Thread) CloseHandle(Thread);
	else TvLog(L"Could not start the stream watcher (error %lu).", GetLastError());
}
