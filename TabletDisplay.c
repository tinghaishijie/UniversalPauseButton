// The tablet hook owns one temporary Zako output. TV-only streams never
// call the driver or change its modes.
#include <Windows.h>
#include <cfgmgr32.h>
#include <winioctl.h>
#pragma comment(lib, "cfgmgr32.lib")
#include "Display.h"
#include "TabletDisplay.h"

#define VDD_PIPE L"\\\\.\\pipe\\ZakoVDDPipe"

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
		// DESTROYMONITOR has no target argument. Multiple distinct panels
		// cannot be managed safely, even if one of them is ours.
		if (Result == ERROR_SUCCESS)
		{
			if (!DisplaySameTarget(Target, &Paths[i])) { Result = ERROR_BUSY; break; }
			if (Target->flags & DISPLAYCONFIG_PATH_ACTIVE) continue;
		}
		*Target = Paths[i];
		Result = ERROR_SUCCESS;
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
	Source.sourceMode.width = Tv->TabletWidth;
	Source.sourceMode.height = Tv->TabletHeight;
	Source.sourceMode.pixelFormat = DISPLAYCONFIG_PIXELFORMAT_32BPP;
	Path.flags = DISPLAYCONFIG_PATH_ACTIVE;
	Path.sourceInfo.modeInfoIdx = 0;
	Path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
	Path.targetInfo.rotation = DISPLAYCONFIG_ROTATION_IDENTITY;
	Path.targetInfo.scaling = DISPLAYCONFIG_SCALING_IDENTITY;
	Path.targetInfo.refreshRate.Numerator = Tv->TabletHz;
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
		Source->sourceMode.width == Tv->TabletWidth && Source->sourceMode.height == Tv->TabletHeight &&
		Rate.Denominator && (Rate.Numerator + Rate.Denominator / 2) / Rate.Denominator == Tv->TabletHz);
}

BOOL TabletActive(const TV_CONFIG* Tv)
{
	TABLET_MODE Active;
	return(DisplayFakeMode() >= 0 || (ReadTabletMode(Tv, QDC_ONLY_ACTIVE_PATHS, &Active) && HdrActive(&Active.Path, Tv->TabletHdr != 0)));
}

static BOOL TabletSaved(const TV_CONFIG* Tv, const TABLET_MODE* Active)
{
	TABLET_MODE Saved;
	return(ReadTabletMode(Tv, QDC_DATABASE_CURRENT, &Saved) && DisplaySameTarget(&Active->Path, &Saved.Path));
}

// Persist only the verified, stream-created panel. Its removal selects
// the physical configuration again. Never save an intermediate hot-plug
// layout, or change the database for a pre-existing virtual monitor.
static void RememberTablet(const TV_CONFIG* Tv)
{
	TABLET_MODE Active;
	if (DisplayFakeMode() >= 0 || !ReadTabletMode(Tv, QDC_ONLY_ACTIVE_PATHS, &Active) ||
		TabletSaved(Tv, &Active) || StreamSleepRequested()) return;

	LONG Result = SetDisplayConfig(1, &Active.Path, Active.ModeCount, Active.Modes,
		SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_SAVE_TO_DATABASE);
	if (Result == ERROR_SUCCESS)
	{
		for (int i = 0; i < 5; i++)
		{
			if (TabletSaved(Tv, &Active))
			{
				TvLog(L"Stream: saved Zako only, %lux%lu at %lu Hz.", Tv->TabletWidth, Tv->TabletHeight, Tv->TabletHz);
				return;
			}
			if (StreamSleepRequested()) return;
			Sleep(100);
		}
	}
	TvLog(L"Stream: Zako database mode not confirmed (apply result %ld). Using the live mode.", Result);
}

LONG TabletConnect(const TV_CONFIG* Tv, BOOL Create, BOOL* Created)
{
	*Created = FALSE;
	if (DisplayFakeMode() >= 0)
	{
		*Created = Create;
		TvLog(L"Test mode: virtual only, %lux%lu at %lu Hz, HDR %s.", Tv->TabletWidth,
			Tv->TabletHeight, Tv->TabletHz, Tv->TabletHdr ? L"on" : L"off");
		return(ERROR_SUCCESS);
	}
	// A stable EDID identity keeps Windows scaling and colour preferences local to this screen.
	const wchar_t* Panel = Tv->TabletWidth == 3040 && Tv->TabletHeight == 1904 ?
		L"CREATEMONITOR {474B0D21-071B-4AE8-909A-27A54CBCD52A}:[800,0.01,600][18.95,11.85]" :
		L"CREATEMONITOR {A4701086-2910-498C-BC3C-FA61A0987C60}:[900,0.01,500][18.95,11.85]";
	if (Create)
	{
		// Recheck after the session file and window layout have been saved.
		if (TabletAvailability() != ERROR_NOT_FOUND) return ERROR_BUSY;
		if (!ZakoCommand(Panel)) return ERROR_DEVICE_NOT_CONNECTED;
		*Created = TRUE;
	}

	LONG Result = ERROR_NOT_FOUND;
	int Stable = 0;
	ULONGLONG Deadline = GetTickCount64() + 8000;
	do
	{
		Sleep(200);
		if (StreamSleepRequested()) return(ERROR_CANCELLED);
		if (!TabletActive(Tv))
		{
			Stable = 0;
			Result = ApplyTabletMode(Tv);
		}
		else if (++Stable >= 5)
		{
			RememberTablet(Tv);
			if (StreamSleepRequested()) return(ERROR_CANCELLED);
			if (!TabletActive(Tv))
			{
				Stable = 0;
				continue;
			}
			TvLog(L"Zako only: %lux%lu at %lu Hz, HDR %s.", Tv->TabletWidth,
				Tv->TabletHeight, Tv->TabletHz, Tv->TabletHdr ? L"on" : L"off");
			return(ERROR_SUCCESS);
		}
	} while (GetTickCount64() < Deadline);
	return(Result == ERROR_SUCCESS ? ERROR_BAD_CONFIGURATION : Result);
}

LONG TabletAvailability(void)
{
	if (DisplayFakeMode() >= 0) return ERROR_NOT_FOUND;
	DISPLAYCONFIG_PATH_INFO Path;
	return FindZako(&Path);
}

static BOOL ReadIdentity(const DISPLAYCONFIG_PATH_INFO* Path, TABLET_ID* Id)
{
	DISPLAYCONFIG_TARGET_DEVICE_NAME Name = {0};
	Name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
	Name.header.size = sizeof(Name);
	Name.header.adapterId = Path->targetInfo.adapterId;
	Name.header.id = Path->targetInfo.id;
	if (DisplayConfigGetDeviceInfo(&Name.header) != ERROR_SUCCESS || !Name.monitorDevicePath[0]) return FALSE;
	Id->Adapter = Name.header.adapterId;
	Id->Target = Name.header.id;
	return wcscpy_s(Id->Device, _countof(Id->Device), Name.monitorDevicePath) == 0;
}

BOOL TabletIdentity(TABLET_ID* Id)
{
	DISPLAYCONFIG_PATH_INFO Path;
	return FindZako(&Path) == ERROR_SUCCESS && ReadIdentity(&Path, Id);
}

static BOOL SamePanel(const TABLET_ID* A, const TABLET_ID* B)
{
	return A && B && A->Device[0] && A->Adapter.LowPart == B->Adapter.LowPart &&
		A->Adapter.HighPart == B->Adapter.HighPart && A->Target == B->Target &&
		!_wcsnicmp(A->Device, B->Device, _countof(A->Device));
}

// Only after returning to a physical TV, re-identify the sole panel.
// Never destroy an active panel. A delayed detach gets retried by the watcher.
BOOL TabletRelease(const TABLET_ID* Owned)
{
	if (DisplayFakeMode() >= 0) return TRUE;
	DISPLAYCONFIG_PATH_INFO Path;
	LONG Found = FindZako(&Path);
	if (Found == ERROR_NOT_FOUND) return TRUE;
	TABLET_ID Current = {0};
	if (!Owned || Found == ERROR_BUSY || (Found == ERROR_SUCCESS &&
		(!ReadIdentity(&Path, &Current) || !SamePanel(Owned, &Current))))
	{
		TvLog(L"Stream: panel ownership unverified. Leaving the virtual device attached.");
		return TRUE;
	}
	if (Found != ERROR_SUCCESS || (Path.flags & DISPLAYCONFIG_PATH_ACTIVE)) return FALSE;
	if (!ZakoCommand(L"DESTROYMONITOR")) return FALSE;
	for (int i = 0; i < 20; i++)
	{
		Sleep(100);
		if (FindZako(&Path) == ERROR_NOT_FOUND) return TRUE;
	}
	return FALSE;
}
