// The Sunshine commands and the resident power/connection watcher run in
// different processes. Keep the original Windows paths until restore succeeds.
#include <Windows.h>
#include <shellapi.h>
#include <cfgmgr32.h>
#include <winioctl.h>
#pragma comment(lib, "cfgmgr32.lib")
#include <stdio.h>
#include "Display.h"
#include "FrameGen.h"
#include "SteamKeys.h"
#include "Stream.h"
#include "WindowLayout.h"

#define STATE_FILE L"stream.display"
#define SLEEP_FILE L"stream.sleep"
#define WATCH_FILE L"stream.watch"
#define WATCH_EVENT L"Local\\CouchSwitch.StreamChanged"
#define VDD_PIPE L"\\\\.\\pipe\\ZakoVDDPipe"

enum { BP_CLOSED, BP_OPEN, BP_MINIMIZED };

static HANDLE LockStream(void);
static void UnlockStream(HANDLE Lock);

typedef struct
{
	UINT32 Count, ModeCount;
	BOOL TvOnly, Xbox, Created, Fake;
	int BigPicture;
	DISPLAYCONFIG_PATH_INFO Paths[16];
	BOOL PowerOnly; // In the previous layout this was zeroed alignment padding.
	DISPLAYCONFIG_MODE_INFO Modes[48];
} SCREENS;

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

// The snapshot is written once per session. A watcher can miss a brief gap
// between Undo and the next Do, so bind its timers to this particular file.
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

static ULONGLONG SnapshotTime(void)
{
	return(FileTimeStamp(STATE_FILE));
}

// Empty watch markers belong to resumable apps. When Sunshine actually
// starts our per-connection Desktop command, annotate this session only.
// A future Begin truncates the marker and restores the default behavior.
static void ClaimDesktop(ULONGLONG Session)
{
	wchar_t Path[MAX_PATH];
	if (!Session || !TvDataPath(WATCH_FILE, Path, _countof(Path))) return;
	HANDLE Lock = LockStream();
	if (!Lock) return;
	if (Session == SnapshotTime() && !FileExists(SLEEP_FILE))
	{
		HANDLE File = CreateFileW(Path, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
		if (File != INVALID_HANDLE_VALUE)
		{
			DWORD Bytes;
			if (!WriteFile(File, &Session, sizeof(Session), &Bytes, NULL) || Bytes != sizeof(Session))
				TvLog(L"Stream: could not mark Desktop session.");
			CloseHandle(File);
		}
	}
	UnlockStream(Lock);
}

static BOOL DesktopOwnsWatch(void)
{
	wchar_t Path[MAX_PATH];
	if (!TvDataPath(WATCH_FILE, Path, _countof(Path))) return(FALSE);
	HANDLE File = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
	if (File == INVALID_HANDLE_VALUE) return(FALSE);
	DWORD Bytes;
	ULONGLONG Session;
	BOOL Match = ReadFile(File, &Session, sizeof(Session), &Bytes, NULL) &&
		Bytes == sizeof(Session) && Session && Session == SnapshotTime();
	CloseHandle(File);
	return(Match);
}

BOOL StreamPending(void)
{
	return(FileExists(STATE_FILE));
}

static BOOL SaveScreens(const SCREENS* Original, BOOL Replace)
{
	wchar_t Path[MAX_PATH], Temp[MAX_PATH];
	if (!TvDataPath(STATE_FILE, Path, _countof(Path)) ||
		!TvDataPath(STATE_FILE L".tmp", Temp, _countof(Temp))) return(FALSE);
	HANDLE File = CreateFileW(Temp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
	if (File == INVALID_HANDLE_VALUE) return(FALSE);
	DWORD Bytes;
	BOOL Saved = WriteFile(File, Original, sizeof(*Original), &Bytes, NULL) &&
		Bytes == sizeof(*Original) && FlushFileBuffers(File);
	CloseHandle(File);
	return(Saved && MoveFileExW(Temp, Path, MOVEFILE_WRITE_THROUGH | (Replace ? MOVEFILE_REPLACE_EXISTING : 0)));
}

static BOOL LoadScreens(SCREENS* Original)
{
	wchar_t Path[MAX_PATH];
	if (!TvDataPath(STATE_FILE, Path, _countof(Path))) return(FALSE);
	HANDLE File = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
	if (File == INVALID_HANDLE_VALUE) return(FALSE);
	DWORD Bytes;
	BOOL Ok = ReadFile(File, Original, sizeof(*Original), &Bytes, NULL) && Bytes == sizeof(*Original);
	CloseHandle(File);
	return(Ok && Original->Count <= _countof(Original->Paths) &&
		Original->ModeCount <= _countof(Original->Modes) &&
		Original->Fake == (DisplayFakeMode() >= 0) &&
		(Original->PowerOnly ? Original->TvOnly && !Original->Count : Original->Fake || Original->Count));
}

// Use the driver's user-session protocol. Read its reply before disconnecting,
// even for DESTROYMONITOR. The display database is the final check.
static BOOL ZakoCommand(const wchar_t* Command)
{
	// ZakoVDD control interface from Sunshine's vdd_control_ioctl.h. Opening
	// the device also wakes an idle driver. Older/user-only installations
	// expose just the named pipe to the interactive user.
	GUID Class = { 0xda9f8c2b, 0x7e4f, 0x49a1, { 0x9d, 0x4e, 0x6f, 0x2b, 0x0e, 0x1a, 0x0c, 0x4d } };
	wchar_t Devices[1024];
	DWORD Bytes, Size = (DWORD)((wcslen(Command) + 1) * sizeof(wchar_t));
	if (CM_Get_Device_Interface_ListW(&Class, NULL, Devices, _countof(Devices),
		CM_GET_DEVICE_INTERFACE_LIST_PRESENT) == CR_SUCCESS && Devices[0])
	{
		HANDLE Device = CreateFileW(Devices, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
			NULL, OPEN_EXISTING, 0, NULL);
		if (Device != INVALID_HANDLE_VALUE)
		{
			BOOL Ok = DeviceIoControl(Device, CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_WRITE_DATA),
				(void*)Command, Size, NULL, 0, &Bytes, NULL);
			CloseHandle(Device);
			return(Ok); // Never issue a second create after the driver received one.
		}
	}
	HANDLE Pipe = CreateFileW(VDD_PIPE, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
	if (Pipe == INVALID_HANDLE_VALUE && WaitNamedPipeW(VDD_PIPE, 1500))
		Pipe = CreateFileW(VDD_PIPE, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
	if (Pipe == INVALID_HANDLE_VALUE)
	{
		TvLog(L"Zako display driver unavailable (error %lu).", GetLastError());
		return(FALSE);
	}
	BOOL Sent = WriteFile(Pipe, Command, Size, &Bytes, NULL) && Bytes == Size;
	if (Sent)
	{
		char Reply[4096];
		for (int i = 0; i < 40; i++)
		{
			if (!PeekNamedPipe(Pipe, NULL, 0, NULL, &Bytes, NULL)) break;
			if (Bytes)
			{
				ReadFile(Pipe, Reply, sizeof(Reply), &Bytes, NULL);
				break;
			}
			Sleep(50);
		}
	}
	CloseHandle(Pipe);
	return(Sent);
}

// Prefer the active route when Windows offers several sources for the same panel.
static LONG FindZako(DISPLAYCONFIG_PATH_INFO* Target)
{
	DISPLAYCONFIG_PATH_INFO* Paths = NULL;
	UINT32 Count = 0;
	LONG Result = DisplayQueryPaths(QDC_ALL_PATHS, &Paths, &Count);
	if (Result != ERROR_SUCCESS) return(Result);
	Result = ERROR_NOT_FOUND;
	for (UINT32 i = 0; i < Count; i++)
	{
		if (!Paths[i].targetInfo.targetAvailable || !DisplayIsZako(&Paths[i])) continue;
		*Target = Paths[i];
		Result = ERROR_SUCCESS;
		if (Paths[i].flags & DISPLAYCONFIG_PATH_ACTIVE) break;
	}
	free(Paths);
	return(Result);
}

static BOOL HdrActive(const DISPLAYCONFIG_PATH_INFO* Path, BOOL Enable)
{
	DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO Info = { 0 };
	Info.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO;
	Info.header.size = sizeof(Info);
	Info.header.adapterId = Path->targetInfo.adapterId;
	Info.header.id = Path->targetInfo.id;
	for (int i = 0; i < 12; i++)
	{
#if defined(NTDDI_WIN11_GA) && NTDDI_VERSION >= NTDDI_WIN11_GA
		// Wide colour gamut alone also sets the legacy advanced colour flag.
		DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 Color = { 0 };
		Color.header = Info.header;
		Color.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2;
		Color.header.size = sizeof(Color);
		if (DisplayConfigGetDeviceInfo(&Color.header) == ERROR_SUCCESS)
		{
			if ((Color.activeColorMode == DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR) == Enable) return(TRUE);
			if (Color.highDynamicRangeSupported && i % 4 == 0)
			{
				DISPLAYCONFIG_SET_HDR_STATE Hdr = { 0 };
				Hdr.header = Info.header;
				Hdr.header.type = DISPLAYCONFIG_DEVICE_INFO_SET_HDR_STATE;
				Hdr.header.size = sizeof(Hdr);
				Hdr.enableHdr = Enable ? 1 : 0;
				DisplayConfigSetDeviceInfo(&Hdr.header);
			}
		}
		else
#endif
		if (DisplayConfigGetDeviceInfo(&Info.header) == ERROR_SUCCESS)
		{
			if ((BOOL)Info.advancedColorEnabled == Enable) return(TRUE);
			if (Info.advancedColorSupported && i % 4 == 0)
			{
				DISPLAYCONFIG_SET_ADVANCED_COLOR_STATE State = { 0 };
				State.header = Info.header;
				State.header.type = DISPLAYCONFIG_DEVICE_INFO_SET_ADVANCED_COLOR_STATE;
				State.header.size = sizeof(State);
				State.enableAdvancedColor = Enable ? 1 : 0;
				DisplayConfigSetDeviceInfo(&State.header);
			}
		}
		Sleep(150);
	}
	return(FALSE);
}

// A GDI mode change can silently restore a physical output when the new
// adapter settles. Supply both the sole path and the mode in one CCD request.
static LONG ApplyTabletMode(const TV_CONFIG* Tv)
{
	DISPLAYCONFIG_PATH_INFO Path;
	LONG Result = FindZako(&Path);
	if (Result != ERROR_SUCCESS) return(Result);
	DISPLAYCONFIG_MODE_INFO Source = { 0 };
	Source.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
	Source.adapterId = Path.sourceInfo.adapterId;
	Source.id = Path.sourceInfo.id;
	Source.sourceMode.width = Tv->StreamWidth;
	Source.sourceMode.height = Tv->StreamHeight;
	Source.sourceMode.pixelFormat = DISPLAYCONFIG_PIXELFORMAT_32BPP;
	Path.flags = DISPLAYCONFIG_PATH_ACTIVE;
	Path.sourceInfo.modeInfoIdx = 0;
	Path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
	Path.targetInfo.rotation = DISPLAYCONFIG_ROTATION_IDENTITY;
	Path.targetInfo.scaling = DISPLAYCONFIG_SCALING_IDENTITY;
	Path.targetInfo.refreshRate.Numerator = Tv->StreamHz;
	Path.targetInfo.refreshRate.Denominator = 1;
	Path.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
	return(SetDisplayConfig(1, &Path, 1, &Source, SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG));
}

// A game leaving exclusive fullscreen can reset the desktop to the CCD
// database. Check that separately from the live mode, without touching HDR.
typedef struct
{
	DISPLAYCONFIG_PATH_INFO Path;
	DISPLAYCONFIG_MODE_INFO Modes[4];
	UINT32 ModeCount;
} TABLET_MODE;

static BOOL ReadTabletMode(const TV_CONFIG* Tv, UINT32 Flags, TABLET_MODE* Mode)
{
	UINT32 Count = 1;
	DISPLAYCONFIG_TOPOLOGY_ID Topology;
	Mode->ModeCount = _countof(Mode->Modes);
	if (QueryDisplayConfig(Flags, &Count, &Mode->Path, &Mode->ModeCount, Mode->Modes,
		Flags == QDC_DATABASE_CURRENT ? &Topology : NULL) != ERROR_SUCCESS ||
		Count != 1 || !DisplayIsZako(&Mode->Path) ||
		Mode->Path.sourceInfo.modeInfoIdx >= Mode->ModeCount) return(FALSE);
	const DISPLAYCONFIG_MODE_INFO* Source = &Mode->Modes[Mode->Path.sourceInfo.modeInfoIdx];
	DISPLAYCONFIG_RATIONAL Rate = Mode->Path.targetInfo.refreshRate;
	return(Source->infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE &&
		Source->sourceMode.width == Tv->StreamWidth && Source->sourceMode.height == Tv->StreamHeight &&
		Rate.Denominator && (Rate.Numerator + Rate.Denominator / 2) / Rate.Denominator == Tv->StreamHz);
}

static BOOL TabletActive(const TV_CONFIG* Tv)
{
	TABLET_MODE Active;
	return(ReadTabletMode(Tv, QDC_ONLY_ACTIVE_PATHS, &Active) && HdrActive(&Active.Path, Tv->StreamHdr != 0));
}

static BOOL TabletSaved(const TV_CONFIG* Tv, const TABLET_MODE* Active)
{
	TABLET_MODE Saved;
	return(ReadTabletMode(Tv, QDC_DATABASE_CURRENT, &Saved) && DisplaySameTarget(&Active->Path, &Saved.Path));
}

// Persist only the verified, stream-created panel. Its removal selects
// the physical configuration again. Never save an intermediate hot-plug
// layout, or change the database for a pre-existing virtual monitor.
static void RememberTablet(const TV_CONFIG* Tv, BOOL Owned)
{
	TABLET_MODE Active;
	if (!Owned || DisplayFakeMode() >= 0 || !ReadTabletMode(Tv, QDC_ONLY_ACTIVE_PATHS, &Active) ||
		TabletSaved(Tv, &Active) || FileExists(SLEEP_FILE)) return;

	LONG Result = SetDisplayConfig(1, &Active.Path, Active.ModeCount, Active.Modes,
		SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_SAVE_TO_DATABASE);
	if (Result == ERROR_SUCCESS)
	{
		for (int i = 0; i < 5; i++)
		{
			if (TabletSaved(Tv, &Active))
			{
				TvLog(L"Stream: saved Zako only, %lux%lu at %lu Hz.", Tv->StreamWidth, Tv->StreamHeight, Tv->StreamHz);
				return;
			}
			if (FileExists(SLEEP_FILE)) return;
			Sleep(100);
		}
	}
	TvLog(L"Stream: Zako database mode not confirmed (apply result %ld). Using the live mode.", Result);
}

static LONG UseTablet(const TV_CONFIG* Tv, BOOL Create, BOOL Owned)
{
	if (DisplayFakeMode() >= 0)
	{
		TvLog(L"Test mode: virtual only, %lux%lu at %lu Hz, HDR %s.", Tv->StreamWidth,
			Tv->StreamHeight, Tv->StreamHz, Tv->StreamHdr ? L"on" : L"off");
		return(ERROR_SUCCESS);
	}
	// A stable EDID identity keeps Windows scaling and colour preferences local to this screen.
	const wchar_t* Panel = Tv->StreamWidth == 3040 && Tv->StreamHeight == 1904 ?
		L"CREATEMONITOR {474B0D21-071B-4AE8-909A-27A54CBCD52A}:[800,0.01,600][18.95,11.85]" :
		L"CREATEMONITOR {A4701086-2910-498C-BC3C-FA61A0987C60}:[900,0.01,500][18.95,11.85]";
	if (Create && !ZakoCommand(Panel))
		return(ERROR_DEVICE_NOT_CONNECTED);

	LONG Result = ERROR_NOT_FOUND;
	int Stable = 0;
	ULONGLONG Deadline = GetTickCount64() + 8000;
	do
	{
		Sleep(200);
		if (FileExists(SLEEP_FILE)) return(ERROR_CANCELLED);
		if (!TabletActive(Tv))
		{
			Stable = 0;
			Result = ApplyTabletMode(Tv);
		}
		else if (++Stable >= 5)
		{
			RememberTablet(Tv, Owned);
			if (FileExists(SLEEP_FILE)) return(ERROR_CANCELLED);
			if (!TabletActive(Tv))
			{
				Stable = 0;
				continue;
			}
			TvLog(L"Zako only: %lux%lu at %lu Hz, HDR %s.", Tv->StreamWidth,
				Tv->StreamHeight, Tv->StreamHz, Tv->StreamHdr ? L"on" : L"off");
			return(ERROR_SUCCESS);
		}
	} while (GetTickCount64() < Deadline);
	return(Result == ERROR_SUCCESS ? ERROR_BAD_CONFIGURATION : Result);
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
	if (DisplayFakeMode() >= 0 && Tv->StreamVirtual && StreamPending()) Target = DISPLAY_TARGET_VIRTUAL;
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

static BOOL Capture(const TV_CONFIG* Tv, SCREENS* Original)
{
	Original->Fake = DisplayFakeMode() >= 0;
	Original->Xbox = XboxModeQuery();
	Original->PowerOnly = !Tv->StreamVirtual;
	if (Original->PowerOnly)
	{
		// No topology or shell change. Only remember that this TV needs
		// powering on again when the client disconnects normally.
		Original->TvOnly = TRUE;
		return(SaveScreens(Original, FALSE));
	}
	if (Original->Fake) Original->TvOnly = DisplayTvIsOnly(Tv);
	else
	{
		HWND Window = SteamBigPictureWindow();
		Original->BigPicture = !Window ? BP_CLOSED : IsIconic(Window) ? BP_MINIMIZED : BP_OPEN;
		Original->Count = _countof(Original->Paths);
		Original->ModeCount = _countof(Original->Modes);
		if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &Original->Count, Original->Paths,
			&Original->ModeCount, Original->Modes, NULL) != ERROR_SUCCESS || !Original->Count) return(FALSE);
		int Target = DisplayClassifyPaths(Tv, Original->Paths, Original->Count);
		if (Target == DISPLAY_TARGET_UNKNOWN) return(FALSE);
		Original->TvOnly = Target == DISPLAY_TARGET_TV;
		DISPLAYCONFIG_PATH_INFO Path;
		LONG Found = FindZako(&Path);
		if (Found != ERROR_SUCCESS && Found != ERROR_NOT_FOUND) return(FALSE);
		Original->Created = Found == ERROR_NOT_FOUND;
	}
	return(SaveScreens(Original, FALSE));
}

static BOOL SleepRequested(void)
{
	return(FileExists(SLEEP_FILE));
}

// Confirm the active Windows paths after the driver finishes unplugging.
// If Windows renumbered a device, only claim a physical fallback, not an exact match.
static BOOL LayoutMatches(const TV_CONFIG* Tv, const SCREENS* Original, BOOL Fallback)
{
	if (Fallback)
		return(DisplayCurrentTarget(Tv) == (Original->TvOnly ? DISPLAY_TARGET_TV : DISPLAY_TARGET_MONITOR));
	DISPLAYCONFIG_PATH_INFO Paths[16];
	DISPLAYCONFIG_MODE_INFO Modes[48];
	UINT32 Count = _countof(Paths), ModeCount = _countof(Modes);
	if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &Count, Paths, &ModeCount, Modes, NULL) != ERROR_SUCCESS ||
		Count != Original->Count) return(FALSE);
	for (UINT32 i = 0; i < Count; i++)
	{
		const DISPLAYCONFIG_PATH_INFO* Saved = &Original->Paths[i];
		UINT32 j = 0;
		while (j < Count && !DisplaySameTarget(Saved, &Paths[j])) j++;
		if (j == Count || Saved->sourceInfo.modeInfoIdx >= Original->ModeCount ||
			Paths[j].sourceInfo.modeInfoIdx >= ModeCount) return(FALSE);
		const DISPLAYCONFIG_RATIONAL A = Saved->targetInfo.refreshRate;
		const DISPLAYCONFIG_RATIONAL B = Paths[j].targetInfo.refreshRate;
		if (A.Denominator && B.Denominator && A.Numerator && B.Numerator &&
			(A.Numerator + A.Denominator / 2) / A.Denominator != (B.Numerator + B.Denominator / 2) / B.Denominator)
			return(FALSE);
		const DISPLAYCONFIG_SOURCE_MODE* Before = &Original->Modes[Saved->sourceInfo.modeInfoIdx].sourceMode;
		const DISPLAYCONFIG_SOURCE_MODE* Now = &Modes[Paths[j].sourceInfo.modeInfoIdx].sourceMode;
		if (Before->width != Now->width || Before->height != Now->height ||
			Before->position.x != Now->position.x || Before->position.y != Now->position.y) return(FALSE);
	}
	return(TRUE);
}

static BOOL LayoutSettled(const TV_CONFIG* Tv, const SCREENS* Original, BOOL Fallback)
{
	int Stable = 0;
	for (int i = 0; i < 8; i++)
	{
		Stable = LayoutMatches(Tv, Original, Fallback) ? Stable + 1 : 0;
		if (Stable == 2) return(TRUE);
		Sleep(150);
	}
	return(FALSE);
}

typedef enum { RESTORE_SILENT, RESTORE_UNDO, RESTORE_IDLE, RESTORE_ROLLBACK } RESTORE_REASON;

// Only use the destination after the saved layout (or its physical
// fallback) was verified. A failed launch still rolls back the snapshot.
static BOOL RestoreXbox(const SCREENS* Original, RESTORE_REASON Reason)
{
	return Reason == RESTORE_ROLLBACK ? Original->Xbox : Original->TvOnly;
}

static void SyncRestoredSteam(BOOL Xbox)
{
	HWND Tray = FindWindowW(L"CouchSwitch_WndClass", L"CouchSwitch_Systray_Window");
	DWORD_PTR Accepted = 0;
	if (Tray && SendMessageTimeoutW(Tray, WM_STEAM_RESTORED, Xbox, 0,
		SMTO_ABORTIFHUNG | SMTO_BLOCK, 450, &Accepted) && Accepted) return;
	// Standalone hooks have no resident worker to retry the request.
	HWND Window = SteamBigPictureWindow();
	if (Xbox && Window) SteamFitBigPicture(Window);
	else if (Xbox || Window)
		ShellExecuteW(NULL, L"open", Xbox ? L"steam://open/bigpicture" : L"steam://close/bigpicture", NULL, NULL, SW_SHOWNORMAL);
}

static BOOL SleepOrReconnected(void)
{
	return(SleepRequested() || TvStreamHostState(NULL) == TV_STREAM_HOST_CLIENT);
}

// Caller holds the stream mutex. A late Undo after a sleep/idle restore is a no-op.
static BOOL Restore(const TV_CONFIG* Tv, RESTORE_REASON Reason)
{
	SCREENS Original;
	if (!StreamPending()) return(TRUE);
	if (!LoadScreens(&Original))
	{
		TvLog(L"Cannot read saved stream display layout.");
		return(FALSE);
	}
	BOOL NormalEnd = Reason == RESTORE_UNDO || Reason == RESTORE_IDLE;
	BOOL Wake = NormalEnd && Original.TvOnly && TvIsConfigured(Tv) && !SleepRequested();
	BOOL (*CancelWake)(void) = Reason == RESTORE_IDLE ? SleepOrReconnected : SleepRequested;
	BOOL On = FALSE;
	if (Wake)
	{
		// A disconnect can precede both suspend and an immediate reconnect.
		Sleep(750);
		if (Reason == RESTORE_IDLE && !SleepRequested() && TvStreamHostState(NULL) == TV_STREAM_HOST_CLIENT)
		{
			TvLog(L"Stream: client returned before TV wake; keeping virtual session.");
			return(TRUE);
		}
		On = TvWakeUnless(Tv, 15000, L"stream ended", CancelWake);
		if (On && !Original.Fake && !Original.PowerOnly)
		{
			// Some TVs expose the HDMI path only while that input is selected.
			if (!DisplayTargetConnected(Tv, TRUE) && !CancelWake()) TvSetInput(Tv);
			ULONGLONG Deadline = GetTickCount64() + 5000;
			while (!CancelWake() && GetTickCount64() < Deadline && !DisplayTargetConnected(Tv, TRUE))
				Sleep(250);
		}
	}
	// A normal disconnect can race the suspend callback during the TV
	// grace period. Let the resident process restore after wake instead.
	if (NormalEnd && SleepRequested()) return(TRUE);
	BOOL Fallback = FALSE;
	if (Original.Fake)
	{
		TvLog(L"Test mode: restore original %s, Xbox Mode %s.", Original.TvOnly ? L"TV" : L"monitor",
			Original.Xbox ? L"on" : L"off");
	}
	else if (!Original.PowerOnly)
	{
		WindowLayoutBefore();
		// Restore transiently. Saving physical paths while Zako is still
		// attached would overwrite the virtual-only configuration.
		LONG Result = SetDisplayConfig(Original.Count, Original.Paths, Original.ModeCount, Original.Modes,
			SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_APPLY);
		if (Original.Created)
		{
			DISPLAYCONFIG_PATH_INFO Path;
			if (FindZako(&Path) == ERROR_SUCCESS)
			{
				ZakoCommand(L"DESTROYMONITOR");
				Sleep(500);
			}
		}
		// Hot-unplug and resume can renumber adapters. Try the saved paths again,
		// then use the corresponding physical group if the old path IDs expired.
		if (Result != ERROR_SUCCESS || Original.Created)
		{
			Result = SetDisplayConfig(Original.Count, Original.Paths, Original.ModeCount, Original.Modes,
				SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_APPLY | SDC_ALLOW_CHANGES);
		}
		if (Result != ERROR_SUCCESS || !LayoutSettled(Tv, &Original, FALSE))
		{
			TvLog(L"Stream: saved layout could not be verified (apply result %ld), trying physical outputs.", Result);
			Result = DisplaySwitch(Tv, Original.TvOnly, FALSE);
			if (Result != ERROR_SUCCESS || !LayoutSettled(Tv, &Original, TRUE))
			{
				WindowLayoutAfter(FALSE);
				TvLog(L"Stream: physical output unconfirmed (apply result %ld). Keeping saved layout for retry.", Result);
				// The watcher may retry the Windows layout, never repeatedly wake the TV.
				TvStreamClear();
				return(FALSE);
			}
			Fallback = TRUE;
		}
	}
	// The TV can only verify a live HDMI signal after Windows has enabled its output.
	BOOL TvReady = !Wake || (On && TvSelectPcUnless(Tv, L"stream ended", CancelWake));
	BOOL Sleeping = SleepRequested();
	BOOL Follow = !Original.PowerOnly && !Original.Fake && Reason != RESTORE_ROLLBACK;
	BOOL Xbox = RestoreXbox(&Original, Reason);
	if (!Original.PowerOnly && !Original.Fake)
	{
		if (XboxModeQuery() != Xbox) XboxModeSet(Xbox, 5000);
		if (!Follow && Original.BigPicture != BP_OPEN)
		{
			HWND Window = SteamBigPictureWindow();
			if (Window && Original.BigPicture == BP_MINIMIZED) ShowWindowAsync(Window, SW_MINIMIZE);
			else if (Window) ShellExecuteW(NULL, L"open", L"steam://close/bigpicture", NULL, NULL, SW_SHOWNORMAL);
		}
	}
	// Sunshine may not run Undo until the client next opens its app list.
	// Desktop cannot resume without Do, so stop polling immediately.
	if (DesktopOwnsWatch())
	{
		Remove(WATCH_FILE);
		TvLog(L"Stream: Desktop released the reconnect watcher.");
	}
	TvStreamClear();
	Remove(STATE_FILE);
	Remove(SLEEP_FILE);
	if (Follow)
	{
		TvLog(L"Stream: verified %s after %s. Xbox Mode %s, syncing Steam.",
			Original.TvOnly ? L"TV" : L"monitor", Sleeping ? L"wake" : L"disconnect",
			XboxModeQuery() ? L"on" : L"off");
		SyncRestoredSteam(Xbox);
	}
	if (!Original.PowerOnly)
	{
		WindowLayoutAfter(!Original.TvOnly && Original.Count == 1);
		FrameGenFollowScreen(Tv);
	}
	if (!TvReady && !Sleeping)
	{
		TvLog(L"Stream: Windows output restored, but TV power or HDMI %lu could not be confirmed.", Tv->HdmiPort);
		return(FALSE);
	}
	if (Fallback)
		TvLog(L"Stream: using fallback %s; original layout could not be confirmed.", Original.TvOnly ? L"TV output" : L"desktop");
	else
		TvLog(L"Stream: restored original %s%s.", Original.TvOnly ? L"TV output" : L"desktop",
			Sleeping ? L" after sleep, no TV wake from the stream hook" : L"");
	return(TRUE);
}

// A network probe may finish after Undo has already powered the TV back on.
// Serialize the final check and power change with Begin and Restore.
void StreamRecheck(const TV_CONFIG* Tv, ULONGLONG Started)
{
	// A quick disconnect followed by a new launch must invalidate the
	// previous delayed check, even while its network query is in flight.
	if (!Started) return;
	for (int i = 0; i < 10; i++)
	{
		Sleep(1000);
		if (Started != FileTimeStamp(L"stream.active") || SleepRequested()) return;
	}
	if (!TvStreamHookIsSet() || !TvIsShowingPc(Tv)) return;
	HANDLE Lock = LockStream();
	if (!Lock) return;
	if (Started == FileTimeStamp(L"stream.active") && TvStreamHookIsSet() &&
		!SleepRequested() && TvIsShowingPcWithin(Tv, 500) && !SleepRequested())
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

// Big Picture is also available when the Windows Xbox Mode shortcut fails.
static void OpenBigPicture(void)
{
	if (DisplayFakeMode() >= 0)
	{
		TvLog(L"Test mode: would open Steam Big Picture.");
		return;
	}
	if ((INT_PTR)ShellExecuteW(NULL, L"open", L"steam://open/bigpicture", NULL, NULL, SW_SHOWNORMAL) <= 32)
	{
		TvLog(L"Stream: Steam Big Picture launch failed.");
		return;
	}
	for (int i = 0; i < 20 && !FileExists(SLEEP_FILE); i++)
	{
		Sleep(150);
		HWND Window = SteamBigPictureWindow();
		if (!Window) continue;
		if (IsIconic(Window)) ShowWindowAsync(Window, SW_RESTORE);
		if (Window == GetForegroundWindow() || SetForegroundWindow(Window)) return;
	}
	TvLog(L"Stream: Steam Big Picture not in front yet.");
}

// Sunshine runs the application command after its prep commands. On a
// resume without Do it does not relaunch the app, so we open Steam ourselves.
static BOOL HostLaunchesBigPicture(void)
{
	wchar_t App[128];
	DWORD Length = GetEnvironmentVariableW(L"SUNSHINE_APP_NAME", App, _countof(App));
	return(Length && Length < _countof(App) && _wcsicmp(App, L"Steam Big Picture") == 0);
}

// Record the negotiated request separately from the Windows mode. This
// helps diagnose a client still set to 60 FPS or SDR after switching tablets.
static void DescribeClientMode(const TV_CONFIG* Tv)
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
	BOOL Match = Width == Tv->StreamWidth && Height == Tv->StreamHeight && Fps == Tv->StreamHz &&
		HdrOn == (Tv->StreamHdr != 0);
	TvLog(L"Stream: client requested %lux%lu at %lu FPS, HDR %s%s.", Width, Height, Fps,
		HdrOn ? L"on" : L"off", Match ? L"" : L" (differs from virtual display settings)");
}

// If Do arrives immediately after a network wake and the same virtual
// output is still active, retain the original physical snapshot. Replacing
// it atomically gives the new connection a fresh handshake timer.
static BOOL ContinueAfterWake(const TV_CONFIG* Tv, SCREENS* Original)
{
	if (!SleepRequested() || !Tv->StreamVirtual || !LoadScreens(Original) || Original->PowerOnly ||
		(!Original->Fake && !TabletActive(Tv))) return(FALSE);
	if (!SaveScreens(Original, TRUE)) return(FALSE);
	Remove(SLEEP_FILE);
	TvLog(L"Stream: reusing active virtual display after wake.");
	return(TRUE);
}

static int Begin(const TV_CONFIG* Tv, BOOL Resume)
{
	SCREENS Original = { 0 };
	BOOL Reuse = StreamPending() && ContinueAfterWake(Tv, &Original);
	if (!Reuse && StreamPending())
	{
		if (!SleepRequested() && TvStreamHookIsSet() && FileExists(WATCH_FILE) &&
			(!Tv->StreamVirtual || DisplayFakeMode() >= 0 || TabletActive(Tv))) return(0);
		// A failed restore or interrupted start must not count as a successful Do.
		if (!Restore(Tv, RESTORE_SILENT)) return(1);
		ZeroMemory(&Original, sizeof(Original));
	}
	TvStreamSet();
	if (!Tv->StreamVirtual && !TvAutomationAllowed(Tv) &&
		!(TvIsConfigured(Tv) && TvXboxModeOrUnrestricted(Tv) && TvIsShowingPc(Tv)))
		return(0);

	if (Tv->StreamVirtual || DisplayTvIsOnly(Tv))
	{
		if (!Reuse && !Capture(Tv, &Original))
		{
			TvLog(L"Stream: could not save display layout. Leaving screens alone.");
			TvStreamClear();
			return(1);
		}
		if (!Mark(WATCH_FILE)) TvLog(L"Stream: cannot watch for reconnects.");
		NotifyWatcher();
	}
	if (Tv->StreamVirtual)
	{
		if (!Resume) DescribeClientMode(Tv);
		if (!Reuse) WindowLayoutBefore();
		LONG Result = UseTablet(Tv, !Reuse && Original.Created, Original.Created);
		if (Result != ERROR_SUCCESS || FileExists(SLEEP_FILE))
		{
			TvLog(L"Stream: virtual display setup failed (%ld), restoring.", Result);
			Remove(WATCH_FILE);
			Restore(Tv, RESTORE_ROLLBACK);
			return(1);
		}
		// Capture saved the shell state before switching displays. Wait for
		// Zako to settle before asking Windows to enter Xbox Mode once.
		if (!XboxModeSet(TRUE, 5000))
			TvLog(L"Stream: Xbox Mode not confirmed. Continuing with Steam Big Picture.");
		if (SleepRequested()) return(0);
		if (Resume || !HostLaunchesBigPicture()) OpenBigPicture();
		else TvLog(L"Stream: Sunshine will launch Steam Big Picture.");
		if (FileExists(SLEEP_FILE)) return(0);
		if (!Original.Fake)
		{
			Sleep(600);
			if (!TabletActive(Tv) && UseTablet(Tv, FALSE, Original.Created) != ERROR_SUCCESS)
			{
				TvLog(L"Stream: lost the virtual screen after opening Big Picture.");
				Remove(WATCH_FILE);
				Restore(Tv, RESTORE_ROLLBACK);
				return(1);
			}
			// An already-open Big Picture can retain the TV's larger rectangle.
			if (!SleepRequested()) SteamFitBigPicture(SteamBigPictureWindow());
		}
		if (!Reuse) WindowLayoutAfter(FALSE);
		FrameGenFollowScreen(Tv);
	}
	if (TvIsShowingPcWithin(Tv, 500)) TvTurnOff(Tv, 3000, L"stream started");
	if (TvIsConfigured(Tv)) CheckTvLater();
	return(0);
}

int StreamStart(const TV_CONFIG* Tv)
{
	HANDLE Lock = LockStream();
	if (!Lock) return(1);
	int Result = Begin(Tv, FALSE);
	UnlockStream(Lock);
	return(Result);
}

// Sunshine's empty Desktop command lives forever. Its /resume path skips
// preparation, so it starts encoding the physical screen before we can
// switch to Zako. The encoder then keeps its initial scaling ratio.
// Make Desktop a real, per-connection app. It owns no games or other
// processes. Exit before the resident watcher restores the physical screen.
// Sunshine handles Undo and runs Do again on the next launch.
int StreamDesktop(void)
{
	const ULONGLONG Session = SnapshotTime();
	ULONGLONG Last = GetTickCount64(), Gone = 0;
	BOOL Seen = FALSE;
	ClaimDesktop(Session);
	TvLog(L"Stream: Desktop waiting for this connection.");
	for (;;)
	{
		if (SleepRequested() || (Session && SnapshotTime() != Session) || !TvStreamHookIsSet())
			break;
		int Host = TvStreamHostState(NULL);
		ULONGLONG Now = GetTickCount64();
		if (Host == TV_STREAM_HOST_CLIENT)
		{
			Seen = TRUE;
			Last = Now;
		}
		if (Host != TV_STREAM_HOST_NONE) Gone = 0;
		else if (!Gone) Gone = Now;
		// Survive a single missed sample. A brief reconnect while Zako
		// is still active can safely keep the current session.
		if ((Gone && Now - Gone >= 1000) || Now - Last >= (Seen ? 900ULL : 45000ULL))
			break;
		Sleep(250);
	}
	TvLog(L"Stream: Desktop finished. Next launch will prepare the display before capture.");
	return(0);
}

int StreamEnd(const TV_CONFIG* Tv)
{
	HANDLE Lock = LockStream();
	if (!Lock) return(1);
	Remove(WATCH_FILE);
	// Sunshine runs Undo synchronously before its capture loop has
	// completely stopped. Never unplug that output under a live capture
	// or leave a blocked Undo suspended across the next launch.
	BOOL Ok = TRUE;
	if (SleepRequested())
		TvLog(L"Stream: sleep Undo deferred to resident recovery after resume.");
	else
		Ok = Restore(Tv, TvStreamHookIsSet() ? RESTORE_UNDO : RESTORE_SILENT);
	TvStreamClear();
	UnlockStream(Lock);
	NotifyWatcher();
	return(Ok ? 0 : 1);
}

// Never wait for another process's mutex, the shell, or the network in a power
// callback. The watcher can finish the work after Windows has thawed the session.
static volatile LONG Suspending;
static volatile LONG64 IgnoreClientUntil;
static volatile LONG64 ResumeTick;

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
	if (!StreamPending()) return(FALSE);
	if (!Mark(SLEEP_FILE)) TvLog(L"Stream: failed to record sleep.");
	// Retain the original TV wake decision independently of when display
	// cleanup finishes and consumes the snapshot.
	if (Tv && FollowOnWake)
	{
		SCREENS Original;
		if (LoadScreens(&Original))
			*FollowOnWake = Original.TvOnly && TvIsConfigured(Tv) &&
				(!Tv->OnlyInXboxTvMode || Original.Xbox);
		else
			TvLog(L"Stream sleep: saved display unavailable, skipping TV wake.");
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
	NotifyWatcher();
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
// No process/port scans are done outside a session.
static DWORD WINAPI WatchThread(void* Parameter)
{
	HANDLE Event = (HANDLE)Parameter;
	BOOL Seen = FALSE;
	ULONGLONG Last = GetTickCount64(), Session = 0, HostGone = 0;
	DWORD RetryDelay = 2000;
	HANDLE Observed = NULL;
	for (;;)
	{
		if (!Suspending && Observed && WaitForSingleObject(Observed, 0) == WAIT_OBJECT_0)
		{
			CheckHostExit(Observed);
			CloseHandle(Observed);
			Observed = NULL;
		}
		ULONGLONG Snapshot = SnapshotTime();
		BOOL Pending = Snapshot != 0;
		if (Session != Snapshot)
		{
			Session = Snapshot;
			if (Pending && !Observed && HostExe[0])
			{
				Observed = TvOpenStreamHost(HostExe);
				if (Observed) TvLog(L"Stream: watching portable Sunshine for abnormal exit.");
			}
			HostGone = 0;
			RetryDelay = 2000;
			Last = GetTickCount64();
			Seen = FALSE;
		}
		if (!Pending && Observed && GetTickCount64() - Last >= 60000)
		{
			CloseHandle(Observed);
			Observed = NULL;
		}
		if (!Pending && !FileExists(WATCH_FILE))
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
		// Give a live host time to negotiate a first connection. If Sunshine
		// itself disappears, confirm that over several polls rather than
		// leaving a blank desk for the entire 45-second handshake timeout.
		if (Host != TV_STREAM_HOST_NONE) HostGone = 0;
		else if (!HostGone) HostGone = Now;
		BOOL Exited = HostGone && Now - HostGone >= 1800;
		BOOL Cleanup = Pending && !FileExists(WATCH_FILE) && !TvStreamHookIsSet();
		BOOL Ended = Pending && (Sleeping || Cleanup || Exited || Now - Last >= (Seen ? 1800ULL : 45000ULL));
		BOOL Resume = !Pending && Client && Now >= (ULONGLONG)InterlockedCompareExchange64(&IgnoreClientUntil, 0, 0);
		if (Ended || Resume)
		{
			HANDLE Lock = LockStream();
			if (Lock)
			{
				TV_CONFIG Tv = CurrentSettings();
				BOOL Retry = FALSE;
				if (Ended && !Suspending && SnapshotTime() == Session &&
					(SleepRequested() == Sleeping) &&
					(Sleeping || Cleanup || TvStreamHostState(NULL) != TV_STREAM_HOST_CLIENT))
				{
					// A failed handshake can leave the TV off even if a client
					// never appeared. A sleep marker always vetoes power-on.
					RESTORE_REASON Reason = !Sleeping && FileExists(WATCH_FILE) && TvStreamHookIsSet() ?
						RESTORE_IDLE : RESTORE_SILENT;
					if (Exited) TvLog(L"Stream: Sunshine stopped, restoring saved output.");
					Retry = !Restore(&Tv, Reason) && StreamPending();
					if (Exited && TvStreamHostState(NULL) == TV_STREAM_HOST_NONE) Remove(WATCH_FILE);
				}
				else if (Resume && !Suspending && !StreamPending() && FileExists(WATCH_FILE) &&
					TvStreamHostState(NULL) == TV_STREAM_HOST_CLIENT)
				{
					if (Begin(&Tv, TRUE) == 0)
					{
						Session = SnapshotTime();
						Seen = Session != 0;
						if (!Seen)
						{
							// The user may have disabled virtual streaming and
							// moved to a monitor while disconnected.
							Remove(WATCH_FILE);
							TvStreamClear();
						}
					}
				}
				if (!Retry) Last = GetTickCount64();
				UnlockStream(Lock);
				if (Retry)
				{
					// A standby TV can be absent until the user turns it on.
					// Back off and wake promptly for a new session or resume.
					WaitForSingleObject(Event, RetryDelay);
					RetryDelay = min(RetryDelay * 2, 30000UL);
					continue;
				}
			}
		}
		WaitForSingleObject(Event, Pending ? 600 : 1500);
	}
}

void StreamWatchStart(void)
{
	ConfigureHostRecovery();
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
