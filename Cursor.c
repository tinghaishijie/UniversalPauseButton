// Cursor.c
// CouchSwitch - hides the mouse pointer in Xbox Mode while nobody moves it. See Cursor.h.

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define OEMRESOURCE   // For the OCR_* names of the system's pointer shapes.

#include <Windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Tv.h"
#include "Display.h"
#include "Cursor.h"

#ifndef OCR_HELP
#define OCR_HELP 32651
#endif

#define GAMEPAD_CURSOR_KEY L"Volatile Environment\\GameInput"
#define GAMEPAD_CURSOR_VALUE L"MouseModeActive"

// How often the pointer's position is looked at while hiding applies. This is also the
// longest the pointer takes to come back once it is moved.
#define WATCH_INTERVAL_MS 100
// How often Xbox Mode, Gamepad Cursor and the hidden shapes themselves are checked, and
// the only thing the timer does while hiding does not apply.
#define CONDITION_INTERVAL_MS 500
#define IDLE_INTERVAL_MS 1000

// Every pointer shape the system has, so that the pointer is gone over any control.
static const DWORD gShapes[] = {
	OCR_NORMAL, OCR_IBEAM, OCR_WAIT, OCR_CROSS, OCR_UP,
	OCR_SIZENWSE, OCR_SIZENESW, OCR_SIZEWE, OCR_SIZENS, OCR_SIZEALL,
	OCR_NO, OCR_HAND, OCR_APPSTARTING, OCR_HELP
};

static BOOL gEnabled = FALSE;
static DWORD gIdleTimeoutMs = 2000;
static BOOL gOnlyInXboxMode = TRUE;
static UINT_PTR gTimer = 0;
static UINT gTimerInterval = 0;
static BOOL gApplies = FALSE;          // Xbox Mode is on and Gamepad Cursor is not.
static BOOL gHidden = FALSE;
static HCURSOR gEmptyShape = NULL;
static POINT gLastPosition = { 0 };
static BOOL gHaveLastPosition = FALSE;
static ULONGLONG gLastMoveTick = 0;
static ULONGLONG gLastConditionTick = 0;
static BOOL gCrashFilterSet = FALSE;

// ---- testing aid -----------------------------------------------------------
//
// COUCHSWITCH_FAKE_POINTER names a file that stands in for the pointer: its text is the
// pointer's position ("x y"), and what the app does to the pointer is written next to it
// as <file>.state ("hidden" or "shown"). The real pointer is then left alone.
// COUCHSWITCH_GAMEPAD_CURSOR_KEY names another key under HKEY_CURRENT_USER to read
// Gamepad Cursor's state from.

static BOOL FakePointerPath(wchar_t* Path, DWORD PathCount)
{
	DWORD Length = GetEnvironmentVariableW(L"COUCHSWITCH_FAKE_POINTER", Path, PathCount);
	return(Length > 0 && Length < PathCount);
}

static void WriteFakeState(const wchar_t* Pointer, const char* State)
{
	wchar_t Path[MAX_PATH];
	if (swprintf_s(Path, _countof(Path), L"%s.state", Pointer) < 0)
	{
		return;
	}
	HANDLE File = CreateFileW(Path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (File != INVALID_HANDLE_VALUE)
	{
		DWORD Written = 0;
		WriteFile(File, State, (DWORD)strlen(State), &Written, NULL);
		CloseHandle(File);
	}
}

static BOOL ReadFakePosition(const wchar_t* Pointer, POINT* Position)
{
	char Text[64] = { 0 };
	DWORD Read = 0;
	HANDLE File = CreateFileW(Pointer, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
		OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (File == INVALID_HANDLE_VALUE)
	{
		return(FALSE);
	}
	BOOL Ok = ReadFile(File, Text, sizeof(Text) - 1, &Read, NULL);
	CloseHandle(File);
	long X = 0;
	long Y = 0;
	if (!Ok || sscanf_s(Text, "%ld %ld", &X, &Y) != 2)
	{
		return(FALSE);
	}
	Position->x = X;
	Position->y = Y;
	return(TRUE);
}

// ---- Gamepad Cursor ---------------------------------------------------------

// 1 on, 0 off, -1 not reported (Game Bar has not written it in this sign-in, or does
// not have the feature).
static int GamepadCursorState(void)
{
	wchar_t Path[MAX_PATH];
	DWORD Active = 0;
	DWORD Size = sizeof(Active);
	DWORD Length = GetEnvironmentVariableW(L"COUCHSWITCH_GAMEPAD_CURSOR_KEY", Path, _countof(Path));
	if (Length == 0 || Length >= _countof(Path))
	{
		wcscpy_s(Path, _countof(Path), GAMEPAD_CURSOR_KEY);
	}
	if (RegGetValueW(HKEY_CURRENT_USER, Path, GAMEPAD_CURSOR_VALUE, RRF_RT_REG_DWORD, NULL, &Active, &Size) != ERROR_SUCCESS)
	{
		return(-1);
	}
	return(Active != 0 ? 1 : 0);
}

static BOOL HidingApplies(BOOL Enabled, BOOL OnlyInXboxMode)
{
	return(Enabled && (!OnlyInXboxMode || XboxModeQuery()) && GamepadCursorState() != 1);
}

// ---- the pointer itself -----------------------------------------------------

// Is the system's arrow the empty shape right now? Tells whether the shapes this app set
// are still in place: Windows loads its own again on some changes, of the screens for one.
static BOOL ArrowIsEmpty(void)
{
	ICONINFO Info;
	BITMAP Mask;
	BOOL Empty = FALSE;
	HCURSOR Arrow = LoadCursorW(NULL, IDC_ARROW);
	if (Arrow == NULL || !GetIconInfo(Arrow, &Info))
	{
		return(FALSE);
	}
	// A shape without colour is one bitmap of twice the height: the upper half says where
	// the screen shows through (1), the lower half what is drawn on it (0 for nothing).
	if (Info.hbmColor == NULL && Info.hbmMask != NULL &&
		GetObjectW(Info.hbmMask, sizeof(Mask), &Mask) == sizeof(Mask) && Mask.bmHeight >= 2)
	{
		LONG Size = Mask.bmWidthBytes * Mask.bmHeight;
		BYTE* Bits = (BYTE*)malloc((size_t)Size);
		if (Bits != NULL && GetBitmapBits(Info.hbmMask, Size, Bits) == Size)
		{
			LONG Half = Mask.bmWidthBytes * (Mask.bmHeight / 2);
			LONG UsedBytes = (Mask.bmWidth + 7) / 8;   // The rest of each row is padding.
			Empty = TRUE;
			for (LONG Row = 0; Row < Mask.bmHeight && Empty; Row++)
			{
				const BYTE* Line = Bits + Row * Mask.bmWidthBytes;
				BYTE Expected = (Row * Mask.bmWidthBytes < Half) ? 0xFF : 0x00;
				for (LONG i = 0; i < UsedBytes && Empty; i++)
				{
					Empty = Line[i] == Expected;
				}
			}
		}
		free(Bits);
	}
	if (Info.hbmMask != NULL) DeleteObject(Info.hbmMask);
	if (Info.hbmColor != NULL) DeleteObject(Info.hbmColor);
	return(Empty);
}

static BOOL EnsureEmptyShape(void)
{
	if (gEmptyShape != NULL)
	{
		return(TRUE);
	}
	int Width = GetSystemMetrics(SM_CXCURSOR);
	int Height = GetSystemMetrics(SM_CYCURSOR);
	if (Width <= 0 || Height <= 0)
	{
		Width = 32;
		Height = 32;
	}
	size_t MaskBytes = ((size_t)((Width + 15) / 16) * 2) * (size_t)Height;   // Rows are padded to 16 bits.
	BYTE* AndMask = (BYTE*)malloc(MaskBytes);
	BYTE* XorMask = (BYTE*)malloc(MaskBytes);
	if (AndMask != NULL && XorMask != NULL)
	{
		memset(AndMask, 0xFF, MaskBytes);   // The screen shows through everywhere,
		memset(XorMask, 0x00, MaskBytes);   // and nothing is drawn on it.
		gEmptyShape = CreateCursor(GetModuleHandleW(NULL), 0, 0, Width, Height, AndMask, XorMask);
	}
	free(AndMask);
	free(XorMask);
	return(gEmptyShape != NULL);
}

// Puts the empty shape in place of every system shape. SetSystemCursor takes over the
// handle it is given, so each call gets a copy of its own.
static BOOL SetEmptyShapes(void)
{
	wchar_t Fake[MAX_PATH];
	if (FakePointerPath(Fake, _countof(Fake)))
	{
		WriteFakeState(Fake, "hidden");
		return(TRUE);
	}
	if (!EnsureEmptyShape())
	{
		return(FALSE);
	}
	for (size_t i = 0; i < _countof(gShapes); i++)
	{
		HCURSOR Copy = CopyCursor(gEmptyShape);
		if (Copy != NULL && !SetSystemCursor(Copy, gShapes[i]))
		{
			DestroyCursor(Copy);
		}
	}
	return(TRUE);
}

// Has Windows load the user's own pointer shapes again. Without the broadcast flag no
// other program is told about a settings change, since for them nothing has changed.
static void RestoreShapes(void)
{
	wchar_t Fake[MAX_PATH];
	if (FakePointerPath(Fake, _countof(Fake)))
	{
		WriteFakeState(Fake, "shown");
		return;
	}
	SystemParametersInfoW(SPI_SETCURSORS, 0, NULL, 0);
}

static void HidePointer(void)
{
	if (!gHidden && SetEmptyShapes())
	{
		gHidden = TRUE;
	}
}

static void ShowPointer(void)
{
	if (gHidden)
	{
		RestoreShapes();
		gHidden = FALSE;
	}
}

static BOOL PointerPosition(POINT* Position)
{
	wchar_t Fake[MAX_PATH];
	if (FakePointerPath(Fake, _countof(Fake)))
	{
		return(ReadFakePosition(Fake, Position));
	}
	return(GetCursorPos(Position));   // Fails while the lock screen or an elevation prompt is shown.
}

// The program is going down on an error: do not take the pointer with it.
static LONG WINAPI RestoreOnCrash(EXCEPTION_POINTERS* Exception)
{
	UNREFERENCED_PARAMETER(Exception);
	if (gHidden)
	{
		RestoreShapes();
		gHidden = FALSE;
	}
	return(EXCEPTION_CONTINUE_SEARCH);
}

// ---- when to hide -----------------------------------------------------------

static void CALLBACK CursorTimer(HWND Window, UINT Message, UINT_PTR Id, DWORD Time);

static void SetTimerInterval(UINT Interval)
{
	if (Interval == 0)
	{
		if (gTimer != 0)
		{
			KillTimer(NULL, gTimer);
			gTimer = 0;
		}
	}
	else if (gTimer == 0 || Interval != gTimerInterval)
	{
		// With an id that is already in use the timer is changed, not added to.
		gTimer = SetTimer(NULL, gTimer, Interval, CursorTimer);
	}
	gTimerInterval = Interval;
}

static void Tick(void)
{
	ULONGLONG Now = GetTickCount64();

	if (gLastConditionTick == 0 || Now - gLastConditionTick >= CONDITION_INTERVAL_MS)
	{
		gLastConditionTick = Now;
		BOOL Applies = HidingApplies(gEnabled, gOnlyInXboxMode);
		if (Applies != gApplies)
		{
			wchar_t State[200];
			gApplies = Applies;
			CursorHideDescribe(gEnabled, gOnlyInXboxMode, State, _countof(State));
			if (Applies)
			{
				// Hide at once: nobody was pointing at anything in Xbox Mode a moment ago.
				// A pointer that is being moved comes straight back.
				gHaveLastPosition = FALSE;
				gLastMoveTick = Now - gIdleTimeoutMs;
				TvLog(L"The pointer is hidden while it rests (%s).", State);
			}
			else
			{
				ShowPointer();
				TvLog(L"The pointer is left alone (%s).", State);
			}
			SetTimerInterval(Applies ? WATCH_INTERVAL_MS : IDLE_INTERVAL_MS);
		}
		else if (gHidden)
		{
			wchar_t Fake[MAX_PATH];
			if (!FakePointerPath(Fake, _countof(Fake)) && !ArrowIsEmpty())
			{
				SetEmptyShapes();   // Windows has loaded its own shapes again meanwhile.
			}
		}
	}

	if (!gApplies)
	{
		return;
	}

	POINT Position;
	if (PointerPosition(&Position))
	{
		if (gHaveLastPosition && (Position.x != gLastPosition.x || Position.y != gLastPosition.y))
		{
			gLastMoveTick = Now;
			ShowPointer();
		}
		gLastPosition = Position;
		gHaveLastPosition = TRUE;
	}
	else
	{
		// The position cannot be read while another desktop is shown: the lock screen,
		// or an elevation prompt. The pointer's shapes are the same there, so a hidden
		// pointer would stay hidden however much the mouse is moved. Show it for as
		// long as that lasts.
		wchar_t Fake[MAX_PATH];
		if (!FakePointerPath(Fake, _countof(Fake)))
		{
			gLastMoveTick = Now;
			gHaveLastPosition = FALSE;
			ShowPointer();
		}
	}
	if (!gHidden && Now - gLastMoveTick >= gIdleTimeoutMs)
	{
		HidePointer();
	}
}

static void CALLBACK CursorTimer(HWND Window, UINT Message, UINT_PTR Id, DWORD Time)
{
	UNREFERENCED_PARAMETER(Window);
	UNREFERENCED_PARAMETER(Message);
	UNREFERENCED_PARAMETER(Time);
	if (Id == gTimer && gEnabled)
	{
		Tick();
	}
}

void CursorHideApply(BOOL Enabled, DWORD IdleTimeoutMs, BOOL OnlyInXboxMode)
{
	gIdleTimeoutMs = IdleTimeoutMs;
	gOnlyInXboxMode = OnlyInXboxMode;

	if (!Enabled)
	{
		gEnabled = FALSE;
		SetTimerInterval(0);
		ShowPointer();
		gApplies = FALSE;
		if (gEmptyShape != NULL)
		{
			DestroyCursor(gEmptyShape);
			gEmptyShape = NULL;
		}
		return;
	}

	if (!gCrashFilterSet)
	{
		SetUnhandledExceptionFilter(RestoreOnCrash);
		gCrashFilterSet = TRUE;
	}
	if (!gEnabled)
	{
		gEnabled = TRUE;
		gApplies = FALSE;
		gLastConditionTick = 0;
		SetTimerInterval(IDLE_INTERVAL_MS);
	}
	gLastConditionTick = 0;   // Look at the conditions again on the next tick.
	Tick();
}

void CursorHideRecover(void)
{
	wchar_t Fake[MAX_PATH];
	if (!FakePointerPath(Fake, _countof(Fake)) && ArrowIsEmpty())
	{
		SystemParametersInfoW(SPI_SETCURSORS, 0, NULL, 0);
		TvLog(L"The pointer was still hidden from an earlier run that ended badly; it is back.");
	}
}

void CursorHideDescribe(BOOL Enabled, BOOL OnlyInXboxMode, wchar_t* Text, size_t TextCount)
{
	int GamepadCursor = GamepadCursorState();
	swprintf_s(Text, TextCount, L"hiding %s; Xbox Mode %s%s; Gamepad Cursor %s",
		Enabled ? L"switched on" : L"switched off",
		!XboxModeAvailable() ? L"unavailable" : XboxModeQuery() ? L"on" : L"off",
		OnlyInXboxMode ? L"" : L" (not required)",
		GamepadCursor == 1 ? L"on" : GamepadCursor == 0 ? L"off" : L"not reported, taken as off");
}
