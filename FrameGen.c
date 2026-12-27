// FrameGen.c
// CouchSwitch - Lossless Scaling's shortcut from the Game Bar widget, and per-display
// FPS and HDR settings (second half of this file). See FrameGen.h.
//
// Lossless Scaling scales the window in front, and adds generated frames, when its
// keyboard shortcut is pressed, and stops when it is pressed again. It has no command
// line or other way in. So the widget's row has this app press that shortcut:
//
//   - The shortcut is read from Lossless Scaling's own settings file each time, so it
//     follows whatever the user chose there.
//   - Lossless Scaling acts on the window that is in front at that moment. On the desktop
//     that can be Game Bar itself while its overlay is open; then the press waits until
//     Game Bar has gone and the game is in front again. (In Xbox Mode Game Bar does not
//     become the window in front, and neither did it on the desktop when this was tested:
//     the press goes out at once.)
//   - Lossless Scaling listens with a low-level keyboard hook, so it takes the keys this
//     app sends even when it runs with administrator rights and this app does not
//     (measured on Windows 11 build 26300). It wants exactly the modifier keys of its
//     shortcut, no more and no fewer.
//   - While it scales, Lossless Scaling has a window of the class "LosslessScaling" that
//     covers the screen, also while another window is in front for a moment. That window
//     tells the widget whether scaling is on.

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#pragma warning(disable:4820)   // padding in structures

#include <Windows.h>
#include <TlHelp32.h>
#include <shellapi.h>
#include <shlobj.h>
#include <dwmapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "FrameGen.h"
#include "Tv.h"
#include "Display.h"
#include "Stream.h"

#pragma comment(lib, "dwmapi.lib")

#define LS_PROCESS_NAME    L"LosslessScaling.exe"
#define LS_SETTINGS_FOLDER L"Lossless Scaling"
#define LS_SETTINGS_FILE   L"Settings.xml"
#define LS_OVERLAY_CLASS   L"LosslessScaling"

#define WAIT_FOR_GAME_BAR_MS  60000   // How long a press waits for Game Bar to close.
#define WAIT_POLL_MS            100
#define SETTLE_MS               400   // After Game Bar has gone: let the game take the foreground.
#define KEY_HOLD_MS              40
#define WAIT_FOR_SCALING_MS    3000   // After a press: how long to wait for scaling to start or stop.

#define LS_TARGET_TAG        "LSFG3Target"
#define LS_HDR_KEEP          (-1)   // 0 and 1 force HDR off and on respectively.
#define LS_WINDOW_CLASS      L"HwndWrapper[LosslessScaling"   // How the class of its main window starts...
#define LS_WINDOW_TITLE      L"Lossless Scaling"              // ...and its title.
#define LS_EXIT_WAIT_MS        5000   // How long an ended Lossless Scaling may take to be gone.
#define LS_WINDOW_WAIT_MS     20000   // How long a started one may take to make its window.
#define LS_WATCH_MS            6000   // How long after that Xbox Mode may still put the window on screen.
#define LS_UNSEEN_HIDE_MS       300
#define LS_MAX_HIDES              5
#define LS_HIDE_WAIT_MS         500   // Let the other UI thread handle an asynchronous request.
#define ELEVATED_WAIT_MS      60000

// A key no keyboard has. Pressed while Alt or Win is still held, it keeps their release
// from opening the window's menu or the Start menu: the key they were held with is
// swallowed by Lossless Scaling, so to Windows they would look pressed on their own.
#define VK_MASK 0xE8

#define MOD_NAMES 4
#define MAX_SETTINGS_BYTES (1024 * 1024)

typedef struct _HOTKEY
{
	WORD Key;                 // Virtual-key code.
	UINT Modifiers;           // MOD_CONTROL, MOD_SHIFT, MOD_ALT, MOD_WIN.
	wchar_t Name[64];         // "Ctrl+Alt+S", for the log.
} HOTKEY;

// Defined in Main.c: TRUE for Game Bar's processes and this app's widget.
extern BOOL IsGameBarProcessId(unsigned long ProcessId);

static volatile LONG gPending = 0;    // A request is waiting for Game Bar to close.
static volatile LONG gCancel = 0;     // ...and has been taken back.
static volatile LONG gSequence = 0;
static volatile LONG gResult = FRAMEGEN_SENT;
static HWND gNotify = NULL;
static UINT gNotifyMessage = 0;

static char* ReadSettings(const wchar_t* Path, DWORD* SizeOut);
static HWND LsMainWindow(void);
static BOOL LsNeedsAdmin(DWORD Pid);
static int RunFrameGenElevated(const wchar_t* Arguments);
static void RetargetText(const char* Xml, DWORD Target, char* Out, int* Profiles, int* Differing, double* OldValue);

// ---- test hooks ---------------------------------------------------------------
// COUCHSWITCH_TEST_LS names a folder that stands in for Lossless Scaling: Settings.xml in
// it is read instead of the real one, "state.txt" (1, 2 or 3) says whether it is stopped,
// not scaling or scaling, a file "gamebar" counts as Game Bar being in front, and no key
// is pressed: a press flips state.txt between 2 and 3 instead.

static BOOL TestFolder(wchar_t* Path, size_t PathCount)
{
	DWORD Length = GetEnvironmentVariableW(L"COUCHSWITCH_TEST_LS", Path, (DWORD)PathCount);
	return(Length > 0 && Length < PathCount);
}

static BOOL TestFile(const wchar_t* Name, wchar_t* Path, size_t PathCount)
{
	wchar_t Folder[MAX_PATH];
	return(TestFolder(Folder, _countof(Folder)) && swprintf_s(Path, PathCount, L"%s\\%s", Folder, Name) >= 0);
}

// ---- Lossless Scaling: installed, running, reachable ------------------------------

static BOOL SettingsPath(wchar_t* Path, size_t PathCount)
{
	if (TestFile(LS_SETTINGS_FILE, Path, PathCount))
	{
		return(TRUE);
	}
	wchar_t Local[MAX_PATH];
	DWORD Length = GetEnvironmentVariableW(L"LOCALAPPDATA", Local, _countof(Local));
	return(Length > 0 && Length < _countof(Local) &&
		swprintf_s(Path, PathCount, L"%s\\%s\\%s", Local, LS_SETTINGS_FOLDER, LS_SETTINGS_FILE) >= 0);
}

static DWORD FindProcess(const wchar_t* Name)
{
	DWORD Found = 0;
	HANDLE Snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (Snapshot == INVALID_HANDLE_VALUE)
	{
		return(0);
	}
	PROCESSENTRY32W Entry = { sizeof(Entry) };
	if (Process32FirstW(Snapshot, &Entry))
	{
		do
		{
			if (_wcsicmp(Entry.szExeFile, Name) == 0)
			{
				Found = Entry.th32ProcessID;
				break;
			}
		} while (Process32NextW(Snapshot, &Entry));
	}
	CloseHandle(Snapshot);
	return(Found);
}

// The widget and shortcut worker can ask concurrently. Only cache a verified
// process we can wait on. An exit invalidates the handle, even with PID reuse.
static DWORD RunningLsId(void)
{
	static SRWLOCK Lock = SRWLOCK_INIT;
	static HANDLE Process = NULL;
	static DWORD Id = 0;
	AcquireSRWLockExclusive(&Lock);
	if (Process != NULL && WaitForSingleObject(Process, 0) != WAIT_TIMEOUT)
	{
		CloseHandle(Process);
		Process = NULL;
	}
	if (Process == NULL)
	{
		Id = FindProcess(LS_PROCESS_NAME);
		if (Id != 0)
		{
			Process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, Id);
			if (Process != NULL)
			{
				wchar_t Path[MAX_PATH * 2];
				DWORD Length = _countof(Path);
				if (!QueryFullProcessImageNameW(Process, 0, Path, &Length) ||
					_wcsicmp(wcsrchr(Path, L'\\') ? wcsrchr(Path, L'\\') + 1 : Path, LS_PROCESS_NAME) != 0)
				{
					CloseHandle(Process);
					Process = NULL;
					Id = 0;
				}
			}
		}
	}
	DWORD Result = Id;
	ReleaseSRWLockExclusive(&Lock);
	return(Result);
}

// TRUE while Lossless Scaling has its scaling window up.
static BOOL Scaling(DWORD LosslessScalingId)
{
	for (HWND Window = FindWindowExW(NULL, NULL, LS_OVERLAY_CLASS, NULL); Window != NULL;
		Window = FindWindowExW(NULL, Window, LS_OVERLAY_CLASS, NULL))
	{
		DWORD ProcessId = 0;
		if (GetWindowThreadProcessId(Window, &ProcessId) != 0 && ProcessId == LosslessScalingId)
		{
			return(TRUE);
		}
	}
	return(FALSE);
}

static int StateNow(void)
{
	wchar_t Path[MAX_PATH];
	if (!SettingsPath(Path, _countof(Path)) || GetFileAttributesW(Path) == INVALID_FILE_ATTRIBUTES)
	{
		return(FRAMEGEN_NONE);
	}
	if (TestFile(L"state.txt", Path, _countof(Path)))
	{
		char Text[8] = { 0 };
		DWORD Read = 0;
		HANDLE File = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
		if (File == INVALID_HANDLE_VALUE)
		{
			return(FRAMEGEN_OFF);
		}
		ReadFile(File, Text, sizeof(Text) - 1, &Read, NULL);
		CloseHandle(File);
		int State = atoi(Text);
		return(State >= FRAMEGEN_STOPPED && State <= FRAMEGEN_ON ? State : FRAMEGEN_OFF);
	}
	DWORD ProcessId = RunningLsId();
	if (ProcessId == 0)
	{
		return(FRAMEGEN_STOPPED);
	}
	return(Scaling(ProcessId) ? FRAMEGEN_ON : FRAMEGEN_OFF);
}

int FrameGenState(void)
{
	return(gPending ? FRAMEGEN_WAITING : StateNow());
}

void FrameGenGetReport(FRAMEGEN_REPORT* Report)
{
	Report->State = FrameGenState();
	Report->Sequence = gSequence;
	Report->Result = gResult;
}

// ---- the shortcut, from Lossless Scaling's settings ------------------------------

// The names are those of WPF's Key type, which is what the settings file holds.
static const struct { const char* Name; WORD Key; } gKeyNames[] = {
	{ "Back", VK_BACK }, { "Tab", VK_TAB }, { "Return", VK_RETURN }, { "Enter", VK_RETURN },
	{ "Pause", VK_PAUSE }, { "Capital", VK_CAPITAL }, { "CapsLock", VK_CAPITAL },
	{ "Escape", VK_ESCAPE }, { "Space", VK_SPACE },
	{ "Prior", VK_PRIOR }, { "PageUp", VK_PRIOR }, { "Next", VK_NEXT }, { "PageDown", VK_NEXT },
	{ "End", VK_END }, { "Home", VK_HOME },
	{ "Left", VK_LEFT }, { "Up", VK_UP }, { "Right", VK_RIGHT }, { "Down", VK_DOWN },
	{ "Snapshot", VK_SNAPSHOT }, { "PrintScreen", VK_SNAPSHOT },
	{ "Insert", VK_INSERT }, { "Delete", VK_DELETE },
	{ "Multiply", VK_MULTIPLY }, { "Add", VK_ADD }, { "Subtract", VK_SUBTRACT },
	{ "Decimal", VK_DECIMAL }, { "Divide", VK_DIVIDE },
	{ "NumLock", VK_NUMLOCK }, { "Scroll", VK_SCROLL },
	{ "Oem1", VK_OEM_1 }, { "OemSemicolon", VK_OEM_1 }, { "OemPlus", VK_OEM_PLUS },
	{ "OemComma", VK_OEM_COMMA }, { "OemMinus", VK_OEM_MINUS }, { "OemPeriod", VK_OEM_PERIOD },
	{ "Oem2", VK_OEM_2 }, { "OemQuestion", VK_OEM_2 }, { "Oem3", VK_OEM_3 }, { "OemTilde", VK_OEM_3 },
	{ "Oem4", VK_OEM_4 }, { "OemOpenBrackets", VK_OEM_4 }, { "Oem5", VK_OEM_5 }, { "OemPipe", VK_OEM_5 },
	{ "Oem6", VK_OEM_6 }, { "OemCloseBrackets", VK_OEM_6 }, { "Oem7", VK_OEM_7 }, { "OemQuotes", VK_OEM_7 },
	{ "Oem102", VK_OEM_102 }, { "OemBackslash", VK_OEM_102 },
};

static WORD KeyFromName(const char* Name)
{
	size_t Length = strlen(Name);
	if (Length == 1 && Name[0] >= 'A' && Name[0] <= 'Z')
	{
		return((WORD)Name[0]);
	}
	if (Length == 2 && Name[0] == 'D' && Name[1] >= '0' && Name[1] <= '9')
	{
		return((WORD)Name[1]);
	}
	if (Length == 7 && strncmp(Name, "NumPad", 6) == 0 && Name[6] >= '0' && Name[6] <= '9')
	{
		return((WORD)(VK_NUMPAD0 + (Name[6] - '0')));
	}
	if ((Length == 2 || Length == 3) && Name[0] == 'F' && Name[1] >= '1' && Name[1] <= '9')
	{
		int Number = atoi(Name + 1);
		if (Number >= 1 && Number <= 24 && (Length == 2 || (Name[2] >= '0' && Name[2] <= '9')))
		{
			return((WORD)(VK_F1 + Number - 1));
		}
	}
	for (size_t i = 0; i < _countof(gKeyNames); i++)
	{
		if (strcmp(Name, gKeyNames[i].Name) == 0)
		{
			return(gKeyNames[i].Key);
		}
	}
	return(0);
}

// Copies what stands between <Tag> and </Tag> (the first time it occurs). FALSE if it is
// not there or does not fit.
static BOOL XmlValue(const char* Xml, const char* Tag, char* Value, size_t ValueCount)
{
	char Open[64], Close[64];
	if (sprintf_s(Open, sizeof(Open), "<%s>", Tag) < 0 || sprintf_s(Close, sizeof(Close), "</%s>", Tag) < 0)
	{
		return(FALSE);
	}
	const char* Start = strstr(Xml, Open);
	if (Start == NULL)
	{
		return(FALSE);
	}
	Start += strlen(Open);
	const char* End = strstr(Start, Close);
	if (End == NULL || (size_t)(End - Start) >= ValueCount)
	{
		return(FALSE);
	}
	memcpy(Value, Start, (size_t)(End - Start));
	Value[End - Start] = '\0';
	return(TRUE);
}

static BOOL ReadHotkey(HOTKEY* Hotkey)
{
	wchar_t Path[MAX_PATH];
	ZeroMemory(Hotkey, sizeof(*Hotkey));
	if (!SettingsPath(Path, _countof(Path)))
	{
		return(FALSE);
	}
	DWORD Size = 0;
	char* Xml = ReadSettings(Path, &Size);
	if (Xml == NULL)
	{
		return(FALSE);
	}

	// What Lossless Scaling uses when the file does not say: Ctrl+Alt+S.
	char KeyName[32] = "S";
	char Modifiers[64] = "Control Alt";
	XmlValue(Xml, "Hotkey", KeyName, sizeof(KeyName));
	XmlValue(Xml, "HotkeyModifierKeys", Modifiers, sizeof(Modifiers));
	free(Xml);

	Hotkey->Key = KeyFromName(KeyName);
	// A set of names (None, Alt, Control, Shift, Windows) with spaces or commas between.
	static const struct { const char* Name; UINT Flag; const wchar_t* Shown; } Names[MOD_NAMES] = {
		{ "Control", MOD_CONTROL, L"Ctrl+" }, { "Shift", MOD_SHIFT, L"Shift+" },
		{ "Alt", MOD_ALT, L"Alt+" }, { "Windows", MOD_WIN, L"Win+" } };
	char* Context = NULL;
	for (char* Token = strtok_s(Modifiers, " ,", &Context); Token != NULL; Token = strtok_s(NULL, " ,", &Context))
	{
		BOOL Known = strcmp(Token, "None") == 0;
		for (int i = 0; i < MOD_NAMES; i++)
		{
			if (strcmp(Token, Names[i].Name) == 0)
			{
				Hotkey->Modifiers |= Names[i].Flag;
				Known = TRUE;
			}
		}
		if (!Known)
		{
			Hotkey->Key = 0;   // A modifier this app does not know: do not send half a shortcut.
		}
	}
	for (int i = 0; i < MOD_NAMES; i++)
	{
		if (Hotkey->Modifiers & Names[i].Flag)
		{
			wcscat_s(Hotkey->Name, _countof(Hotkey->Name), Names[i].Shown);
		}
	}
	wchar_t Wide[32] = { 0 };
	MultiByteToWideChar(CP_UTF8, 0, KeyName, -1, Wide, _countof(Wide) - 1);
	wcscat_s(Hotkey->Name, _countof(Hotkey->Name), Wide);
	return(Hotkey->Key != 0);
}

// ---- pressing it ------------------------------------------------------------------

static void ForegroundName(wchar_t* Name, size_t NameCount)
{
	wcscpy_s(Name, NameCount, L"no window");
	DWORD ProcessId = 0;
	HWND Window = GetForegroundWindow();
	if (Window == NULL || GetWindowThreadProcessId(Window, &ProcessId) == 0)
	{
		return;
	}
	wcscpy_s(Name, NameCount, L"a program that cannot be named");
	HANDLE Process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, ProcessId);
	if (Process != NULL)
	{
		wchar_t Path[MAX_PATH];
		DWORD Length = _countof(Path);
		if (QueryFullProcessImageNameW(Process, 0, Path, &Length))
		{
			const wchar_t* Slash = wcsrchr(Path, L'\\');
			wcsncpy_s(Name, NameCount, Slash ? Slash + 1 : Path, _TRUNCATE);
		}
		CloseHandle(Process);
	}
}

static void KeyEvent(INPUT* Input, WORD Key, BOOL Up)
{
	// Keys that share a scan code with a key of the numeric pad or the main block.
	static const WORD Extended[] = { VK_PRIOR, VK_NEXT, VK_END, VK_HOME, VK_LEFT, VK_UP, VK_RIGHT, VK_DOWN,
		VK_INSERT, VK_DELETE, VK_DIVIDE, VK_NUMLOCK, VK_SNAPSHOT, VK_LWIN };
	ZeroMemory(Input, sizeof(*Input));
	Input->type = INPUT_KEYBOARD;
	Input->ki.wVk = Key;
	Input->ki.wScan = (WORD)MapVirtualKeyW(Key, MAPVK_VK_TO_VSC);
	Input->ki.dwFlags = Up ? KEYEVENTF_KEYUP : 0;
	for (size_t i = 0; i < _countof(Extended); i++)
	{
		if (Key == Extended[i])
		{
			Input->ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
		}
	}
}

static int PressHotkey(const HOTKEY* Hotkey)
{
	// The left-hand modifier keys, as a keyboard sends them: Lossless Scaling asks for the
	// left and right keys by name.
	static const struct { UINT Flag; WORD Key; } Modifiers[MOD_NAMES] = {
		{ MOD_CONTROL, VK_LCONTROL }, { MOD_SHIFT, VK_LSHIFT }, { MOD_ALT, VK_LMENU }, { MOD_WIN, VK_LWIN } };
	INPUT Down[MOD_NAMES + 1];
	INPUT Up[MOD_NAMES + 3];
	UINT DownCount = 0, UpCount = 0;

	for (int i = 0; i < MOD_NAMES; i++)
	{
		if (Hotkey->Modifiers & Modifiers[i].Flag)
		{
			KeyEvent(&Down[DownCount++], Modifiers[i].Key, FALSE);
		}
	}
	KeyEvent(&Down[DownCount++], Hotkey->Key, FALSE);

	KeyEvent(&Up[UpCount++], Hotkey->Key, TRUE);
	if (Hotkey->Modifiers & (MOD_ALT | MOD_WIN))
	{
		KeyEvent(&Up[UpCount++], VK_MASK, FALSE);
		KeyEvent(&Up[UpCount++], VK_MASK, TRUE);
	}
	for (int i = MOD_NAMES - 1; i >= 0; i--)
	{
		if (Hotkey->Modifiers & Modifiers[i].Flag)
		{
			KeyEvent(&Up[UpCount++], Modifiers[i].Key, TRUE);
		}
	}

	// Down and up are sent apart: a key pressed and released within the same instant is
	// missed by some programs.
	UINT Sent = SendInput(DownCount, Down, sizeof(INPUT));
	Sleep(KEY_HOLD_MS);
	Sent += SendInput(UpCount, Up, sizeof(INPUT));
	return(Sent == DownCount + UpCount ? FRAMEGEN_SENT : FRAMEGEN_ERR_INPUT);
}

int FrameGenSendNow(void)
{
	int State = StateNow();
	if (State == FRAMEGEN_NONE || State == FRAMEGEN_STOPPED)
	{
		TvLog(L"Frame generation: Lossless Scaling is not %s; nothing sent.", State == FRAMEGEN_NONE ? L"installed" : L"running");
		return(FRAMEGEN_ERR_STOPPED);
	}
	HOTKEY Hotkey;
	if (!ReadHotkey(&Hotkey))
	{
		TvLog(L"Frame generation: could not read Lossless Scaling's shortcut from its settings%s%s; nothing sent.",
			Hotkey.Name[0] ? L": " : L"", Hotkey.Name);
		return(FRAMEGEN_ERR_HOTKEY);
	}
	wchar_t Front[MAX_PATH];
	ForegroundName(Front, _countof(Front));
	wchar_t Test[MAX_PATH];
	if (TestFile(L"state.txt", Test, _countof(Test)))
	{
		TvLog(L"Test mode: would send %s to Lossless Scaling (in front: %s).", Hotkey.Name, Front);
		HANDLE File = CreateFileW(Test, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
		if (File != INVALID_HANDLE_VALUE)
		{
			DWORD Written = 0;
			WriteFile(File, State == FRAMEGEN_ON ? "2" : "3", 1, &Written, NULL);
			CloseHandle(File);
		}
		return(FRAMEGEN_SENT);
	}
	int Result = PressHotkey(&Hotkey);
	if (Result != FRAMEGEN_SENT)
	{
		TvLog(L"Frame generation: Windows did not take %s (error %lu).", Hotkey.Name, GetLastError());
		return(Result);
	}
	// Lossless Scaling takes a moment to start or stop. Wait for it, so that the log and
	// the widget say what came of the press.
	ULONGLONG Deadline = GetTickCount64() + WAIT_FOR_SCALING_MS;
	int After = State;
	while (After == State && GetTickCount64() < Deadline)
	{
		Sleep(WAIT_POLL_MS);
		After = StateNow();
	}
	TvLog(L"Frame generation: sent %s to Lossless Scaling (in front: %s). %s", Hotkey.Name, Front,
		After == State ? L"Nothing changed within three seconds." :
		After == FRAMEGEN_ON ? L"It is scaling now." :
		After == FRAMEGEN_OFF ? L"It has stopped scaling." : L"It is no longer running.");
	return(After == State ? FRAMEGEN_NO_CHANGE : FRAMEGEN_SENT);
}

// ---- the widget's row -------------------------------------------------------------

// TRUE while Game Bar (or this app) is the window in front, or no window is.
static BOOL GameBarInFront(void)
{
	static DWORD LastProcessId = 0;
	static BOOL LastAnswer = FALSE;
	wchar_t Flag[MAX_PATH];
	if (TestFile(L"gamebar", Flag, _countof(Flag)))
	{
		return(GetFileAttributesW(Flag) != INVALID_FILE_ATTRIBUTES);
	}
	DWORD ProcessId = 0;
	HWND Window = GetForegroundWindow();
	if (Window == NULL || GetWindowThreadProcessId(Window, &ProcessId) == 0 || ProcessId == 0)
	{
		return(TRUE);   // Between two windows: wait for the next one.
	}
	if (ProcessId != LastProcessId)
	{
		// Asked once for each process: the answer takes a walk through the process list.
		LastProcessId = ProcessId;
		LastAnswer = ProcessId == GetCurrentProcessId() || IsGameBarProcessId(ProcessId);
	}
	return(LastAnswer);
}

static DWORD WINAPI RequestThread(LPVOID Parameter)
{
	UNREFERENCED_PARAMETER(Parameter);
	ULONGLONG Deadline = GetTickCount64() + WAIT_FOR_GAME_BAR_MS;
	BOOL Waited = FALSE;
	int Result;

	for (;;)
	{
		if (gCancel)
		{
			TvLog(L"Frame generation: the request was taken back.");
			Result = FRAMEGEN_CANCELLED;
			break;
		}
		if (!GameBarInFront())
		{
			if (Waited)
			{
				// Game Bar has just closed: give the game a moment to be in front for good.
				Sleep(SETTLE_MS);
				Waited = FALSE;
				continue;
			}
			Result = FrameGenSendNow();
			break;
		}
		if (GetTickCount64() >= Deadline)
		{
			TvLog(L"Frame generation: Game Bar stayed in front for a minute; the request was dropped.");
			Result = FRAMEGEN_ERR_TIMEOUT;
			break;
		}
		Waited = TRUE;
		Sleep(WAIT_POLL_MS);
	}

	InterlockedExchange(&gResult, Result);
	InterlockedIncrement(&gSequence);
	InterlockedExchange(&gPending, 0);
	if (gNotify != NULL)
	{
		PostMessageW(gNotify, gNotifyMessage, 0, 0);
	}
	return(0);
}

void FrameGenRequest(HWND Notify, UINT Message)
{
	gNotify = Notify;
	gNotifyMessage = Message;
	if (InterlockedCompareExchange(&gPending, 1, 0) != 0)
	{
		// Pressed again while the first press still waits: take it back.
		InterlockedExchange(&gCancel, 1);
		return;
	}
	InterlockedExchange(&gCancel, 0);
	HANDLE Thread = CreateThread(NULL, 0, RequestThread, NULL, 0, NULL);
	if (Thread == NULL)
	{
		InterlockedExchange(&gResult, FRAMEGEN_ERR_INPUT);
		InterlockedIncrement(&gSequence);
		InterlockedExchange(&gPending, 0);
		return;
	}
	CloseHandle(Thread);
}

void FrameGenDescribe(wchar_t* Text, size_t TextCount)
{
	static const wchar_t* const States[] = {
		L"Lossless Scaling is not installed (no settings file)",
		L"Lossless Scaling is installed but not running",
		L"Lossless Scaling is running and not scaling",
		L"Lossless Scaling is running and scaling a window",
		L"a request is waiting for Game Bar to close" };
	int State = FrameGenState();
	HOTKEY Hotkey;
	BOOL Known = ReadHotkey(&Hotkey);
	wchar_t Front[MAX_PATH];
	ForegroundName(Front, _countof(Front));
	if (State == FRAMEGEN_NONE)
	{
		swprintf_s(Text, TextCount, L"%s", States[State]);
		return;
	}
	// The target frame rate of its profiles: the first one, and whether the rest agree.
	wchar_t Target[64] = L"not found";
	const wchar_t* Hdr = L"not found";
	wchar_t Path[MAX_PATH];
	DWORD Size = 0;
	char* Xml = SettingsPath(Path, _countof(Path)) ? ReadSettings(Path, &Size) : NULL;
	if (Xml != NULL)
	{
		int Profiles = 0, Differing = 0;
		double First = 0, Other = 0;
		RetargetText(Xml, 0, NULL, &Profiles, &Differing, &First);
		if (Profiles > 0)
		{
			RetargetText(Xml, (DWORD)(First + 0.5), NULL, &Profiles, &Differing, &Other);
			swprintf_s(Target, _countof(Target), L"%.0f in %d profile%s%s", First, Profiles, Profiles == 1 ? L"" : L"s",
				Differing > 0 ? L", not the same in all" : L"");
		}
		BOOL On = strstr(Xml, "<HdrSupport>true</HdrSupport>") != NULL;
		BOOL Off = strstr(Xml, "<HdrSupport>false</HdrSupport>") != NULL;
		if (On || Off) Hdr = On && Off ? L"mixed" : On ? L"on" : L"off";
		free(Xml);
	}
	swprintf_s(Text, TextCount, L"%s; its shortcut: %s%s; target frame rate: %s; HDR: %s; in front: %s%s",
		States[State], Hotkey.Name[0] ? Hotkey.Name : L"not found",
		Known ? L"" : L" (a key this app cannot send)", Target, Hdr,
		Front, GameBarInFront() ? L" (Game Bar or no window: a press would wait)" : L"");
	wchar_t Test[MAX_PATH];
	if (!TestFolder(Test, _countof(Test)) && State != FRAMEGEN_STOPPED)
	{
		HWND Window = LsMainWindow();
		DWORD Pid = 0;
		if (Window) GetWindowThreadProcessId(Window, &Pid);
		wchar_t Details[128];
		swprintf_s(Details, _countof(Details), L"; LS panel: %s%s%s (PID %lu)%s",
			!Window ? L"not found" : !IsWindowVisible(Window) ? L"hidden" :
			IsIconic(Window) ? L"minimized" : L"visible",
			Window && IsZoomed(Window) ? L", maximized" : L"",
			Window && Window == GetForegroundWindow() ? L", foreground" : L"",
			Pid, LsNeedsAdmin(Pid) ? L", elevated above helper" : L"");
		if (wcslen(Text) + wcslen(Details) < TextCount) wcscat_s(Text, TextCount, Details);
	}
}

// ---- the target frame rate follows the screen --------------------------------------

// Reads the whole settings file. The caller frees it. NULL if it is not there.
static char* ReadSettings(const wchar_t* Path, DWORD* SizeOut)
{
	HANDLE File = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (File == INVALID_HANDLE_VALUE)
	{
		return(NULL);
	}
	DWORD Size = GetFileSize(File, NULL);
	char* Text = (Size == INVALID_FILE_SIZE || Size == 0 || Size > MAX_SETTINGS_BYTES) ? NULL : malloc((size_t)Size + 1);
	DWORD Read = 0;
	if (Text != NULL && (!ReadFile(File, Text, Size, &Read, NULL) || Read != Size))
	{
		free(Text);
		Text = NULL;
	}
	CloseHandle(File);
	if (Text != NULL)
	{
		Text[Size] = '\0';
		*SizeOut = Size;
	}
	return(Text);
}

// Goes through every <LSFG3Target> of the settings (one for each profile). Counts them
// and those that differ from Target, notes the first value that differs, and with Out set
// writes the text with every one of them replaced by Target. Out must hold the old text
// plus 16 bytes for each profile.
static void RetargetText(const char* Xml, DWORD Target, char* Out, int* Profiles, int* Differing, double* OldValue)
{
	static const char Open[] = "<" LS_TARGET_TAG ">";
	static const char Close[] = "</" LS_TARGET_TAG ">";
	const char* From = Xml;
	*Profiles = 0;
	*Differing = 0;
	*OldValue = 0;
	for (;;)
	{
		const char* Start = strstr(From, Open);
		const char* End = Start ? strstr(Start, Close) : NULL;
		if (Start == NULL || End == NULL)
		{
			break;
		}
		Start += sizeof(Open) - 1;
		double Value = atof(Start);
		(*Profiles)++;
		if (Value < (double)Target - 0.5 || Value > (double)Target + 0.5)
		{
			if (*Differing == 0)
			{
				*OldValue = Value;
			}
			(*Differing)++;
		}
		if (Out != NULL)
		{
			memcpy(Out, From, (size_t)(Start - From));
			Out += Start - From;
			Out += sprintf_s(Out, 16, "%lu", Target);
		}
		From = End;
	}
	if (Out != NULL)
	{
		strcpy_s(Out, strlen(From) + 1, From);
	}
}

// Edit only profile values in the UTF-8 file written by LS. Keep the surrounding
// bytes (including other HDR settings) intact. A profile can omit the default.
// First pass counts changes, second pass writes at most one extra tag per change.
static int UpdateHdr(const char* Xml, int Hdr, char* Out)
{
	const char* Tag = Hdr ? "<HdrSupport>true</HdrSupport>" : "<HdrSupport>false</HdrSupport>";
	const char* From = Xml;
	const char* Profile = Xml;
	int Changes = 0;
	while ((Profile = strstr(Profile, "<Profile>")) != NULL)
	{
		Profile += strlen("<Profile>");
		const char* End = strstr(Profile, "</Profile>");
		if (!End) return(-1);
		const char* Start = strstr(Profile, "<HdrSupport>");
		const char* Next = End;
		Profile = End + strlen("</Profile>");
		if (!Start || Start >= End)
		{
			Start = End;
		}
		else
		{
			Next = strchr(Start + strlen("<HdrSupport>"), '<');
			if (!Next || Next >= End || strncmp(Next, "</HdrSupport>", strlen("</HdrSupport>"))) return(-1);
			Next += strlen("</HdrSupport>");
			if (strncmp(Start, Tag, strlen(Tag)) == 0) continue;
		}
		Changes++;
		if (Out)
		{
			memcpy(Out, From, (size_t)(Start - From));
			Out += Start - From;
			memcpy(Out, Tag, strlen(Tag));
			Out += strlen(Tag);
		}
		From = Next;
	}
	if (Out) memcpy(Out, From, strlen(From) + 1);
	return(Changes);
}

// Writes the settings with the new target: the file as it was is kept next to it, and the
// new one is put in place whole, so that Lossless Scaling never finds half a file.
static BOOL WriteSettings(const wchar_t* Path, const char* Text)
{
	wchar_t Backup[MAX_PATH], Temp[MAX_PATH];
	if (swprintf_s(Backup, _countof(Backup), L"%s.couchswitch.bak", Path) < 0 ||
		swprintf_s(Temp, _countof(Temp), L"%s.couchswitch.tmp", Path) < 0)
	{
		return(FALSE);
	}
	CopyFileW(Path, Backup, FALSE);
	HANDLE File = CreateFileW(Temp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (File == INVALID_HANDLE_VALUE)
	{
		return(FALSE);
	}
	DWORD Length = (DWORD)strlen(Text);
	DWORD Written = 0;
	BOOL Ok = WriteFile(File, Text, Length, &Written, NULL) && Written == Length;
	CloseHandle(File);
	if (!Ok || !MoveFileExW(Temp, Path, MOVEFILE_REPLACE_EXISTING))
	{
		DeleteFileW(Temp);
		return(FALSE);
	}
	return(TRUE);
}

// Lossless Scaling's main window, whichever of its processes owns it: started without
// administrator rights it may start itself again with them.
static BOOL CALLBACK FindLsWindowProc(HWND Window, LPARAM Parameter)
{
	wchar_t Text[128];
	if (GetClassNameW(Window, Text, _countof(Text)) == 0 || wcsncmp(Text, LS_WINDOW_CLASS, wcslen(LS_WINDOW_CLASS)) != 0 ||
		GetWindowTextW(Window, Text, _countof(Text)) == 0 || wcsncmp(Text, LS_WINDOW_TITLE, wcslen(LS_WINDOW_TITLE)) != 0)
	{
		return(TRUE);
	}
	DWORD Pid = 0;
	if (!GetWindowThreadProcessId(Window, &Pid) || !Pid || Pid != RunningLsId()) return(TRUE);
	*(HWND*)Parameter = Window;
	return(FALSE);
}

static HWND LsMainWindow(void)
{
	HWND Window = NULL;
	EnumWindows(FindLsWindowProc, (LPARAM)&Window);
	return(Window);
}

// A process may be allowed to restart LS but unable to manage its
// elevated window. Read only the elevation flag, before restarting it.
static BOOL LsNeedsAdmin(DWORD Pid)
{
	if (!Pid || IsUserAnAdmin()) return(FALSE);
	HANDLE Process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, Pid);
	if (!Process) return(FALSE);
	TOKEN_ELEVATION Level = { 0 };
	DWORD Size = 0;
	HANDLE Token;
	if (OpenProcessToken(Process, TOKEN_QUERY, &Token))
	{
		GetTokenInformation(Token, TokenElevation, &Level, sizeof(Level), &Size);
		CloseHandle(Token);
	}
	CloseHandle(Process);
	return(Level.TokenIsElevated != 0);
}

// TRUE while the taskbar is on screen: on the desktop it is, in Xbox Mode it is not.
static BOOL TaskbarShown(void)
{
	HWND Taskbar = FindWindowW(L"Shell_TrayWnd", NULL);
	if (Taskbar == NULL || !IsWindowVisible(Taskbar))
	{
		return(FALSE);
	}
	int Cloaked = 0;
	DwmGetWindowAttribute(Taskbar, DWMWA_CLOAKED, &Cloaked, sizeof(Cloaked));
	return(Cloaked == 0);
}

// Only the one-shot restart helper runs this watch. Out-of-context callbacks
// run on this thread when it pumps messages, including when LS elevates itself.
static BOOL gLsWindowChanged;
static void CALLBACK LsWindowEvent(HWINEVENTHOOK Hook, DWORD Event, HWND Window,
	LONG Object, LONG Child, DWORD Thread, DWORD Time)
{
	UNREFERENCED_PARAMETER(Hook);
	UNREFERENCED_PARAMETER(Event);
	UNREFERENCED_PARAMETER(Thread);
	UNREFERENCED_PARAMETER(Time);
	if (Object == OBJID_WINDOW && Child == CHILDID_SELF && Window != NULL)
	{
		wchar_t Class[128];
		if (GetClassNameW(Window, Class, _countof(Class)) &&
			wcsncmp(Class, LS_WINDOW_CLASS, wcslen(LS_WINDOW_CLASS)) == 0)
		{
			gLsWindowChanged = TRUE;
		}
	}
}

static void WaitForLsWindow(DWORD Timeout)
{
	ULONGLONG Until = GetTickCount64() + Timeout;
	gLsWindowChanged = FALSE;
	for (;;)
	{
		ULONGLONG Now = GetTickCount64();
		if (Now >= Until || MsgWaitForMultipleObjectsEx(0, NULL, (DWORD)(Until - Now),
			QS_ALLINPUT, MWMO_INPUTAVAILABLE) != WAIT_OBJECT_0) return;
		MSG Message;
		while (PeekMessageW(&Message, NULL, 0, 0, PM_REMOVE))
		{
			TranslateMessage(&Message);
			DispatchMessageW(&Message);
		}
		if (gLsWindowChanged) return;
	}
}

// Only affect the WPF control panel. The rendering overlay is a different
// class and is never minimized or closed. Recheck ownership before each try.
static BOOL HideLsPanel(HWND Window)
{
	ULONGLONG Deadline = GetTickCount64() + LS_HIDE_WAIT_MS;
	int Request = 0;
	do
	{
		if (!IsWindowVisible(Window) || IsIconic(Window)) return(TRUE);
		if (LsMainWindow() != Window || (!XboxModeQuery() && TaskbarShown())) return(FALSE);
		if (Request == 0) ShowWindowAsync(Window, SW_HIDE);
		else if (Request == 3)
			SetWindowPos(Window, NULL, 0, 0, 0, 0, SWP_ASYNCWINDOWPOS | SWP_HIDEWINDOW |
				SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
		else if (Request == 8) ShowWindowAsync(Window, SW_SHOWMINNOACTIVE);
		Request++;
		Sleep(25);
	} while (GetTickCount64() < Deadline);
	return(!IsWindowVisible(Window) || IsIconic(Window));
}

// Manual recovery for a panel already put in front by Xbox Mode. It never
// changes target FPS or restarts LS, and does nothing on the normal desktop.
BOOL FrameGenTray(void)
{
	wchar_t Test[MAX_PATH];
	if (TestFolder(Test, _countof(Test)) || DisplayFakeMode() >= 0 || !XboxModeQuery()) return(FALSE);
	HWND Window = LsMainWindow();
	if (!Window || !IsWindowVisible(Window) || IsIconic(Window)) return(TRUE);
	DWORD Pid = 0;
	GetWindowThreadProcessId(Window, &Pid);
	if (LsNeedsAdmin(Pid))
		return(RunFrameGenElevated(L"--framegen-tray") == 0);
	BOOL Ok = HideLsPanel(Window);
	TvLog(L"Lossless Scaling: panel %s in Xbox Mode.", Ok ? L"put away" : L"still visible");
	return(Ok);
}

// Observe the full startup interval. In Xbox Mode an initial show, an
// app-initiated hide and a second, maximized show can arrive in a burst.
static void KeepInTray(wchar_t* Report, size_t ReportCount)
{
	Report[0] = 0;
	if (!XboxModeQuery() && TaskbarShown()) return;
	HWINEVENTHOOK Hook = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_HIDE, NULL,
		LsWindowEvent, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
	ULONGLONG Deadline = GetTickCount64() + LS_WINDOW_WAIT_MS;
	HWND Window = NULL;
	while (!Window && GetTickCount64() < Deadline)
	{
		Window = LsMainWindow();
		if (!Window) WaitForLsWindow(Hook ? 100 : 30);
	}
	int Shows = 0, Hides = 0, Failed = 0;
	BOOL SeenHidden = FALSE, WasVisible = FALSE;
	ULONGLONG VisibleSince = 0, NextTry = 0;
	Deadline = GetTickCount64() + LS_WATCH_MS;
	while (Window && GetTickCount64() < Deadline)
	{
		ULONGLONG Now = GetTickCount64();
		if (!IsWindow(Window))
		{
			// An LS self-relaunch may replace the first window.
			Window = LsMainWindow();
			if (!Window) break;
			WasVisible = FALSE;
		}
		if (!IsWindowVisible(Window) || IsIconic(Window))
		{
			WasVisible = FALSE;
			SeenHidden = TRUE;
		}
		else
		{
			if (!WasVisible)
			{
				WasVisible = TRUE;
				VisibleSince = Now;
				Shows++;
			}
			if (Now >= NextTry && (SeenHidden || IsZoomed(Window) || Now - VisibleSince >= LS_UNSEEN_HIDE_MS))
			{
				if (!XboxModeQuery() && TaskbarShown()) break;
				if (HideLsPanel(Window))
				{
					WasVisible = FALSE;
					SeenHidden = TRUE;
					if (++Hides >= LS_MAX_HIDES) break;
				}
				else
				{
					Failed++;
					NextTry = GetTickCount64() + 250;
				}
			}
		}
		WaitForLsWindow(WasVisible || !Hook ? 30 : 100);
	}
	if (Hook) UnhookWinEvent(Hook);
	HWND Final = LsMainWindow();
	swprintf_s(Report, ReportCount, L" Xbox Mode LS panel: %d shows, %d put away, %d failed attempts, final state %s (helper %s).",
		Shows, Hides, Failed, !Final ? L"absent" : !IsWindowVisible(Final) ? L"hidden" :
		IsIconic(Final) ? L"minimized" : L"visible", IsUserAnAdmin() ? L"elevated" : L"standard");
}

// Ends the running Lossless Scaling, writes the settings and starts it again. Needs the
// right to end it: FALSE in *Allowed when Windows refuses that (it runs elevated and this
// program does not), and nothing has been touched then.
static int RestartWithTarget(DWORD ProcessId, const wchar_t* Path, const char* NewText, const wchar_t* Change, BOOL* Allowed)
{
	*Allowed = TRUE;
	HANDLE Process = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, ProcessId);
	if (Process == NULL)
	{
		if (GetLastError() == ERROR_ACCESS_DENIED)
		{
			*Allowed = FALSE;
		}
		else
		{
			TvLog(L"Lossless Scaling: could not reach Lossless Scaling to restart it (error %lu).", GetLastError());
		}
		return(FRAMEGEN_TARGET_FAILED);
	}
	wchar_t ExePath[MAX_PATH] = L"";
	wchar_t Folder[MAX_PATH] = L"";
	DWORD Length = _countof(ExePath);
	if (!QueryFullProcessImageNameW(Process, 0, ExePath, &Length))
	{
		ExePath[0] = L'\0';
	}
	BOOL WasScaling = Scaling(ProcessId);

	// By force: on a normal exit it would write its own settings over ours.
	if (!TerminateProcess(Process, 0) || WaitForSingleObject(Process, LS_EXIT_WAIT_MS) != WAIT_OBJECT_0)
	{
		TvLog(L"Lossless Scaling: could not end Lossless Scaling (error %lu); nothing changed.", GetLastError());
		CloseHandle(Process);
		return(FRAMEGEN_TARGET_FAILED);
	}
	CloseHandle(Process);

	BOOL Written = WriteSettings(Path, NewText);
	DWORD WriteError = GetLastError();

	// Started again whether or not the file could be written: it was running before.
	BOOL Started = FALSE;
	if (ExePath[0] != L'\0')
	{
		wcscpy_s(Folder, _countof(Folder), ExePath);
		wchar_t* Slash = wcsrchr(Folder, L'\\');
		if (Slash != NULL)
		{
			*Slash = L'\0';
		}
		SHELLEXECUTEINFOW Launch = { sizeof(Launch) };
		Launch.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
		Launch.lpFile = ExePath;
		Launch.lpParameters = L"-StartMinimized";
		Launch.lpDirectory = Folder;
		Launch.nShow = SW_SHOWMINNOACTIVE;
		if (ShellExecuteExW(&Launch))
		{
			Started = TRUE;
			if (Launch.hProcess != NULL)
			{
				CloseHandle(Launch.hProcess);
			}
		}
	}
	wchar_t Watch[240] = L"";
	if (Started)
	{
		KeepInTray(Watch, _countof(Watch));
	}

	if (!Written)
	{
		TvLog(L"Lossless Scaling: could not write its settings (error %lu); %s.", WriteError,
			Started ? L"it was started again as it was" : L"and it could not be started again");
		return(FRAMEGEN_TARGET_FAILED);
	}
	TvLog(L"Lossless Scaling's %s; %s.%s%s", Change,
		Started ? L"it was restarted to take it up" : L"it was ended but could not be started again",
		WasScaling ? L" It was scaling, which has stopped." : L"", Watch);
	return(Started ? FRAMEGEN_TARGET_SET : FRAMEGEN_TARGET_FAILED);
}

static int RestartWithTargetElevated(const wchar_t* Path, DWORD Target, int Hdr)
{
	wchar_t Arguments[MAX_PATH + 64];
	if (swprintf_s(Arguments, _countof(Arguments), L"--framegen-target-elevated %lu %d %s", Target, Hdr, Path) < 0)
		return(FRAMEGEN_TARGET_FAILED);
	return(RunFrameGenElevated(Arguments));
}

// Run just the one-shot LS helper with the Windows elevation prompt.
static int RunFrameGenElevated(const wchar_t* Arguments)
{
	wchar_t ExePath[MAX_PATH];
	SHELLEXECUTEINFOW Launch = { sizeof(Launch) };
	DWORD ExitCode = FRAMEGEN_TARGET_FAILED;
	DWORD Length = GetModuleFileNameW(NULL, ExePath, _countof(ExePath));
	if (!Length || Length >= _countof(ExePath)) return(FRAMEGEN_TARGET_FAILED);
	Launch.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
	Launch.lpVerb = L"runas";
	Launch.lpFile = ExePath;
	Launch.lpParameters = Arguments;
	Launch.nShow = SW_HIDE;
	if (!ShellExecuteExW(&Launch) || Launch.hProcess == NULL)
	{
		TvLog(L"Lossless Scaling: Windows did not start the elevated helper (error %lu).", GetLastError());
		return(FRAMEGEN_TARGET_FAILED);
	}
	if (WaitForSingleObject(Launch.hProcess, ELEVATED_WAIT_MS) != WAIT_OBJECT_0 || !GetExitCodeProcess(Launch.hProcess, &ExitCode))
	{
		ExitCode = FRAMEGEN_TARGET_FAILED;
	}
	CloseHandle(Launch.hProcess);
	return((int)ExitCode);
}

// The work of FrameGenSetTarget. Elevated: this is the copy that was given administrator
// rights, which must not ask for them again.
static int SetTargetAt(const wchar_t* Path, DWORD Target, int Hdr, BOOL Elevated)
{
	DWORD Size = 0;
	char* Xml = ReadSettings(Path, &Size);
	if (Xml == NULL)
	{
		return(FRAMEGEN_TARGET_UNCHANGED);   // Not installed.
	}
	int Profiles = 0, Differing = 0;
	double OldValue = 0;
	if (Target) RetargetText(Xml, Target, NULL, &Profiles, &Differing, &OldValue);
	int HdrChanges = Hdr == LS_HDR_KEEP ? 0 : UpdateHdr(Xml, Hdr, NULL);
	if (HdrChanges < 0)
	{
		TvLog(L"Lossless Scaling: incomplete profile or HDR setting. Nothing changed.");
		free(Xml);
		return(FRAMEGEN_TARGET_FAILED);
	}
	if (!Differing && !HdrChanges)
	{
		free(Xml);
		return(FRAMEGEN_TARGET_UNCHANGED);
	}

	// Build both edits before stopping LS. HDR alone leaves fractional FPS intact.
	char* NewText = Xml;
	wchar_t Change[160] = L"";
	if (Differing)
	{
		NewText = malloc((size_t)Size + 16 * (size_t)Profiles + 1);
		if (!NewText) { free(Xml); return(FRAMEGEN_TARGET_FAILED); }
		RetargetText(Xml, Target, NewText, &Profiles, &Differing, &OldValue);
		free(Xml);
		swprintf_s(Change, _countof(Change), L"target frame rate set to %lu (was %.0f) in %d profile%s",
			Target, OldValue, Differing, Differing == 1 ? L"" : L"s");
	}
	if (HdrChanges)
	{
		char* Updated = malloc(strlen(NewText) + sizeof("<HdrSupport>false</HdrSupport>") * (size_t)HdrChanges + 1);
		if (!Updated) { free(NewText); return(FRAMEGEN_TARGET_FAILED); }
		UpdateHdr(NewText, Hdr, Updated);
		free(NewText);
		NewText = Updated;
		size_t Used = wcslen(Change);
		swprintf_s(Change + Used, _countof(Change) - Used, L"%sHDR set to %s in %d profile%s",
			Used ? L", " : L"", Hdr ? L"on" : L"off", HdrChanges, HdrChanges == 1 ? L"" : L"s");
	}

	int Result;
	wchar_t Test[MAX_PATH];
	int State = StateNow();
	if (State == FRAMEGEN_STOPPED || TestFolder(Test, _countof(Test)))
	{
		// Not running: the file is all there is to change. (Under the test hooks nothing is
		// ever ended or started.)
		BOOL Written = WriteSettings(Path, NewText);
		if (Written)
		{
			TvLog(L"Lossless Scaling's %s%s.", Change,
				State == FRAMEGEN_STOPPED ? L"; it is not running" : L". Test mode: it would be restarted now");
		}
		else
		{
			TvLog(L"Lossless Scaling: could not write its settings (error %lu).", GetLastError());
		}
		Result = Written ? FRAMEGEN_TARGET_SET : FRAMEGEN_TARGET_FAILED;
	}
	else
	{
		DWORD Pid = FindProcess(LS_PROCESS_NAME);
		// Access to terminate a process does not guarantee permission to
		// hide its window. Start the restart AND watcher at LS's level.
		if (!Elevated && XboxModeQuery() && LsNeedsAdmin(Pid))
		{
			free(NewText);
			return(RestartWithTargetElevated(Path, Target, Hdr));
		}
		BOOL Allowed = TRUE;
		TvLog(L"Restarting Lossless Scaling to apply display settings.");
		Result = RestartWithTarget(Pid, Path, NewText, Change, &Allowed);
		if (!Allowed)
		{
			if (Elevated)
			{
				TvLog(L"Lossless Scaling: Windows does not let this program end Lossless Scaling, even as administrator; nothing changed.");
			}
			else
			{
				Result = RestartWithTargetElevated(Path, Target, Hdr);
			}
		}
	}
	free(NewText);
	return(Result);
}

static int SetProfile(DWORD Rate, int Hdr)
{
	wchar_t Path[MAX_PATH];
	if ((!Rate && Hdr == LS_HDR_KEEP) || !SettingsPath(Path, _countof(Path)))
		return(FRAMEGEN_TARGET_UNCHANGED);
	return(SetTargetAt(Path, Rate, Hdr, FALSE));
}

int FrameGenSetTarget(DWORD FramesPerSecond)
{
	return(SetProfile(FramesPerSecond, LS_HDR_KEEP));
}

int FrameGenSetDisplay(const TV_CONFIG* Tv, int Screen, BOOL ForceRate)
{
	DWORD Rate, Hdr;
	switch (Screen)
	{
		case DISPLAY_TARGET_TV:      Rate = Tv->LsTargetOnTv; Hdr = Tv->LsHdrOnTv; break;
		case DISPLAY_TARGET_VIRTUAL: Rate = Tv->LsTargetOnTablet; Hdr = Tv->LsHdrOnTablet; break;
		case DISPLAY_TARGET_MONITOR: Rate = Tv->LsTargetOnMonitor; Hdr = Tv->LsHdrOnMonitor; break;
		default:
			TvLog(L"Lossless Scaling: no active display identified. Keeping current settings.");
			return(FRAMEGEN_TARGET_UNCHANGED);
	}
	return(SetProfile(ForceRate || Tv->LsTargetFollowsScreen ? Rate : 0,
		Tv->LsHdrFollowsScreen ? (int)Hdr : LS_HDR_KEEP));
}

int FrameGenSetTargetElevated(const wchar_t* Arguments)
{
	// Pass both choices and the path because the administrator may be another user.
	wchar_t* End = NULL;
	DWORD Target = wcstoul(Arguments, &End, 10);
	if (End == Arguments || *End != L' ' || (Target && (Target < 10 || Target > 1000)))
		return(FRAMEGEN_TARGET_FAILED);
	const wchar_t* Value = End + 1;
	long Hdr = wcstol(Value, &End, 10);
	if (End == Value || *End != L' ' || Hdr < LS_HDR_KEEP || Hdr > 1 || (!Target && Hdr == LS_HDR_KEEP))
		return(FRAMEGEN_TARGET_FAILED);
	while (*End == L' ') End++;
	if (!*End) return(FRAMEGEN_TARGET_FAILED);
	return(SetTargetAt(End, Target, (int)Hdr, TRUE));
}

// A disconnect can arrive before the previous worker has written Settings.xml.
// Serialize restarts and pick the rate for the screen that is in use now.
int FrameGenApplyScreenTarget(const TV_CONFIG* Tv)
{
	if (!Tv->LsTargetFollowsScreen && !Tv->LsHdrFollowsScreen) return(FRAMEGEN_TARGET_UNCHANGED);
	// Give an immediate reconnect time to claim the display. Only this
	// detached helper waits. This does not block Sunshine or the desktop.
	if (!StreamPending()) Sleep(750);
	HANDLE Lock = CreateMutexW(NULL, FALSE, L"Local\\CouchSwitch.FrameGenFollow");
	if (!Lock) return(FRAMEGEN_TARGET_FAILED);
	DWORD Wait = WaitForSingleObject(Lock, ELEVATED_WAIT_MS + LS_WINDOW_WAIT_MS + LS_WATCH_MS);
	int Result = FRAMEGEN_TARGET_FAILED;
	if (Wait == WAIT_OBJECT_0 || Wait == WAIT_ABANDONED)
	{
		// A saved layout can outlive the stream during sleep recovery.
		// Use Windows' active output, not the presence of that file.
		Result = FrameGenSetDisplay(Tv, StreamSettledTarget(Tv), FALSE);
		ReleaseMutex(Lock);
	}
	CloseHandle(Lock);
	return(Result);
}

void FrameGenFollowScreen(const TV_CONFIG* Tv)
{
	wchar_t Path[MAX_PATH];
	if ((!Tv->LsTargetFollowsScreen && !Tv->LsHdrFollowsScreen) || !SettingsPath(Path, _countof(Path)) ||
		GetFileAttributesW(Path) == INVALID_FILE_ATTRIBUTES) return;

	// The rest takes seconds (a restart, and in Xbox Mode a watch over its window), so it
	// is left to a copy of this program that nobody waits for.
	wchar_t ExePath[MAX_PATH];
	wchar_t CommandLine[MAX_PATH + 64];
	STARTUPINFOW Startup = { sizeof(Startup) };
	PROCESS_INFORMATION Process = { 0 };
	DWORD Length = GetModuleFileNameW(NULL, ExePath, _countof(ExePath));
	if (Length == 0 || Length >= _countof(ExePath) ||
		swprintf_s(CommandLine, _countof(CommandLine), L"\"%s\" --framegen-target follow", ExePath) < 0)
	{
		return;
	}
	if (CreateProcessW(ExePath, CommandLine, NULL, NULL, FALSE, DETACHED_PROCESS, NULL, NULL, &Startup, &Process))
	{
		CloseHandle(Process.hThread);
		CloseHandle(Process.hProcess);
	}
}
