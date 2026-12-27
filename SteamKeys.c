// SteamKeys.c
// CouchSwitch - the controller's View ("Select") button opens Steam's menus.
//
// In Xbox Mode the Xbox button belongs to Windows: it opens Game Bar. Steam's Big
// Picture wants the same button for its own two menus, and the two fight. So the Xbox
// button is left to Windows and Steam's menus move to the View button, using the
// keyboard shortcuts Big Picture already has:
//
//     Ctrl+1  Steam menu (left)        Ctrl+2  Quick Access Menu (right)
//
//     Big Picture's own screens in front:   short press -> Ctrl+1, long press -> Ctrl+2
// Games, Game Bar and other windows receive Select normally. The listener waits
// for foreground changes without polling or subscribing to Raw Input there.
// The button is read from a background thread, in two ways at once: by polling XInput,
// and from the controller's Raw Input reports. XInput alone is not enough: in Xbox Mode
// Windows hands a background program a controller with every button released (see "Raw
// Input" below).

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <Windows.h>
#include <Xinput.h>
#include <shellapi.h>
#include <TlHelp32.h>
#pragma warning(push)
#pragma warning(disable: 4191)   // A function pointer cast inside hidpi.h.
#include <hidsdi.h>
#include <hidpi.h>
#pragma warning(pop)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "SteamKeys.h"
#include "Tv.h"
#include "Display.h"
#include "Stream.h"

#pragma comment(lib, "hid.lib")

#define LONG_PRESS_MS      500    // Held at least this long: a long press.
#define MIN_PRESS_MS        20    // Shorter than this is contact bounce, not a press.
#define POLL_MS             10
#define REPROBE_MS        2000    // How often to look again at an empty controller slot.

typedef DWORD(WINAPI* XINPUT_GET_STATE)(DWORD UserIndex, XINPUT_STATE* State);

typedef enum _FOREGROUND_KIND
{
	FOREGROUND_NONE,          // No window in front.
	FOREGROUND_BIG_PICTURE,   // Steam's Big Picture screens themselves.
	FOREGROUND_IGNORED,       // Game Bar or this app: never send keys there.
	FOREGROUND_OTHER          // Anything else, typically a game.
} FOREGROUND_KIND;

static volatile LONG gEnabled = 0;
static volatile LONG gSelectWatching = FALSE;   // Published by the Select worker only.
static HANDLE gSelectChanged;    // Auto-reset. Created once on the main thread.
static volatile LONG PictureSleeping;
static HWND volatile RecoveryWindow;
#define RECOVERY_BUTTONS (XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_RIGHT_SHOULDER | XINPUT_GAMEPAD_START)
#define RECOVERY_HOLD_MS 5000

typedef struct
{
	DWORD Candidates;
	ULONGLONG Started, Last;
	BOOL Fired;
} RECOVERY_HOLD;

// Each bit is a distinct controller/source, not a button. Never add up
// partial chords across pads, or count time spent asleep or disconnected.
static BOOL HoldForTv(RECOVERY_HOLD* Hold, DWORD Pads, ULONGLONG Now)
{
	if (!Pads)
	{
		ZeroMemory(Hold, sizeof(*Hold));
		return FALSE;
	}
	if (Hold->Fired) return FALSE;
	Hold->Candidates &= Pads;
	if (!Hold->Candidates || Now - Hold->Last > 500)
	{
		Hold->Candidates = Pads;
		Hold->Started = Now;
	}
	Hold->Last = Now;
	if (Now - Hold->Started < RECOVERY_HOLD_MS) return FALSE;
	Hold->Fired = TRUE;
	return TRUE;
}
static XINPUT_GET_STATE gGetState = NULL;

// ---- test hooks ------------------------------------------------------------
// COUCHSWITCH_FAKE_PAD names a file holding the pressed buttons as a hex number (the XInput
// wButtons value); with it set, no real controller is read and keys are only logged.
// COUCHSWITCH_FAKE_FOREGROUND says what is "in front": bigpicture, game or gamebar.

static BOOL FakePadPath(wchar_t* Path, DWORD PathCount)
{
	DWORD Length = GetEnvironmentVariableW(L"COUCHSWITCH_FAKE_PAD", Path, PathCount);
	return(Length > 0 && Length < PathCount);
}

static BOOL ReadFakePad(const wchar_t* Path, WORD* Buttons)
{
	char Text[16] = { 0 };
	DWORD Read = 0;
	HANDLE File = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
		OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	*Buttons = 0;
	if (File == INVALID_HANDLE_VALUE)
	{
		return(TRUE);   // No file yet: a connected controller with nothing pressed.
	}
	if (ReadFile(File, Text, sizeof(Text) - 1, &Read, NULL))
	{
		*Buttons = (WORD)strtoul(Text, NULL, 16);
	}
	CloseHandle(File);
	return(TRUE);
}

// ---- what is in front? -----------------------------------------------------

static BOOL ProcessBaseName(DWORD ProcessId, wchar_t* Name, size_t NameCount)
{
	wchar_t Path[MAX_PATH];
	DWORD Length = _countof(Path);
	Name[0] = L'\0';
	HANDLE Process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, ProcessId);
	if (Process == NULL)
	{
		return(FALSE);
	}
	BOOL Ok = QueryFullProcessImageNameW(Process, 0, Path, &Length);
	CloseHandle(Process);
	if (!Ok)
	{
		return(FALSE);
	}
	const wchar_t* Slash = wcsrchr(Path, L'\\');
	wcscpy_s(Name, NameCount, Slash != NULL ? Slash + 1 : Path);
	return(TRUE);
}

static BOOL IsGameBarName(const wchar_t* Name)
{
	static const wchar_t* Names[] = {
		L"GameBar.exe", L"GameBarFTServer.exe", L"GameBarElevatedFT_Alias.exe",
		L"GameBarPresenceWriter.exe", L"XboxGameBarWidgets.exe",
		L"CouchSwitch.Widget.exe"   // This app's own widget, hosted by Game Bar.
	};
	for (size_t i = 0; i < _countof(Names); i++)
	{
		if (_wcsicmp(Name, Names[i]) == 0)
		{
			return(TRUE);
		}
	}
	return(FALSE);
}

// Big Picture normally fills its screen. Its title is translated (in English "Steam Big
// Picture Mode"), so the title is only a second way to recognise it,
// for when it runs in a window.
static BOOL LooksLikeBigPicture(HWND Window)
{
	wchar_t Class[64] = L"";
	wchar_t Title[128] = L"";
	RECT Rect;
	MONITORINFO Monitor = { sizeof(Monitor) };

	GetClassNameW(Window, Class, _countof(Class));
	if (wcscmp(Class, L"SDL_app") != 0 || !IsWindowVisible(Window))
	{
		return(FALSE);
	}
	if (GetWindowRect(Window, &Rect) &&
		GetMonitorInfoW(MonitorFromWindow(Window, MONITOR_DEFAULTTONEAREST), &Monitor) &&
		EqualRect(&Rect, &Monitor.rcMonitor))
	{
		return(TRUE);
	}
	GetWindowTextW(Window, Title, _countof(Title));
	return(wcsstr(Title, L"Big Picture") != NULL ||
		wcsstr(Title, L"\x5927\x5C4F\x5E55") != NULL ||     // Simplified Chinese
		wcsstr(Title, L"\x5927\x87A2\x5E55") != NULL);      // Traditional Chinese
}

static FOREGROUND_KIND ClassifyWindow(HWND Window)
{
	wchar_t Name[MAX_PATH];
	DWORD ProcessId = 0;

	if (Window == NULL)
	{
		return(FOREGROUND_NONE);
	}
	GetWindowThreadProcessId(Window, &ProcessId);
	if (ProcessId == 0 || ProcessId == GetCurrentProcessId())
	{
		return(FOREGROUND_IGNORED);
	}
	if (!ProcessBaseName(ProcessId, Name, _countof(Name)))
	{
		return(FOREGROUND_OTHER);   // e.g. a game running as administrator
	}
	if (IsGameBarName(Name))
	{
		return(FOREGROUND_IGNORED);
	}
	if (_wcsicmp(Name, L"steamwebhelper.exe") == 0 && LooksLikeBigPicture(Window))
	{
		return(FOREGROUND_BIG_PICTURE);
	}
	return(FOREGROUND_OTHER);
}

static FOREGROUND_KIND ClassifyForeground(void)
{
	wchar_t Fake[16];
	DWORD Length = GetEnvironmentVariableW(L"COUCHSWITCH_FAKE_FOREGROUND", Fake, _countof(Fake));
	if (Length > 0 && Length < _countof(Fake))
	{
		if (_wcsicmp(Fake, L"bigpicture") == 0) return(FOREGROUND_BIG_PICTURE);
		if (_wcsicmp(Fake, L"gamebar") == 0) return(FOREGROUND_IGNORED);
		return(FOREGROUND_OTHER);
	}
	HWND Window = GetForegroundWindow();
	return(Window && !IsIconic(Window) ? ClassifyWindow(Window) : FOREGROUND_NONE);
}

// Used by the --steam-check diagnostic only.
static BOOL SteamIsRunning(void)
{
	static ULONGLONG CheckedAt = 0;
	static BOOL Running = FALSE;
	ULONGLONG Now = GetTickCount64();
	wchar_t Fake[MAX_PATH];

	if (FakePadPath(Fake, _countof(Fake)))
	{
		return(TRUE);
	}
	if (CheckedAt != 0 && Now - CheckedAt < 5000)
	{
		return(Running);
	}
	CheckedAt = Now;
	Running = FALSE;
	HANDLE Snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (Snapshot != INVALID_HANDLE_VALUE)
	{
		PROCESSENTRY32W Entry = { sizeof(Entry) };
		if (Process32FirstW(Snapshot, &Entry))
		{
			do
			{
				if (_wcsicmp(Entry.szExeFile, L"steam.exe") == 0)
				{
					Running = TRUE;
					break;
				}
			} while (Process32NextW(Snapshot, &Entry));
		}
		CloseHandle(Snapshot);
	}
	return(Running);
}

static BOOL CALLBACK FindBigPictureProc(HWND Window, LPARAM Parameter);

HWND SteamBigPictureWindow(void)
{
	HWND Found = NULL;
	EnumWindows(FindBigPictureProc, (LPARAM)&Found);
	return(Found);
}

// ---- sending the shortcut --------------------------------------------------

static void SendCtrlDigit(wchar_t Digit, const wchar_t* Press, const wchar_t* Meaning)
{
	wchar_t Fake[MAX_PATH];
	if (FakePadPath(Fake, _countof(Fake)))
	{
		TvLog(L"Test mode: would send Ctrl+%c (%s press: %s).", Digit, Press, Meaning);
		return;
	}

	INPUT Down[2] = { 0 };
	INPUT Up[2] = { 0 };
	Down[0].type = INPUT_KEYBOARD;
	Down[0].ki.wVk = VK_CONTROL;
	Down[0].ki.wScan = (WORD)MapVirtualKeyW(VK_CONTROL, MAPVK_VK_TO_VSC);
	Down[1].type = INPUT_KEYBOARD;
	Down[1].ki.wVk = (WORD)Digit;
	Down[1].ki.wScan = (WORD)MapVirtualKeyW((UINT)Digit, MAPVK_VK_TO_VSC);
	Up[0] = Down[1];
	Up[0].ki.dwFlags = KEYEVENTF_KEYUP;
	Up[1] = Down[0];
	Up[1].ki.dwFlags = KEYEVENTF_KEYUP;

	// Down and up are sent apart: some programs miss a key that is pressed and
	// released within the same instant.
	UINT Sent = SendInput(_countof(Down), Down, sizeof(INPUT));
	Sleep(40);
	Sent += SendInput(_countof(Up), Up, sizeof(INPUT));
	if (Sent != _countof(Down) + _countof(Up))
	{
		TvLog(L"Select %s press: could not send Ctrl+%c (error %lu).", Press, Digit, GetLastError());
		return;
	}
	TvLog(L"Select %s press: sent Ctrl+%c (%s).", Press, Digit, Meaning);
}

static BOOL SelectActive(void)
{
	return(gEnabled && !PictureSleeping && ClassifyForeground() == FOREGROUND_BIG_PICTURE);
}

// ---- reading the controller ------------------------------------------------

static BOOL ResolveXInput(void)
{
	static const wchar_t* Libraries[] = { L"xinput1_4.dll", L"xinput9_1_0.dll" };
	for (size_t i = 0; i < _countof(Libraries) && gGetState == NULL; i++)
	{
		HMODULE Module = LoadLibraryExW(Libraries[i], NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
		if (Module != NULL)
		{
			gGetState = (XINPUT_GET_STATE)((void*)GetProcAddress(Module, "XInputGetState"));
		}
	}
	return(gGetState != NULL);
}

// Combines all connected controllers into one: Steam Input shows a game a second,
// virtual controller next to the real one, and both report the same press. Returns
// FALSE when no controller is connected. Asking about an empty slot is slow, so empty
// slots are only looked at again every couple of seconds.
static BOOL ReadPad(WORD* Buttons, BOOL* TriggerHeld, DWORD* Chord)
{
	static ULONGLONG ProbeAt[XUSER_MAX_COUNT] = { 0 };
	wchar_t Fake[MAX_PATH];
	BOOL Any = FALSE;
	ULONGLONG Now = GetTickCount64();

	*Buttons = 0;
	*TriggerHeld = FALSE;
	if (FakePadPath(Fake, _countof(Fake)))
	{
		BOOL Ok = ReadFakePad(Fake, Buttons);
		if (Ok && *Buttons == RECOVERY_BUTTONS) *Chord |= 1;
		return Ok;
	}
	if (gGetState == NULL)
	{
		return(FALSE);
	}
	for (DWORD i = 0; i < XUSER_MAX_COUNT; i++)
	{
		XINPUT_STATE State = { 0 };
		if (Now < ProbeAt[i])
		{
			continue;
		}
		if (gGetState(i, &State) != ERROR_SUCCESS)
		{
			ProbeAt[i] = Now + REPROBE_MS;
			continue;
		}
		Any = TRUE;
		*Buttons |= State.Gamepad.wButtons;
		if (State.Gamepad.bLeftTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD ||
			State.Gamepad.bRightTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD)
		{
			*TriggerHeld = TRUE;
		}
		else if (State.Gamepad.wButtons == RECOVERY_BUTTONS) *Chord |= 1u << i;
	}
	return(Any);
}

// ---- reading the controller: Raw Input ---------------------------------------
// In Xbox Mode Windows gives a controller's buttons only to the program in front. A
// background program still finds the controller through XInput (and GameInput), and data
// keeps arriving, but every button reads as released. Raw Input, registered as a
// background listener, still delivers the controller's own HID reports there, so those are
// read as well and the two sources are combined.
//
// Only XInput-type controllers are taken, as with XInput itself. Their HID interface has
// "IG_" in its device name; on it button 7 is Back / View and the d-pad is a hat switch.
// Xbox 360-type devices report both triggers as one Z axis that rests in the middle. Other
// layouts are not guessed at: there a trigger held together with Select goes unnoticed.
//
// A controller sends up to a thousand reports a second. Taking each one as a window message
// costs a few percent of a processor core, so the reports are left to queue up and are
// collected once per poll; of each batch only the newest report per controller is decoded.

typedef unsigned __int64 QWORD;     // NEXTRAWINPUTBLOCK needs it; the headers leave it out.

#define RAW_MAX_PADS          8
#define RAW_BACK_BUTTON       7     // HID button number of Back / View
#define RAW_TRIGGER_PERCENT  15     // The Z axis this far from its middle: a trigger is held.

typedef struct _RAW_PAD
{
	HANDLE Device;
	PHIDP_PREPARSED_DATA Preparsed;   // NULL: not an XInput-type controller, ignored.
	BOOL Back;
	BOOL Others;                      // Another button, the d-pad or a trigger.
	BOOL Recovery;
	BOOL HasHat;
	BOOL HasCombinedTriggers;
	LONG HatMin, HatMax;
	LONG ZMin, ZMax;
} RAW_PAD;

static HWND gRawWindow = NULL;        // Owned by the thread that listens.
static BOOL gRawListening = FALSE;
static BOOL gRawUnavailable = FALSE;
static RAW_PAD gRawPads[RAW_MAX_PADS];
static int gRawPadCount = 0;
static unsigned RawGeneration;

// Some descriptors store an unsigned range in a signed field, e.g. 0..65535 as 0..-1.
static void RawValueRange(const HIDP_VALUE_CAPS* Caps, LONG* Min, LONG* Max)
{
	*Min = Caps->LogicalMin;
	*Max = Caps->LogicalMax;
	if (*Max <= *Min)
	{
		*Min = 0;
		*Max = (Caps->BitSize >= 31) ? MAXLONG : ((1L << Caps->BitSize) - 1);
	}
}

static BOOL RawCapsCover(const HIDP_VALUE_CAPS* Caps, USAGE Usage)
{
	if (Caps->UsagePage != HID_USAGE_PAGE_GENERIC)
	{
		return(FALSE);
	}
	return(Caps->IsRange ? (Usage >= Caps->Range.UsageMin && Usage <= Caps->Range.UsageMax)
		: (Usage == Caps->NotRange.Usage));
}

// Looks at a device the first time a report from it arrives.
static void RawDescribePad(RAW_PAD* Pad)
{
	wchar_t Name[512] = L"";
	UINT NameCount = _countof(Name);
	UINT Size = 0;
	HIDP_CAPS Caps;
	HIDP_VALUE_CAPS Values[32];
	USHORT ValueCount = _countof(Values);
	BOOL HasRz = FALSE;
	BOOL HasZ = FALSE;

	if (GetRawInputDeviceInfoW(Pad->Device, RIDI_DEVICENAME, Name, &NameCount) == (UINT)-1)
	{
		return;
	}
	Name[_countof(Name) - 1] = L'\0';
	_wcsupr_s(Name, _countof(Name));
	if (wcsstr(Name, L"IG_") == NULL)
	{
		return;   // Not an XInput-type controller: its button numbers mean something else.
	}
	if (GetRawInputDeviceInfoW(Pad->Device, RIDI_PREPARSEDDATA, NULL, &Size) != 0 || Size == 0)
	{
		return;
	}
	PHIDP_PREPARSED_DATA Preparsed = (PHIDP_PREPARSED_DATA)malloc(Size);
	if (Preparsed == NULL)
	{
		return;
	}
	if (GetRawInputDeviceInfoW(Pad->Device, RIDI_PREPARSEDDATA, Preparsed, &Size) == (UINT)-1 ||
		HidP_GetCaps(Preparsed, &Caps) != HIDP_STATUS_SUCCESS)
	{
		free(Preparsed);
		return;
	}
	if (Caps.NumberInputValueCaps > 0)
	{
		NTSTATUS Status = HidP_GetValueCaps(HidP_Input, Values, &ValueCount, Preparsed);
		if (Status != HIDP_STATUS_SUCCESS && Status != HIDP_STATUS_BUFFER_TOO_SMALL)
		{
			ValueCount = 0;
		}
		if (ValueCount > _countof(Values))
		{
			ValueCount = _countof(Values);
		}
		for (USHORT i = 0; i < ValueCount; i++)
		{
			if (RawCapsCover(&Values[i], HID_USAGE_GENERIC_HATSWITCH))
			{
				Pad->HasHat = TRUE;
				RawValueRange(&Values[i], &Pad->HatMin, &Pad->HatMax);
			}
			if (RawCapsCover(&Values[i], HID_USAGE_GENERIC_Z))
			{
				HasZ = TRUE;
				RawValueRange(&Values[i], &Pad->ZMin, &Pad->ZMax);
			}
			if (RawCapsCover(&Values[i], HID_USAGE_GENERIC_RZ))
			{
				HasRz = TRUE;
			}
		}
	}
	Pad->HasCombinedTriggers = HasZ && !HasRz;
	Pad->Preparsed = Preparsed;
}

static RAW_PAD* RawFindPad(HANDLE Device)
{
	for (int i = 0; i < gRawPadCount; i++)
	{
		if (gRawPads[i].Device == Device)
		{
			return(&gRawPads[i]);
		}
	}
	if (gRawPadCount == RAW_MAX_PADS)
	{
		return(NULL);
	}
	RAW_PAD* Pad = &gRawPads[gRawPadCount++];
	ZeroMemory(Pad, sizeof(*Pad));
	Pad->Device = Device;
	RawDescribePad(Pad);
	return(Pad);
}

static void RawForgetPad(HANDLE Device)
{
	for (int i = 0; i < gRawPadCount; i++)
	{
		if (gRawPads[i].Device == Device)
		{
			free(gRawPads[i].Preparsed);
			gRawPads[i] = gRawPads[--gRawPadCount];
			RawGeneration++;
			return;
		}
	}
}

static void RawDecode(RAW_PAD* Pad, PCHAR Report, ULONG ReportSize)
{
	USAGE Usages[32];
	ULONG Count = _countof(Usages);
	ULONG Value = 0;
	BOOL Back = FALSE;
	BOOL Others = FALSE;
	unsigned Chord = 0;
	BOOL Extra = FALSE;

	if (HidP_GetUsages(HidP_Input, HID_USAGE_PAGE_BUTTON, 0, Usages, &Count, Pad->Preparsed,
		Report, ReportSize) != HIDP_STATUS_SUCCESS)
	{
		return;   // A report of another kind: keep what is known.
	}
	for (ULONG i = 0; i < Count; i++)
	{
		// XInput HID usages: shoulder buttons 5 and 6, Start 8.
		switch (Usages[i])
		{
			case 5: Chord |= 1; break;
			case 6: Chord |= 2; break;
			case 8: Chord |= 4; break;
			default: Extra = TRUE; break;
		}
		if (Usages[i] == RAW_BACK_BUTTON)
		{
			Back = TRUE;
		}
		else
		{
			Others = TRUE;
		}
	}
	// A hat switch outside its range is at rest.
	if (Pad->HasHat && HidP_GetUsageValue(HidP_Input, HID_USAGE_PAGE_GENERIC, 0, HID_USAGE_GENERIC_HATSWITCH,
		&Value, Pad->Preparsed, Report, ReportSize) == HIDP_STATUS_SUCCESS &&
		(LONG)Value >= Pad->HatMin && (LONG)Value <= Pad->HatMax)
	{
		Extra = Others = TRUE;
	}
	if (Pad->HasCombinedTriggers && HidP_GetUsageValue(HidP_Input, HID_USAGE_PAGE_GENERIC, 0, HID_USAGE_GENERIC_Z,
		&Value, Pad->Preparsed, Report, ReportSize) == HIDP_STATUS_SUCCESS)
	{
		LONGLONG Range = (LONGLONG)Pad->ZMax - Pad->ZMin;
		LONGLONG Middle = Pad->ZMin + (Range + 1) / 2;
		LONGLONG Off = (LONGLONG)Value - Middle;
		if (Off < 0)
		{
			Off = -Off;
		}
		if (Off * 100 > Range * RAW_TRIGGER_PERCENT)
		{
			Extra = Others = TRUE;
		}
	}
	Pad->Recovery = !Extra && Chord == 7;
	Pad->Back = Back;
	Pad->Others = Others;
}

static LRESULT CALLBACK RawWindowProc(HWND Window, UINT Message, WPARAM WParam, LPARAM LParam)
{
	if (Message == WM_INPUT_DEVICE_CHANGE && WParam == GIDC_REMOVAL)
	{
		// Otherwise a button held while the controller went away would stay held.
		RawForgetPad((HANDLE)LParam);
		return(0);
	}
	return(DefWindowProcW(Window, Message, WParam, LParam));
}

static BOOL RawRegister(DWORD Flags, HWND Target)
{
	RAWINPUTDEVICE Devices[2] = {
		{ HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_GAMEPAD, Flags, Target },
		{ HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_JOYSTICK, Flags, Target }
	};
	return(RegisterRawInputDevices(Devices, _countof(Devices), sizeof(Devices[0])));
}

// Starts listening on the calling thread, which must also be the one that calls RawPump.
static void RawStart(void)
{
	wchar_t Fake[MAX_PATH];
	if (gRawListening || gRawUnavailable)
	{
		return;
	}
	if (FakePadPath(Fake, _countof(Fake)))
	{
		gRawUnavailable = TRUE;   // The tests' stand-in controller is the only one.
		return;
	}
	if (gRawWindow == NULL)
	{
		WNDCLASSW Class = { 0 };
		Class.lpfnWndProc = RawWindowProc;
		Class.hInstance = GetModuleHandleW(NULL);
		Class.lpszClassName = L"CouchSwitch_RawInput";
		RegisterClassW(&Class);
		gRawWindow = CreateWindowExW(0, Class.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, Class.hInstance, NULL);
	}
	if (gRawWindow == NULL || !RawRegister(RIDEV_INPUTSINK | RIDEV_DEVNOTIFY, gRawWindow))
	{
		TvLog(L"Raw Input is not available (error %lu); in Xbox Mode the Select button will not be seen.", GetLastError());
		gRawUnavailable = TRUE;
		return;
	}
	gRawListening = TRUE;
}

// Collects the reports that arrived since the last call.
static void RawPump(void)
{
	static ULONGLONG Buffer[2048];   // 16 KB, aligned the way RAWINPUT needs.
	MSG Message;

	if (!gRawListening)
	{
		return;
	}
	for (;;)
	{
		PCHAR NewestReport[RAW_MAX_PADS] = { 0 };
		ULONG NewestSize[RAW_MAX_PADS] = { 0 };
		UINT Size = sizeof(Buffer);
		UINT Count = GetRawInputBuffer((PRAWINPUT)Buffer, &Size, sizeof(RAWINPUTHEADER));
		if (Count == 0 || Count == (UINT)-1)
		{
			break;
		}
		PRAWINPUT Raw = (PRAWINPUT)Buffer;
		for (UINT i = 0; i < Count; i++, Raw = NEXTRAWINPUTBLOCK(Raw))
		{
			if (Raw->header.dwType != RIM_TYPEHID || Raw->data.hid.dwCount == 0 || Raw->data.hid.dwSizeHid == 0)
			{
				continue;
			}
			RAW_PAD* Pad = RawFindPad(Raw->header.hDevice);
			if (Pad == NULL || Pad->Preparsed == NULL)
			{
				continue;
			}
			NewestReport[Pad - gRawPads] = (PCHAR)Raw->data.hid.bRawData +
				(SIZE_T)(Raw->data.hid.dwCount - 1) * Raw->data.hid.dwSizeHid;
			NewestSize[Pad - gRawPads] = Raw->data.hid.dwSizeHid;
		}
		for (int i = 0; i < gRawPadCount; i++)
		{
			if (NewestReport[i] != NULL)
			{
				RawDecode(&gRawPads[i], NewestReport[i], NewestSize[i]);
			}
		}
	}
	// Whatever else is waiting: a controller that was unplugged, mostly.
	while (PeekMessageW(&Message, NULL, 0, 0, PM_REMOVE))
	{
		DispatchMessageW(&Message);
	}
}

static void RawStop(void)
{
	if (!gRawListening)
	{
		return;
	}
	RawRegister(RIDEV_REMOVE, NULL);
	gRawListening = FALSE;
	MSG Message;
	while (PeekMessageW(&Message, NULL, 0, 0, PM_REMOVE))
	{
		DispatchMessageW(&Message);
	}
	for (int i = 0; i < gRawPadCount; i++)
	{
		free(gRawPads[i].Preparsed);
	}
	gRawPadCount = 0;
}

// Combines the XInput-type controllers seen through Raw Input. Returns how many there are.
static int RawState(BOOL* Back, BOOL* Others, DWORD* Chord)
{
	int Pads = 0;
	*Back = FALSE;
	*Others = FALSE;
	for (int i = 0; i < gRawPadCount; i++)
	{
		if (gRawPads[i].Preparsed == NULL)
		{
			continue;
		}
		Pads++;
		if (Chord && gRawPads[i].Recovery) *Chord |= 1u << (XUSER_MAX_COUNT + i);
		*Back = *Back || gRawPads[i].Back;
		*Others = *Others || gRawPads[i].Others;
	}
	return(Pads);
}

static DWORD WINAPI SteamKeysThread(LPVOID Parameter)
{
	BOOL WasDown = FALSE;
	BOOL Fired = FALSE;      // The long press of this hold has been acted on.
	BOOL Spoiled = FALSE;    // Another button joined in: this is a combination, not ours.
	ULONGLONG PressedAt = 0;
	HANDLE Changed = (HANDLE)Parameter;
	DWORD Delay = INFINITE;
	BOOL Armed = FALSE;
	RECOVERY_HOLD Hold = {0};
	unsigned Generation = 0;

	for (;;)
	{
		// The same event interrupts the short input wait and wakes us from an
		// indefinite wait. Always recheck the latest focus after a burst of events.
		DWORD Wait = WaitForSingleObject(Changed, Delay);
		if (Wait == WAIT_FAILED) return(1);
		if (Wait == WAIT_OBJECT_0)
		{
			WasDown = FALSE;
			Armed = FALSE;
			BOOL Watch = SelectActive();
			InterlockedExchange(&gSelectWatching, Watch);
			if (!RecoveryWindow || PictureSleeping) ZeroMemory(&Hold, sizeof(Hold));
			if (!Watch && (!RecoveryWindow || PictureSleeping))
			{
				RawStop();
				if (gRawWindow != NULL)
				{
					DestroyWindow(gRawWindow);
					gRawWindow = NULL;
				}
				Delay = INFINITE;
				continue;
			}
			RawStart();
			// Allow the first HID reports to arrive before sampling a held button.
			Delay = POLL_MS;
			continue;
		}

		WORD Buttons = 0;
		BOOL TriggerHeld = FALSE;
		BOOL RawBack = FALSE;
		BOOL RawOthers = FALSE;

		DWORD Chord = 0;
		RawPump();
		BOOL AnyXInput = ReadPad(&Buttons, &TriggerHeld, &Chord);
		BOOL AnyRaw = RawState(&RawBack, &RawOthers, &Chord) > 0;
		if (Generation != RawGeneration)
		{
			Generation = RawGeneration;
			ZeroMemory(&Hold, sizeof(Hold));
		}
		HWND Receiver = RecoveryWindow;
		if (HoldForTv(&Hold, Receiver && !PictureSleeping ? Chord : 0, GetTickCount64()))
			PostMessageW(Receiver, WM_EMERGENCY_TV, 0, 0);
		if (!gSelectWatching)
		{
			Delay = (AnyXInput || AnyRaw) ? 40 : 250;
			continue;
		}
		if (!AnyXInput && !AnyRaw)
		{
			WasDown = FALSE;
			Armed = FALSE;
			Delay = 250;   // No controller in Big Picture. Focus still interrupts this wait.
			continue;
		}

		// Out of Xbox Mode both sources report the same press; in it, only Raw Input does.
		BOOL Down = (Buttons & XINPUT_GAMEPAD_BACK) != 0 || RawBack;
		BOOL Others = (Buttons & ~XINPUT_GAMEPAD_BACK) != 0 || TriggerHeld || RawOthers;
		ULONGLONG Now = GetTickCount64();

		Delay = POLL_MS;
		// A press that started in another window must be released before
		// either a short or a long press can open a menu here.
		if (!Armed)
		{
			Armed = !Down;
			continue;
		}

		if (Down && !WasDown)
		{
			PressedAt = Now;
			Fired = FALSE;
			Spoiled = Others;
		}
		else if (Down)
		{
			Spoiled = Spoiled || Others;
			if (!Fired && !Spoiled && Now - PressedAt >= LONG_PRESS_MS)
			{
				Fired = TRUE;
				if (SelectActive()) SendCtrlDigit(L'2', L"long", L"Quick Access Menu");
			}
		}
		else if (WasDown && !Fired && !Spoiled && Now - PressedAt >= MIN_PRESS_MS)
		{
			if (SelectActive()) SendCtrlDigit(L'1', L"short", L"Steam menu");
		}
		WasDown = Down;
	}
}

// Called on the main thread. The event and the worker last for the life of the app.
static BOOL SteamKeysStart(void)
{
	wchar_t Fake[MAX_PATH];
	if (gSelectChanged != NULL) return(TRUE);
	if (!FakePadPath(Fake, _countof(Fake)) && !ResolveXInput())
	{
		TvLog(L"XInput is not available; the Select button cannot open Steam's menus.");
		return(FALSE);
	}
	HANDLE Changed = CreateEventW(NULL, FALSE, FALSE, NULL);
	HANDLE Thread = Changed ? CreateThread(NULL, 0, SteamKeysThread, Changed, 0, NULL) : NULL;
	if (Thread == NULL)
	{
		TvLog(L"Could not start the controller thread (error %lu).", GetLastError());
		if (Changed) CloseHandle(Changed);
		return(FALSE);
	}
	gSelectChanged = Changed;
	CloseHandle(Thread);
	return(TRUE);
}

void SteamKeysForegroundChanged(void)
{
	if (gEnabled || RecoveryWindow) SetEvent(gSelectChanged);
}

DWORD SteamKeysConnectedPads(void)
{
	wchar_t Fake[MAX_PATH];
	DWORD Slots = 0;

	if (FakePadPath(Fake, _countof(Fake)))
	{
		// For the tests: the stand-in controller is switched on by creating its file.
		return(GetFileAttributesW(Fake) != INVALID_FILE_ATTRIBUTES ? 1 : 0);
	}
	if (!ResolveXInput())
	{
		return(0);
	}
	for (DWORD i = 0; i < XUSER_MAX_COUNT; i++)
	{
		XINPUT_STATE State = { 0 };
		if (gGetState(i, &State) == ERROR_SUCCESS)
		{
			Slots |= 1u << i;
		}
	}
	return(Slots);
}

void SteamKeysEnable(BOOL Enabled)
{
	if (Enabled && !SteamKeysStart()) return;
	if (InterlockedExchange(&gEnabled, !!Enabled) != !!Enabled)
	{
		SetEvent(gSelectChanged);
	}
}

void SteamKeysRecovery(HWND Receiver)
{
	if (Receiver == RecoveryWindow || (Receiver && !SteamKeysStart())) return;
	InterlockedExchangePointer((PVOID volatile*)&RecoveryWindow, Receiver);
	SetEvent(gSelectChanged);
}

// ---- the Xbox button belongs to Game Bar -------------------------------------
// Steam reads the Xbox button too and opens its own menu or overlay on top of Game Bar.
// Its controller library (SDL) takes extra button mappings from the user environment
// variable SDL_GAMECONTROLLERCONFIG; the entry named "xinput" replaces the mapping that
// all XInput (Xbox-type) controllers share. Without a "guide" button in it Steam no longer
// sees the Xbox button, while Game Bar, which does not use SDL, still does. PlayStation
// controllers keep their mapping: the PS button does not open Game Bar, so nothing clashes.
// Other programs built on SDL stop seeing the Xbox button of those controllers as well.
//
// COUCHSWITCH_ENV_KEY names another registry key under HKEY_CURRENT_USER to use in place
// of "Environment", so the tests do not touch the real environment.

#define SDL_MAPPING_VARIABLE L"SDL_GAMECONTROLLERCONFIG"

static const wchar_t gXInputWithoutGuide[] =
	L"xinput,*,a:b0,b:b1,back:b6,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,dpup:h0.1,"
	L"leftshoulder:b4,leftstick:b8,lefttrigger:a2,leftx:a0,lefty:a1,rightshoulder:b5,"
	L"rightstick:b9,righttrigger:a5,rightx:a3,righty:a4,start:b7,x:b2,y:b3,";

typedef enum _MAPPING_STATE
{
	MAPPING_NONE,     // The variable is not set.
	MAPPING_OURS,     // It holds the mapping above.
	MAPPING_FOREIGN   // It holds something else, which is not ours to change.
} MAPPING_STATE;

// Returns TRUE when a test has redirected the environment to another key.
static BOOL EnvironmentKeyPath(wchar_t* Path, DWORD PathCount)
{
	DWORD Length = GetEnvironmentVariableW(L"COUCHSWITCH_ENV_KEY", Path, PathCount);
	if (Length > 0 && Length < PathCount)
	{
		return(TRUE);
	}
	wcscpy_s(Path, PathCount, L"Environment");
	return(FALSE);
}

static MAPPING_STATE MappingState(void)
{
	wchar_t Path[MAX_PATH];
	wchar_t Value[1024];
	DWORD Bytes = sizeof(Value);

	EnvironmentKeyPath(Path, _countof(Path));
	LONG Result = RegGetValueW(HKEY_CURRENT_USER, Path, SDL_MAPPING_VARIABLE,
		RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, NULL, Value, &Bytes);
	if (Result == ERROR_FILE_NOT_FOUND || (Result == ERROR_SUCCESS && Value[0] == L'\0'))
	{
		return(MAPPING_NONE);
	}
	if (Result != ERROR_SUCCESS)
	{
		return(MAPPING_FOREIGN);   // Longer than ours, or unreadable.
	}
	return(wcscmp(Value, gXInputWithoutGuide) == 0 ? MAPPING_OURS : MAPPING_FOREIGN);
}

BOOL SteamKeysXboxButtonHidden(void)
{
	return(MappingState() == MAPPING_OURS);
}

DWORD SteamKeysHideXboxButton(BOOL Hide)
{
	wchar_t Path[MAX_PATH];
	HKEY Key = NULL;
	BOOL Redirected = EnvironmentKeyPath(Path, _countof(Path));
	MAPPING_STATE State = MappingState();
	LONG Result;

	if (State == MAPPING_FOREIGN)
	{
		// Turning the setting off needs nothing: there is none of ours to take out.
		return(Hide ? ERROR_ALREADY_EXISTS : ERROR_SUCCESS);
	}
	if ((State == MAPPING_OURS) == (Hide != FALSE))
	{
		return(ERROR_SUCCESS);
	}

	Result = RegCreateKeyExW(HKEY_CURRENT_USER, Path, 0, NULL, 0, KEY_SET_VALUE, NULL, &Key, NULL);
	if (Result != ERROR_SUCCESS)
	{
		return((DWORD)Result);
	}
	if (Hide)
	{
		Result = RegSetValueExW(Key, SDL_MAPPING_VARIABLE, 0, REG_SZ,
			(const BYTE*)gXInputWithoutGuide, sizeof(gXInputWithoutGuide));
	}
	else
	{
		Result = RegDeleteValueW(Key, SDL_MAPPING_VARIABLE);
	}
	RegCloseKey(Key);
	if (Result != ERROR_SUCCESS)
	{
		return((DWORD)Result);
	}

	if (!Redirected)
	{
		// Programs started from now on, Steam included, get the changed environment.
		DWORD_PTR Ignored = 0;
		SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"Environment",
			SMTO_ABORTIFHUNG, 1000, &Ignored);
	}
	TvLog(L"The Xbox button is %s Steam. Restart Steam for this to take effect.",
		Hide ? L"now hidden from" : L"visible again to");
	return(ERROR_SUCCESS);
}

// ---- Big Picture fills the screen in Xbox Mode -----------------------------
// Switching between a TV and an indirect display can leave the previous
// size on a borderless Big Picture window, even when Windows says maximized.
// The stream hooks fit it once after switching. In Xbox Mode also recheck
// when Steam comes to the foreground after being cloaked by the shell.
#define FILL_CHECK_MS      500
#define FILL_RETRY_MS     5000

static volatile LONG gFillStarted = 0;

// Always compare the drawable area and the monitor in physical pixels.
// A maximized 16:9 window can still cover a smaller 16:10 screen while
// leaving much of the Steam UI beyond the visible right and bottom edges.
typedef struct
{
	RECT Frame, Client, Screen;
} PICTURE_BOUNDS;

static BOOL PictureBounds(HWND Window, PICTURE_BOUNDS* Bounds)
{
	MONITORINFO Monitor = { sizeof(Monitor) };
	if (!GetWindowRect(Window, &Bounds->Frame) || !GetClientRect(Window, &Bounds->Client) ||
		!GetMonitorInfoW(MonitorFromWindow(Window, MONITOR_DEFAULTTONEAREST), &Monitor))
		return(FALSE);
	SetLastError(ERROR_SUCCESS);
	if (!MapWindowPoints(Window, NULL, (POINT*)&Bounds->Client, 2) && GetLastError()) return(FALSE);
	Bounds->Screen = Monitor.rcMonitor;
	return(!IsRectEmpty(&Bounds->Client) && !IsRectEmpty(&Bounds->Screen));
}

static BOOL PictureFits(const PICTURE_BOUNDS* Bounds)
{
	const RECT* R = &Bounds->Client;
	const RECT* S = &Bounds->Screen;
	return(labs(R->left - S->left) <= 2 && labs(R->right - S->right) <= 2 &&
		labs(R->top - S->top) <= 2 && labs(R->bottom - S->bottom) <= 2);
}

// Match the client rectangle, including on displays with different DPI.
// Do not activate Steam, change its stacking order or unminimize it.
static BOOL FitInPixels(HWND Window)
{
	PICTURE_BOUNDS B;
	if (!PictureBounds(Window, &B)) return(FALSE);
	if (PictureFits(&B)) return(TRUE);
	RECT Target = B.Screen;
	int X = Target.left + B.Frame.left - B.Client.left;
	int Y = Target.top + B.Frame.top - B.Client.top;
	int W = Target.right + B.Frame.right - B.Client.right - X;
	int H = Target.bottom + B.Frame.bottom - B.Client.bottom - Y;
	if (W <= 0 || H <= 0 || IsIconic(Window)) return(FALSE);
	if (!SetWindowPos(Window, NULL, X, Y, W, H, SWP_ASYNCWINDOWPOS | SWP_NOACTIVATE |
		SWP_NOZORDER | SWP_NOOWNERZORDER)) return(FALSE);

	for (int i = 0; i < 10; i++)
	{
		Sleep(50);
		if (IsIconic(Window) || !PictureBounds(Window, &B) || !EqualRect(&Target, &B.Screen)) return(FALSE);
		if (PictureFits(&B))
		{
			TvLog(L"Steam Big Picture: fitted to %ld x %ld physical pixels.", Target.right - Target.left, Target.bottom - Target.top);
			return(TRUE);
		}
	}
	return(FALSE);
}

BOOL SteamFitBigPicture(HWND Window)
{
	if (!Window || DisplayFakeMode() >= 0 || IsIconic(Window) ||
		ClassifyWindow(Window) != FOREGROUND_BIG_PICTURE) return(FALSE);
	DPI_AWARENESS_CONTEXT Prior = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	BOOL Ok = FitInPixels(Window);
	if (Prior) SetThreadDpiAwarenessContext(Prior);
	return(Ok);
}

// Only follow Xbox Mode transitions. Leave manually opened Steam windows alone.
enum { PICTURE_NONE, PICTURE_PAUSE };
static volatile LONG PictureSignal, AwaitingResume;

// Preserve ordinary apps, including windowed games. A temporary overlay
// does not replace the last app, but going to the desktop or Steam does.
typedef enum { FRONT_TRANSIENT, FRONT_DESKTOP, FRONT_STEAM, FRONT_APP } STREAM_FRONT;
static STREAM_FRONT StreamFront(HWND Window, DWORD* Pid)
{
	wchar_t Class[80] = L"", Name[MAX_PATH];
	*Pid = 0;
	if (!Window || !GetWindowThreadProcessId(Window, Pid)) return FRONT_TRANSIENT;
	GetClassNameW(Window, Class, _countof(Class));
	if (Window == GetShellWindow() || !wcscmp(Class, L"Progman") || !wcscmp(Class, L"WorkerW"))
		return FRONT_DESKTOP;
	if (*Pid == GetCurrentProcessId() || !wcscmp(Class, L"Shell_TrayWnd") ||
		!wcscmp(Class, L"Shell_SecondaryTrayWnd")) return FRONT_TRANSIENT;
	if (ProcessBaseName(*Pid, Name, _countof(Name)))
	{
		if (!_wcsicmp(Name, L"steamwebhelper.exe") || !_wcsicmp(Name, L"steam.exe")) return FRONT_STEAM;
		if (IsGameBarName(Name) || !_wcsicmp(Name, L"CouchSwitch.exe") ||
			!_wcsicmp(Name, L"GameOverlayUI.exe") || !_wcsicmp(Name, L"LosslessScaling.exe") ||
			!_wcsicmp(Name, L"sunshine.exe") || !_wcsicmp(Name, L"LockApp.exe") ||
			!_wcsicmp(Name, L"LogonUI.exe") || !_wcsicmp(Name, L"StartMenuExperienceHost.exe") ||
			!_wcsicmp(Name, L"ShellExperienceHost.exe") || !_wcsicmp(Name, L"ShellHost.exe"))
			return FRONT_TRANSIENT;
	}
	return FRONT_APP;
}

static BOOL SameApp(STREAM_APP App)
{
	DWORD Pid;
	return App.Window && IsWindowVisible(App.Window) &&
		GetWindowThreadProcessId(App.Window, &Pid) && Pid == App.Pid;
}

// The direct suspend notice can arrive on the power manager's thread.
static SRWLOCK FrontLock = SRWLOCK_INIT;
static STREAM_APP LastApp, SleepApp;
static ULONGLONG WakeUntil;
static DWORD WakeInput;

HWND SteamStreamForeground(BOOL Resident)
{
	HWND Window = GetForegroundWindow();
	DWORD Pid;
	STREAM_FRONT Front = StreamFront(Window, &Pid);
	if (Front == FRONT_APP) return Window;
	if (!Resident) return NULL;
	AcquireSRWLockShared(&FrontLock);
	STREAM_APP Prior = LastApp;
	STREAM_APP BeforeSleep = SleepApp;
	DWORD AtWake = WakeInput;
	BOOL Sleeping = PictureSleeping, Waking = GetTickCount64() < WakeUntil;
	ReleaseSRWLockShared(&FrontLock);
	LASTINPUTINFO Input = { sizeof(Input) };
	if ((Sleeping || (Waking && GetLastInputInfo(&Input) && Input.dwTime == AtWake)) &&
		SameApp(BeforeSleep)) return BeforeSleep.Window;
	return Front == FRONT_TRANSIENT && SameApp(Prior) && !IsIconic(Prior.Window) ? Prior.Window : NULL;
}

// Only undo a handoff to Steam or the Windows desktop. A different app,
// Game Bar or the lock screen gets to keep focus.
BOOL SteamReturnToApp(STREAM_APP App)
{
	HWND Window = GetForegroundWindow();
	DWORD Pid;
	if (!SameApp(App) || Window == App.Window) return FALSE;
	STREAM_FRONT Front = StreamFront(Window, &Pid);
	if (Front != FRONT_STEAM && Front != FRONT_DESKTOP) return FALSE;
	if (Window != GetForegroundWindow()) return FALSE;
	if (IsIconic(App.Window)) ShowWindowAsync(App.Window, SW_SHOWNOACTIVATE);
	BOOL Ok = SetForegroundWindow(App.Window);
	TvLog(L"Stream: %s foreground app (PID %lu).", Ok ? L"restored" : L"could not restore", App.Pid);
	return Ok;
}

// Steam can finish starting after the preparation command exits. Watch
// just that short interval on the existing tray event hook, without polling.
static STREAM_APP Guard;
static DWORD GuardInput;
static ULONGLONG GuardUntil;

void SteamGuardStreamApp(STREAM_APP App)
{
	LASTINPUTINFO Input = { sizeof(Input) };
	Guard = App;
	GuardUntil = GetLastInputInfo(&Input) ? GetTickCount64() + 5000 : 0;
	GuardInput = Input.dwTime;
}

void SteamTrackForeground(HWND Window)
{
	DWORD Pid;
	STREAM_FRONT Front = StreamFront(Window, &Pid);
	if (Front == FRONT_TRANSIENT) return;
	AcquireSRWLockExclusive(&FrontLock);
	if (!PictureSleeping)
	{
		LastApp = Front == FRONT_APP ? (STREAM_APP){ Window, Pid } : (STREAM_APP){ 0 };
		if (Front == FRONT_APP) WakeUntil = 0;
	}
	ReleaseSRWLockExclusive(&FrontLock);
	if (!Guard.Window) return;
	LASTINPUTINFO Input = { sizeof(Input) };
	if (PictureSleeping || GetTickCount64() >= GuardUntil ||
		!GetLastInputInfo(&Input) || Input.dwTime != GuardInput ||
		(Front == FRONT_APP && Window != Guard.Window))
		Guard.Window = NULL;
	else if (Front == FRONT_STEAM && Window == GetForegroundWindow() && TvStreamHookIsSet())
	{
		STREAM_APP App = Guard;
		Guard.Window = NULL;
		SteamReturnToApp(App);
	}
}

void SteamPictureSuspend(BOOL Sleeping)
{
	AcquireSRWLockExclusive(&FrontLock);
	if (Sleeping)
	{
		SleepApp = LastApp;
		InterlockedExchange(&PictureSleeping, TRUE);
		SteamKeysForegroundChanged();
		InterlockedExchange(&PictureSignal, PICTURE_PAUSE);
	}
	else
	{
		LASTINPUTINFO Input = { sizeof(Input) };
		WakeUntil = GetLastInputInfo(&Input) ? GetTickCount64() + 20000 : 0;
		WakeInput = Input.dwTime;
		InterlockedExchange(&AwaitingResume, TRUE);
		InterlockedExchange(&PictureSleeping, FALSE);
		SteamKeysForegroundChanged();
	}
	ReleaseSRWLockExclusive(&FrontLock);
}

typedef struct
{
	BOOL Xbox, Pending;
	unsigned Attempts;
	ULONGLONG Due, Deadline;
} PICTURE_SYNC;

static void PictureTransition(PICTURE_SYNC* Sync, BOOL Xbox, LONG Signal, ULONGLONG Now)
{
	if (Signal == PICTURE_PAUSE)
	{
		Sync->Pending = FALSE;
		return;
	}
	if (Xbox == Sync->Xbox) return;
	Sync->Xbox = Xbox;
	Sync->Pending = TRUE;
	Sync->Attempts = 0;
	// Give the configured Xbox home app first chance to launch Steam.
	// On exit let transient shell changes and immediate reconnects settle.
	Sync->Due = Now + (Xbox ? 2500 : 1000);
	Sync->Deadline = Now + 9000;
}

static void PictureRequest(BOOL Open)
{
	SHELLEXECUTEINFOW Launch = { sizeof(Launch) };
	Launch.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
	Launch.lpFile = Open ? L"steam://open/bigpicture" : L"steam://close/bigpicture";
	Launch.nShow = SW_SHOWNORMAL;
	BOOL Ok = ShellExecuteExW(&Launch);
	TvLog(L"Steam Big Picture: %s request %s.", Open ? L"open" : L"close", Ok ? L"sent" : L"failed");
}

static void SyncPicture(PICTURE_SYNC* Sync, ULONGLONG Now)
{
	if (!Sync->Pending || Now < Sync->Due) return;
	if (Now > Sync->Deadline)
	{
		Sync->Pending = FALSE;
		return;
	}
	HWND Window = SteamBigPictureWindow();
	if (Window && !IsIconic(Window))
	{
		// Even on exit Steam can retain the old viewport while Windows
		// settles. Use physical pixels and never activate a background app.
		PICTURE_BOUNDS B;
		if (PictureBounds(Window, &B) && !PictureFits(&B))
		{
			TvLog(L"Steam Big Picture: transition client %ldx%ld, screen %ldx%ld (physical pixels).",
				B.Client.right - B.Client.left, B.Client.bottom - B.Client.top,
				B.Screen.right - B.Screen.left, B.Screen.bottom - B.Screen.top);
			SteamFitBigPicture(Window);
		}
	}
	if (PictureSleeping || AwaitingResume || XboxModeQuery() != Sync->Xbox) return;
	if ((Sync->Xbox && Window && !IsIconic(Window)) || (!Sync->Xbox && !Window))
	{
		TvLog(L"Steam Big Picture: %s verified after Xbox Mode change.", Sync->Xbox ? L"open" : L"closed");
		Sync->Pending = FALSE;
		return;
	}
	if (Sync->Attempts >= 2)
	{
		TvLog(L"Steam Big Picture: could not verify %s after two requests.", Sync->Xbox ? L"open" : L"exit");
		Sync->Pending = FALSE;
		return;
	}
	if (!Sync->Xbox && ClassifyWindow(Window) != FOREGROUND_BIG_PICTURE) return;
	PictureRequest(Sync->Xbox);
	Sync->Attempts++;
	Sync->Due = GetTickCount64() + 2000;
}

// A foreground event can precede Steam making the window visible, or
// GetForegroundWindow can briefly be NULL during a handoff. Reuse the
// existing window check. A needless wake would cancel a held Select.
static void ReconcileSelectFocus(BOOL InFront)
{
	if (gEnabled && !PictureSleeping && gSelectWatching != InFront)
		SteamKeysForegroundChanged();   // The worker verifies focus again.
}

static DWORD WINAPI BigPictureFillThread(LPVOID Parameter)
{
	SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	HWND Tried = NULL;
	RECT TriedScreen = { 0 };
	ULONGLONG TriedAt = 0;
	PICTURE_SYNC Sync = { 0 };
	UNREFERENCED_PARAMETER(Parameter);

	for (;;)
	{
		Sleep(FILL_CHECK_MS);
		if (PictureSleeping) { Sync.Pending = FALSE; continue; }
		// Let the stream guard settle before following the shell on wake.
		if (AwaitingResume)
		{
			if (StreamPending() && !TvStreamHookIsSet()) continue;
			InterlockedExchange(&AwaitingResume, FALSE);
		}
		LONG Signal = InterlockedExchange(&PictureSignal, PICTURE_NONE);
		BOOL Xbox = XboxModeQuery();
		ULONGLONG Tick = GetTickCount64();
		PictureTransition(&Sync, Xbox, PictureSleeping ? PICTURE_PAUSE : Signal, Tick);
		if (PictureSleeping || AwaitingResume) continue;
		SyncPicture(&Sync, Tick);
		if (!Xbox && !gEnabled) continue;
		HWND Window = GetForegroundWindow();
		// Ignore transient gaps here. The foreground hook handles focus loss.
		if (!Window) continue;
		BOOL InFront = !IsIconic(Window) && ClassifyWindow(Window) == FOREGROUND_BIG_PICTURE;
		ReconcileSelectFocus(InFront);
		if (!Xbox || !InFront) continue;
		PICTURE_BOUNDS B;
		if (!PictureBounds(Window, &B)) continue;
		if (PictureFits(&B))
		{
			Tried = NULL;
			continue;
		}
		ULONGLONG Now = GetTickCount64();
		if (Window == Tried && EqualRect(&B.Screen, &TriedScreen) && Now - TriedAt < FILL_RETRY_MS)
		{
			continue;   // Asked a moment ago: give Steam time, and never loop on a window that refuses.
		}
		Tried = Window;
		TriedScreen = B.Screen;
		TriedAt = Now;
		if (Window != GetForegroundWindow()) continue;
		if (!SteamFitBigPicture(Window) && Window == GetForegroundWindow() && XboxModeQuery() &&
			ClassifyWindow(Window) == FOREGROUND_BIG_PICTURE && !IsIconic(Window) && !IsZoomed(Window))
			ShowWindowAsync(Window, SW_MAXIMIZE);
	}
}

void SteamBigPictureFillStart(void)
{
	static const wchar_t* Hooks[] = { L"COUCHSWITCH_FAKE_TV_MODE", L"COUCHSWITCH_FAKE_FOREGROUND", L"COUCHSWITCH_FAKE_PAD",
		L"COUCHSWITCH_TV_TEST_REGISTRY", L"COUCHSWITCH_FAKE_STREAM" };
	wchar_t Value[4];

	// Under the test hooks Xbox Mode and the window in front are made up, while the
	// window that would be resized is a real one on the tester's screen.
	for (size_t i = 0; i < _countof(Hooks); i++)
	{
		SetLastError(ERROR_SUCCESS);
		if (GetEnvironmentVariableW(Hooks[i], Value, _countof(Value)) != 0 || GetLastError() != ERROR_ENVVAR_NOT_FOUND)
		{
			return;
		}
	}
	if (!XboxModeAvailable() || InterlockedCompareExchange(&gFillStarted, 1, 0) != 0)
	{
		return;
	}
	HANDLE Thread = CreateThread(NULL, 0, BigPictureFillThread, NULL, 0, NULL);
	if (Thread == NULL)
	{
		TvLog(L"Could not start the thread that keeps Big Picture full screen (error %lu).", GetLastError());
		InterlockedExchange(&gFillStarted, 0);
		return;
	}
	CloseHandle(Thread);
}

// ---- diagnostics -----------------------------------------------------------

// Parameter: where to put the first Big Picture window found (an HWND).
static BOOL CALLBACK FindBigPictureProc(HWND Window, LPARAM Parameter)
{
	if (ClassifyWindow(Window) == FOREGROUND_BIG_PICTURE)
	{
		*(HWND*)Parameter = Window;
		return(FALSE);
	}
	return(TRUE);
}

void SteamKeysDescribe(wchar_t* Text, size_t TextCount)
{
	static const wchar_t* Kinds[] = { L"nothing", L"Steam Big Picture", L"ignored (Game Bar or this app)", L"another program" };
	wchar_t Front[MAX_PATH] = L"?";
	wchar_t Pads[64] = L"";
	HWND BigPicture = NULL;
	HWND Foreground = GetForegroundWindow();
	DWORD ProcessId = 0;
	int Connected = 0;
	int RawPads = 0;
	BOOL RawBack = FALSE;
	BOOL RawOthers = FALSE;
	wchar_t Size[200] = L"";

	if (gSelectChanged == NULL)
	{
		// A one-shot command: listen for a moment, on this thread.
		RawStart();
		Sleep(300);
		RawPump();
		RawPads = RawState(&RawBack, &RawOthers, NULL);
		RawStop();
	}

	ResolveXInput();
	for (DWORD i = 0; gGetState != NULL && i < XUSER_MAX_COUNT; i++)
	{
		XINPUT_STATE State = { 0 };
		if (gGetState(i, &State) == ERROR_SUCCESS)
		{
			wchar_t Slot[8];
			swprintf_s(Slot, _countof(Slot), L"%s%lu", Connected ? L"," : L"", i);
			wcscat_s(Pads, _countof(Pads), Slot);
			Connected++;
		}
	}
	if (Foreground != NULL)
	{
		GetWindowThreadProcessId(Foreground, &ProcessId);
		ProcessBaseName(ProcessId, Front, _countof(Front));
	}
	EnumWindows(FindBigPictureProc, (LPARAM)&BigPicture);
	if (BigPicture != NULL)
	{
		PICTURE_BOUNDS B = { 0 };
		DPI_AWARENESS_CONTEXT Prior = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
		BOOL Known = PictureBounds(BigPicture, &B);
		if (Prior) SetThreadDpiAwarenessContext(Prior);
		swprintf_s(Size, _countof(Size), L" (physical px: client [%ld,%ld,%ld,%ld], frame [%ld,%ld,%ld,%ld], screen [%ld,%ld,%ld,%ld], %s, %s)",
			B.Client.left, B.Client.top, B.Client.right, B.Client.bottom,
			B.Frame.left, B.Frame.top, B.Frame.right, B.Frame.bottom,
			B.Screen.left, B.Screen.top, B.Screen.right, B.Screen.bottom,
			IsIconic(BigPicture) ? L"minimized" : IsZoomed(BigPicture) ? L"maximized" : L"normal",
			!Known ? L"unknown" : PictureFits(&B) ? L"fits" : L"mismatch");
	}

	swprintf_s(Text, TextCount,
		L"XInput %s; controllers in slots: %s; controllers seen through Raw Input: %d%s%s; in front: %s (%s); "
		L"a Steam Big Picture window %s%s; Steam %s; the Xbox button is %s Steam",
		gGetState != NULL ? L"available" : L"missing",
		Connected ? Pads : L"none",
		RawPads, RawBack ? L" (Select held)" : L"", RawOthers ? L" (another button, the d-pad or a trigger held)" : L"",
		Front, Kinds[ClassifyWindow(Foreground)],
		BigPicture != NULL ? L"was found and recognised" : L"was not found", Size,
		SteamIsRunning() ? L"is running" : L"is not running",
		SteamKeysXboxButtonHidden() ? L"hidden from" : L"visible to");
}
