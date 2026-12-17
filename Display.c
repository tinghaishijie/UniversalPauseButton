// Display.c
// CouchSwitch - screens in use, monitor <-> TV switching, Xbox Mode.

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <Windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Display.h"
#include "FrameGen.h"

// ---- Xbox Mode -------------------------------------------------------------

typedef BOOL(WINAPI* IS_FULL_SCREEN_EXPERIENCE_ACTIVE)(void);

// Testing aid, see FakeMode() below: with COUCHSWITCH_FAKE_TV_MODE set, nothing in this file
// touches the real screens or Xbox Mode; switches are only logged.
static int FakeMode(void);

// The API set only exists on Windows builds that ship the full screen experience,
// so it is looked up at run time; its absence simply means "never in Xbox Mode".
static IS_FULL_SCREEN_EXPERIENCE_ACTIVE ResolveXboxModeApi(void)
{
	static LONG Resolved = 0;
	static IS_FULL_SCREEN_EXPERIENCE_ACTIVE Api = NULL;
	if (InterlockedCompareExchange(&Resolved, 1, 0) == 0)
	{
		HMODULE Module = LoadLibraryExW(L"api-ms-win-gaming-experience-l1-1-0.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
		if (Module != NULL)
		{
			Api = (IS_FULL_SCREEN_EXPERIENCE_ACTIVE)((void*)GetProcAddress(Module, "IsGamingFullScreenExperienceActive"));
		}
	}
	return(Api);
}

BOOL XboxModeAvailable(void)
{
	if (FakeMode() >= 0)
	{
		return(TRUE);
	}
	return(ResolveXboxModeApi() != NULL);
}

BOOL XboxModeQuery(void)
{
	if (FakeMode() >= 0)
	{
		return(FakeMode());
	}
	IS_FULL_SCREEN_EXPERIENCE_ACTIVE Api = ResolveXboxModeApi();
	return(Api != NULL && Api());
}

// Enters or leaves Xbox Mode by pressing Win+F11, the shortcut Windows provides for
// it (there is no API to set the mode), then waits for the mode to actually change.
BOOL XboxModeSet(BOOL Enter, DWORD WaitMs)
{
	if (!XboxModeAvailable())
	{
		TvLog(L"Xbox Mode is not available on this Windows version.");
		return(FALSE);
	}
	if (XboxModeQuery() == Enter)
	{
		return(TRUE);
	}

	if (FakeMode() >= 0)
	{
		TvLog(L"Test mode: would %s Xbox Mode.", Enter ? L"enter" : L"leave");
		return(TRUE);
	}

	INPUT Keys[4] = { 0 };
	Keys[0].type = INPUT_KEYBOARD;
	Keys[0].ki.wVk = VK_LWIN;
	Keys[1].type = INPUT_KEYBOARD;
	Keys[1].ki.wVk = VK_F11;
	Keys[2].type = INPUT_KEYBOARD;
	Keys[2].ki.wVk = VK_F11;
	Keys[2].ki.dwFlags = KEYEVENTF_KEYUP;
	Keys[3].type = INPUT_KEYBOARD;
	Keys[3].ki.wVk = VK_LWIN;
	Keys[3].ki.dwFlags = KEYEVENTF_KEYUP;
	if (SendInput(_countof(Keys), Keys, sizeof(INPUT)) != _countof(Keys))
	{
		TvLog(L"Could not send Win+F11 (error %lu).", GetLastError());
		return(FALSE);
	}

	ULONGLONG Deadline = GetTickCount64() + WaitMs;
	while (GetTickCount64() < Deadline)
	{
		Sleep(200);
		if (XboxModeQuery() == Enter)
		{
			TvLog(Enter ? L"Entered Xbox Mode." : L"Left Xbox Mode.");
			return(TRUE);
		}
	}
	TvLog(Enter ? L"Windows did not enter Xbox Mode after Win+F11." : L"Windows did not leave Xbox Mode after Win+F11.");
	return(FALSE);
}

// ---- Xbox Mode's restart prompt ---------------------------------------------
//
// With "Enter Xbox mode on startup" switched on in Windows Settings, Windows asks every
// time Xbox Mode is entered from the desktop whether to restart first, "to improve
// performance". The shell keeps the answers to its Xbox Mode prompts in
// HKCU\Software\Microsoft\Windows\CurrentVersion\GamingConfiguration\SystemDialogResults,
// one DWORD per prompt: with a value other than 0 there, the prompt is not shown and the
// value is taken as the answer. For the prompt named below, 1 restarts the PC and 2 goes
// straight into Xbox Mode. This is not documented; it is what the shell (twinui.pcshell.dll,
// Windows 11 build 26300) reads, and where it stores the answer to its prompt on leaving.
//
// COUCHSWITCH_XBOX_DIALOG_KEY names another registry key under HKEY_CURRENT_USER to use
// instead, so the tests do not touch the real one. In the fake mode below without that
// variable nothing is read or written at all.

#define XBOX_DIALOG_RESULTS_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\GamingConfiguration\\SystemDialogResults"
#define XBOX_ENTER_PROMPT L"EnterGamingPostureConfirmation"
#define XBOX_ENTER_WITHOUT_RESTART 2

// Returns FALSE when the key must be left alone (fake mode).
static BOOL XboxDialogKeyPath(wchar_t* Path, DWORD PathCount)
{
	DWORD Length = GetEnvironmentVariableW(L"COUCHSWITCH_XBOX_DIALOG_KEY", Path, PathCount);
	if (Length > 0 && Length < PathCount)
	{
		return(TRUE);
	}
	if (FakeMode() >= 0)
	{
		return(FALSE);
	}
	wcscpy_s(Path, PathCount, XBOX_DIALOG_RESULTS_KEY);
	return(TRUE);
}

BOOL XboxModeRestartPromptSkipped(void)
{
	wchar_t Path[MAX_PATH];
	DWORD Answer = 0;
	DWORD Size = sizeof(Answer);
	if (!XboxDialogKeyPath(Path, _countof(Path)))
	{
		return(FALSE);
	}
	return(RegGetValueW(HKEY_CURRENT_USER, Path, XBOX_ENTER_PROMPT, RRF_RT_REG_DWORD, NULL, &Answer, &Size) == ERROR_SUCCESS &&
		Answer == XBOX_ENTER_WITHOUT_RESTART);
}

DWORD XboxModeSkipRestartPrompt(BOOL Skip)
{
	wchar_t Path[MAX_PATH];
	if (!XboxDialogKeyPath(Path, _countof(Path)))
	{
		return(ERROR_SUCCESS);
	}
	if (XboxModeRestartPromptSkipped() == Skip)
	{
		// Also when it is to be shown again and holds another answer: that one is not ours.
		return(ERROR_SUCCESS);
	}

	HKEY Key = NULL;
	LONG Result = RegCreateKeyExW(HKEY_CURRENT_USER, Path, 0, NULL, 0, KEY_SET_VALUE, NULL, &Key, NULL);
	if (Result != ERROR_SUCCESS)
	{
		return((DWORD)Result);
	}
	if (Skip)
	{
		DWORD Answer = XBOX_ENTER_WITHOUT_RESTART;
		Result = RegSetValueExW(Key, XBOX_ENTER_PROMPT, 0, REG_DWORD, (const BYTE*)&Answer, sizeof(Answer));
	}
	else
	{
		Result = RegDeleteValueW(Key, XBOX_ENTER_PROMPT);
		if (Result == ERROR_FILE_NOT_FOUND)
		{
			Result = ERROR_SUCCESS;
		}
	}
	RegCloseKey(Key);
	TvLog(Result == ERROR_SUCCESS ?
		(Skip ? L"Xbox Mode will be entered without the prompt to restart first." : L"Windows asks again whether to restart before entering Xbox Mode.") :
		L"Could not change Xbox Mode's restart prompt (error %lu).", Result);
	return((DWORD)Result);
}

// ---- connected and active displays -----------------------------------------

static LONG QueryPaths(UINT32 Flags, DISPLAYCONFIG_PATH_INFO** PathsOut, UINT32* PathCountOut)
{
	LONG Result = ERROR_GEN_FAILURE;
	*PathsOut = NULL;
	*PathCountOut = 0;

	// The display set can change between the two calls; retry a few times.
	for (int Attempt = 0; Attempt < 4; Attempt++)
	{
		UINT32 PathCount = 0, ModeCount = 0;
		Result = GetDisplayConfigBufferSizes(Flags, &PathCount, &ModeCount);
		if (Result != ERROR_SUCCESS)
		{
			return(Result);
		}
		DISPLAYCONFIG_PATH_INFO* Paths = (DISPLAYCONFIG_PATH_INFO*)calloc(PathCount ? PathCount : 1, sizeof(*Paths));
		DISPLAYCONFIG_MODE_INFO* Modes = (DISPLAYCONFIG_MODE_INFO*)calloc(ModeCount ? ModeCount : 1, sizeof(*Modes));
		if (Paths == NULL || Modes == NULL)
		{
			free(Paths);
			free(Modes);
			return(ERROR_OUTOFMEMORY);
		}
		Result = QueryDisplayConfig(Flags, &PathCount, Paths, &ModeCount, Modes, NULL);
		free(Modes);
		if (Result == ERROR_SUCCESS)
		{
			*PathsOut = Paths;
			*PathCountOut = PathCount;
			return(ERROR_SUCCESS);
		}
		free(Paths);
		if (Result != ERROR_INSUFFICIENT_BUFFER)
		{
			break;
		}
	}
	return(Result);
}

// Extracts the monitor's model ID from its device path, which looks like
// \\?\DISPLAY#SNYAA04#7&2cbfd365&0&UID1024#{guid}.
static BOOL TargetMonitorId(const DISPLAYCONFIG_PATH_INFO* Path, wchar_t* Id, size_t IdCount)
{
	DISPLAYCONFIG_TARGET_DEVICE_NAME Name = { 0 };
	Name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
	Name.header.size = sizeof(Name);
	Name.header.adapterId = Path->targetInfo.adapterId;
	Name.header.id = Path->targetInfo.id;
	if (DisplayConfigGetDeviceInfo(&Name.header) != ERROR_SUCCESS)
	{
		return(FALSE);
	}
	const wchar_t* Start = wcschr(Name.monitorDevicePath, L'#');
	if (Start == NULL)
	{
		return(FALSE);
	}
	Start++;
	const wchar_t* End = wcschr(Start, L'#');
	size_t Length = End != NULL ? (size_t)(End - Start) : wcslen(Start);
	if (Length == 0 || Length >= IdCount)
	{
		return(FALSE);
	}
	wcsncpy_s(Id, IdCount, Start, Length);
	_wcsupr_s(Id, IdCount);
	return(TRUE);
}

static BOOL IsTvId(const TV_CONFIG* Tv, const wchar_t* Id)
{
	const wchar_t* Prefix = Tv->MonitorId[0] != L'\0' ? Tv->MonitorId : L"SNY";
	return(_wcsnicmp(Id, Prefix, wcslen(Prefix)) == 0);
}

int DisplayActiveMonitors(wchar_t Ids[][16], int Maximum)
{
	DISPLAYCONFIG_PATH_INFO* Paths = NULL;
	UINT32 PathCount = 0;
	int Count = 0;
	if (QueryPaths(QDC_ONLY_ACTIVE_PATHS, &Paths, &PathCount) != ERROR_SUCCESS)
	{
		return(0);
	}
	for (UINT32 i = 0; i < PathCount && Count < Maximum; i++)
	{
		if (TargetMonitorId(&Paths[i], Ids[Count], 16))
		{
			Count++;
		}
	}
	free(Paths);
	return(Count);
}

BOOL DisplayTvIsOnly(const TV_CONFIG* Tv)
{
	if (FakeMode() >= 0)
	{
		return(FakeMode());
	}
	wchar_t Ids[16][16];
	int Count = DisplayActiveMonitors(Ids, _countof(Ids));
	if (Count == 0)
	{
		return(FALSE);
	}
	for (int i = 0; i < Count; i++)
	{
		if (!IsTvId(Tv, Ids[i]))
		{
			return(FALSE);
		}
	}
	return(TRUE);
}

BOOL DisplayTargetConnected(const TV_CONFIG* Tv, BOOL WantTv)
{
	if (FakeMode() >= 0)
	{
		return(TRUE);
	}
	DISPLAYCONFIG_PATH_INFO* Paths = NULL;
	UINT32 PathCount = 0;
	BOOL Connected = FALSE;
	if (QueryPaths(QDC_ALL_PATHS, &Paths, &PathCount) != ERROR_SUCCESS)
	{
		return(FALSE);
	}
	for (UINT32 i = 0; i < PathCount && !Connected; i++)
	{
		wchar_t Id[16];
		if (Paths[i].targetInfo.targetAvailable && TargetMonitorId(&Paths[i], Id, _countof(Id)))
		{
			Connected = (IsTvId(Tv, Id) != FALSE) == (WantTv != FALSE);
		}
	}
	free(Paths);
	return(Connected);
}

void DisplayDescribe(const TV_CONFIG* Tv, wchar_t* Text, size_t TextCount)
{
	wchar_t Ids[16][16];
	wchar_t List[200] = L"";
	int Count = DisplayActiveMonitors(Ids, _countof(Ids));
	for (int i = 0; i < Count; i++)
	{
		if (i > 0) wcscat_s(List, _countof(List), L", ");
		wcscat_s(List, _countof(List), Ids[i]);
	}
	swprintf_s(Text, TextCount, L"Xbox Mode %s; displays in use: %s (%s)",
		!XboxModeAvailable() ? L"unavailable" : XboxModeQuery() ? L"on" : L"off",
		Count > 0 ? List : L"none",
		DisplayTvIsOnly(Tv) ? L"TV only" : L"not TV only");
}

// ---- switching -------------------------------------------------------------

static BOOL SameTarget(const DISPLAYCONFIG_PATH_INFO* A, const DISPLAYCONFIG_PATH_INFO* B)
{
	return(A->targetInfo.id == B->targetInfo.id &&
		A->targetInfo.adapterId.LowPart == B->targetInfo.adapterId.LowPart &&
		A->targetInfo.adapterId.HighPart == B->targetInfo.adapterId.HighPart);
}

static BOOL SameSource(const DISPLAYCONFIG_PATH_INFO* A, const DISPLAYCONFIG_PATH_INFO* B)
{
	return(A->sourceInfo.id == B->sourceInfo.id &&
		A->sourceInfo.adapterId.LowPart == B->sourceInfo.adapterId.LowPart &&
		A->sourceInfo.adapterId.HighPart == B->sourceInfo.adapterId.HighPart);
}

LONG DisplaySwitch(const TV_CONFIG* Tv, BOOL ToTv, BOOL ValidateOnly)
{
	if (FakeMode() >= 0)
	{
		if (!ValidateOnly)
		{
			TvLog(L"Test mode: would show Windows on the %s only.", ToTv ? L"TV" : L"monitor");
		}
		return(ERROR_SUCCESS);
	}
	DISPLAYCONFIG_PATH_INFO* Paths = NULL;
	DISPLAYCONFIG_PATH_INFO Chosen[8];
	UINT32 PathCount = 0;
	UINT32 ChosenCount = 0;

	LONG Result = QueryPaths(QDC_ALL_PATHS, &Paths, &PathCount);
	if (Result != ERROR_SUCCESS)
	{
		return(Result);
	}

	// One path per wanted monitor, each on its own source. Pass 0 keeps the paths that
	// are already active (so nothing is re-routed needlessly); pass 1 adds the wanted
	// monitors that are connected but currently off.
	for (int Pass = 0; Pass < 2; Pass++)
	{
		for (UINT32 i = 0; i < PathCount && ChosenCount < _countof(Chosen); i++)
		{
			const DISPLAYCONFIG_PATH_INFO* Path = &Paths[i];
			wchar_t Id[16];
			BOOL Taken = FALSE;

			if (!Path->targetInfo.targetAvailable ||
				(Pass == 0 && !(Path->flags & DISPLAYCONFIG_PATH_ACTIVE)) ||
				!TargetMonitorId(Path, Id, _countof(Id)) ||
				(IsTvId(Tv, Id) != FALSE) != (ToTv != FALSE))
			{
				continue;
			}
			for (UINT32 c = 0; c < ChosenCount && !Taken; c++)
			{
				Taken = SameTarget(&Chosen[c], Path) || SameSource(&Chosen[c], Path);
			}
			if (!Taken)
			{
				Chosen[ChosenCount++] = *Path;
			}
		}
	}
	free(Paths);

	if (ChosenCount == 0)
	{
		return(ERROR_NOT_FOUND);
	}
	for (UINT32 c = 0; c < ChosenCount; c++)
	{
		Chosen[c].flags = DISPLAYCONFIG_PATH_ACTIVE;
		Chosen[c].sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
		Chosen[c].targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
	}

	// First ask Windows to restore the settings (resolution, refresh rate, HDR) it
	// remembers for exactly this set of displays. If it has never seen the set, let it
	// pick the best modes itself and remember them.
	UINT32 Action = ValidateOnly ? SDC_VALIDATE : SDC_APPLY;
	Result = SetDisplayConfig(ChosenCount, Chosen, 0, NULL,
		Action | SDC_TOPOLOGY_SUPPLIED | SDC_ALLOW_PATH_ORDER_CHANGES);
	if (Result != ERROR_SUCCESS)
	{
		Result = SetDisplayConfig(ChosenCount, Chosen, 0, NULL,
			Action | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES | (ValidateOnly ? 0 : SDC_SAVE_TO_DATABASE));
	}
	return(Result);
}

// ---- when should the TV follow the PC? -------------------------------------

// Testing aid: COUCHSWITCH_FAKE_TV_MODE=1 pretends Windows is in Xbox Mode with the TV as the
// only display, =0 that it is on the desktop with the picture on the monitor. Either
// way the real screens and Xbox Mode are left alone, so tests cannot disturb them.
static int FakeMode(void)
{
	wchar_t Value[8];
	DWORD Length = GetEnvironmentVariableW(L"COUCHSWITCH_FAKE_TV_MODE", Value, _countof(Value));
	if (Length == 1 && Value[0] == L'1') return(1);
	if (Length == 1 && Value[0] == L'0') return(0);
	return(-1);
}

BOOL TvXboxModeOrUnrestricted(const TV_CONFIG* Tv)
{
	if (!Tv->OnlyInXboxTvMode)
	{
		return(TRUE);
	}
	int Fake = FakeMode();
	return(Fake >= 0 ? Fake : XboxModeQuery());
}

BOOL TvAutomationAllowed(const TV_CONFIG* Tv)
{
	if (!TvIsConfigured(Tv))
	{
		return(FALSE);
	}
	if (!Tv->OnlyInXboxTvMode)
	{
		return(TRUE);
	}
	int Fake = FakeMode();
	return(Fake >= 0 ? Fake : (XboxModeQuery() && DisplayTvIsOnly(Tv)));
}

// ---- the whole "switch screens" action -------------------------------------

BOOL DisplaySwitchMode(const TV_CONFIG* Tv, int Target)
{
	wchar_t State[320];
	BOOL ToTv = Target == DISPLAY_TARGET_TOGGLE ? !DisplayTvIsOnly(Tv) : Target == DISPLAY_TARGET_TV;
	LONG Result;

	DisplayDescribe(Tv, State, _countof(State));
	TvLog(L"Switching to the %s. Before: %s.", ToTv ? L"TV" : L"monitor", State);

	if (ToTv)
	{
		// The TV has to be on before Windows can use it as a display.
		if (TvIsConfigured(Tv))
		{
			TvTurnOn(Tv, 30000, L"switch to TV", FALSE);
		}
		ULONGLONG Deadline = GetTickCount64() + 20000;
		while (!DisplayTargetConnected(Tv, TRUE) && GetTickCount64() < Deadline)
		{
			Sleep(500);
		}
		if (!DisplayTargetConnected(Tv, TRUE))
		{
			TvLog(L"Switch cancelled: Windows does not see the TV as a connected display.");
			return(FALSE);
		}
		Result = DisplaySwitch(Tv, TRUE, FALSE);
		if (Result != ERROR_SUCCESS)
		{
			TvLog(L"Switch failed: Windows refused to show the picture on the TV only (error %ld).", Result);
			return(FALSE);
		}
		Sleep(1500);   // let the new display mode settle before the shell changes
		XboxModeSet(TRUE, 10000);
	}
	else
	{
		XboxModeSet(FALSE, 10000);
		if (!DisplayTargetConnected(Tv, FALSE))
		{
			TvLog(L"Switch cancelled: no monitor other than the TV is connected.");
			return(FALSE);
		}
		Result = DisplaySwitch(Tv, FALSE, FALSE);
		if (Result != ERROR_SUCCESS)
		{
			TvLog(L"Switch failed: Windows refused to show the picture on the monitor only (error %ld).", Result);
			return(FALSE);
		}
		if (TvIsConfigured(Tv))
		{
			TvTurnOff(Tv, 3000, L"switch to monitor");
		}
	}

	DisplayDescribe(Tv, State, _countof(State));
	TvLog(L"Switched to the %s. Now: %s.", ToTv ? L"TV" : L"monitor", State);
	// The screens differ in refresh rate: Lossless Scaling's target frame rate goes along.
	FrameGenFollowScreen(Tv, ToTv);
	return(TRUE);
}
