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
#include "WindowLayout.h"
#include "FrameGen.h"

// ---- Xbox Mode -------------------------------------------------------------

typedef BOOL(WINAPI* IS_FULL_SCREEN_EXPERIENCE_ACTIVE)(void);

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
	if (DisplayFakeMode() >= 0)
	{
		return(TRUE);
	}
	return(ResolveXboxModeApi() != NULL);
}

BOOL XboxModeQuery(void)
{
	if (DisplayFakeMode() >= 0)
	{
		return(DisplayFakeMode());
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

	if (DisplayFakeMode() >= 0)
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
// Windows 11 build 26300 selects a different entry dialog when booting to
// the desktop (_Config), booting to Xbox Mode (standard), or entering without
// a restart option (_NoReboot). The shell looks up each answer separately.
// Answer 2 continues directly in all three cases. Answer 1 can open Settings
// or restart the computer, depending on the dialog. Leave exit prompts alone.
//
// COUCHSWITCH_XBOX_DIALOG_KEY names another registry key under HKEY_CURRENT_USER to use
// instead, so the tests do not touch the real one. In the fake mode below without that
// variable nothing is read or written at all.

#define XBOX_DIALOG_RESULTS_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\GamingConfiguration\\SystemDialogResults"
static const wchar_t* const EntryPrompts[] = {
	L"EnterGamingPostureConfirmation",
	L"EnterGamingPostureConfirmation_Config",
	L"EnterGamingPostureConfirmation_NoReboot",
};
#define XBOX_ENTER_WITHOUT_RESTART 2

// Returns FALSE when the key must be left alone (fake mode).
static BOOL XboxDialogKeyPath(wchar_t* Path, DWORD PathCount)
{
	DWORD Length = GetEnvironmentVariableW(L"COUCHSWITCH_XBOX_DIALOG_KEY", Path, PathCount);
	if (Length > 0 && Length < PathCount)
	{
		return(TRUE);
	}
	if (DisplayFakeMode() >= 0)
	{
		return(FALSE);
	}
	wcscpy_s(Path, PathCount, XBOX_DIALOG_RESULTS_KEY);
	return(TRUE);
}

static BOOL DirectEntrySaved(HKEY Key, const wchar_t* Name)
{
	DWORD Answer = 0;
	DWORD Size = sizeof(Answer);
	return(RegGetValueW(Key, NULL, Name, RRF_RT_REG_DWORD, NULL, &Answer, &Size) == ERROR_SUCCESS &&
		Answer == XBOX_ENTER_WITHOUT_RESTART);
}

// The first value is the setting used by earlier releases. Keep recognising
// it so existing installations get the other answers when the app starts.
BOOL XboxModeRestartPromptSkipped(void)
{
	wchar_t Path[MAX_PATH];
	HKEY Key;
	if (!XboxDialogKeyPath(Path, _countof(Path)) ||
		RegOpenKeyExW(HKEY_CURRENT_USER, Path, 0, KEY_QUERY_VALUE, &Key) != ERROR_SUCCESS)
		return(FALSE);
	BOOL Skip = DirectEntrySaved(Key, EntryPrompts[0]);
	RegCloseKey(Key);
	return(Skip);
}

DWORD XboxModeSkipRestartPrompt(BOOL Skip)
{
	wchar_t Path[MAX_PATH];
	if (!XboxDialogKeyPath(Path, _countof(Path))) return(ERROR_SUCCESS);

	HKEY Key;
	REGSAM Access = KEY_QUERY_VALUE | KEY_SET_VALUE;
	LONG Result = Skip ?
		RegCreateKeyExW(HKEY_CURRENT_USER, Path, 0, NULL, 0, Access, NULL, &Key, NULL) :
		RegOpenKeyExW(HKEY_CURRENT_USER, Path, 0, Access, &Key);
	if (!Skip && Result == ERROR_FILE_NOT_FOUND) return(ERROR_SUCCESS);
	if (Result != ERROR_SUCCESS) return((DWORD)Result);

	BOOL Changed = FALSE;
	for (size_t i = 0; i < _countof(EntryPrompts); i++)
	{
		const wchar_t* Name = EntryPrompts[i];
		if (DirectEntrySaved(Key, Name) == Skip) continue;
		if (Skip)
		{
			DWORD Answer = XBOX_ENTER_WITHOUT_RESTART;
			Result = RegSetValueExW(Key, Name, 0, REG_DWORD, (const BYTE*)&Answer, sizeof(Answer));
		}
		else
		{
			// Only remove our direct-entry answer, never a different choice.
			Result = RegDeleteValueW(Key, Name);
			if (Result == ERROR_FILE_NOT_FOUND) Result = ERROR_SUCCESS;
		}
		if (Result != ERROR_SUCCESS) break;
		Changed = TRUE;
	}
	RegCloseKey(Key);
	if (Result != ERROR_SUCCESS)
		TvLog(L"Could not change Xbox Mode entry prompts (error %lu).", Result);
	else if (Changed)
		TvLog(Skip ? L"Xbox Mode entry confirmations skipped." : L"Xbox Mode entry confirmations restored.");
	return((DWORD)Result);
}

// ---- connected and active displays -----------------------------------------

LONG DisplayQueryPaths(UINT32 Flags, DISPLAYCONFIG_PATH_INFO** PathsOut, UINT32* PathCountOut)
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

BOOL DisplayIsZako(const DISPLAYCONFIG_PATH_INFO* Path)
{
	DISPLAYCONFIG_TARGET_DEVICE_NAME Name = { 0 };
	Name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
	Name.header.size = sizeof(Name);
	Name.header.adapterId = Path->targetInfo.adapterId;
	Name.header.id = Path->targetInfo.id;
	return(DisplayConfigGetDeviceInfo(&Name.header) == ERROR_SUCCESS &&
		_wcsicmp(Name.monitorFriendlyDeviceName, L"Zako HDR") == 0);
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
	if (DisplayQueryPaths(QDC_ONLY_ACTIVE_PATHS, &Paths, &PathCount) != ERROR_SUCCESS)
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

int DisplayClassifyPaths(const TV_CONFIG* Tv, const DISPLAYCONFIG_PATH_INFO* Paths, UINT32 Count)
{
	if (!Count) return(DISPLAY_TARGET_UNKNOWN);
	if (Count == 1 && DisplayIsZako(Paths)) return(DISPLAY_TARGET_VIRTUAL);
	for (UINT32 i = 0; i < Count; i++)
	{
		wchar_t Id[16];
		if (!TargetMonitorId(&Paths[i], Id, _countof(Id))) return(DISPLAY_TARGET_UNKNOWN);
		if (!IsTvId(Tv, Id)) return(DISPLAY_TARGET_MONITOR);
	}
	return(DISPLAY_TARGET_TV);
}

int DisplayCurrentTarget(const TV_CONFIG* Tv)
{
	int Fake = DisplayFakeMode();
	if (Fake >= 0) return(Fake ? DISPLAY_TARGET_TV : DISPLAY_TARGET_MONITOR);
	DISPLAYCONFIG_PATH_INFO* Paths = NULL;
	UINT32 Count = 0;
	if (DisplayQueryPaths(QDC_ONLY_ACTIVE_PATHS, &Paths, &Count) != ERROR_SUCCESS)
		return(DISPLAY_TARGET_UNKNOWN);
	int Target = DisplayClassifyPaths(Tv, Paths, Count);
	free(Paths);
	return(Target);
}

BOOL DisplayTvIsOnly(const TV_CONFIG* Tv)
{
	return(DisplayCurrentTarget(Tv) == DISPLAY_TARGET_TV);
}

BOOL DisplayTargetConnected(const TV_CONFIG* Tv, BOOL WantTv)
{
	if (DisplayFakeMode() >= 0)
	{
		return(TRUE);
	}
	DISPLAYCONFIG_PATH_INFO* Paths = NULL;
	UINT32 PathCount = 0;
	BOOL Connected = FALSE;
	if (DisplayQueryPaths(QDC_ALL_PATHS, &Paths, &PathCount) != ERROR_SUCCESS)
	{
		return(FALSE);
	}
	for (UINT32 i = 0; i < PathCount && !Connected; i++)
	{
		wchar_t Id[16];
		if (Paths[i].targetInfo.targetAvailable && !DisplayIsZako(&Paths[i]) && TargetMonitorId(&Paths[i], Id, _countof(Id)))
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

BOOL DisplaySameTarget(const DISPLAYCONFIG_PATH_INFO* A, const DISPLAYCONFIG_PATH_INFO* B)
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
	if (DisplayFakeMode() >= 0)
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

	LONG Result = DisplayQueryPaths(QDC_ALL_PATHS, &Paths, &PathCount);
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
				DisplayIsZako(Path) || !TargetMonitorId(Path, Id, _countof(Id)) ||
				(IsTvId(Tv, Id) != FALSE) != (ToTv != FALSE))
			{
				continue;
			}
			for (UINT32 c = 0; c < ChosenCount && !Taken; c++)
			{
				Taken = DisplaySameTarget(&Chosen[c], Path) || SameSource(&Chosen[c], Path);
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
int DisplayFakeMode(void)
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
	int Fake = DisplayFakeMode();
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
	int Fake = DisplayFakeMode();
	return(Fake >= 0 ? Fake : (XboxModeQuery() && DisplayTvIsOnly(Tv)));
}

// ---- the whole "switch screens" action -------------------------------------

static BOOL SwitchPhysicalOutput(const TV_CONFIG* Tv, BOOL ToTv)
{
	wchar_t State[320];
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
		// Check availability before leaving Xbox Mode. A waking monitor
		// can take a few seconds to report itself to Windows.
		ULONGLONG Deadline = GetTickCount64() + 6000;
		while (!DisplayTargetConnected(Tv, FALSE) && GetTickCount64() < Deadline) Sleep(300);
		if (!DisplayTargetConnected(Tv, FALSE))
		{
			TvLog(L"Switch cancelled: no monitor other than the TV is connected.");
			return(FALSE);
		}
		XboxModeSet(FALSE, 10000);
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
	FrameGenFollowScreen(Tv);
	return(TRUE);
}

BOOL DisplaySwitchMode(const TV_CONFIG* Tv, int Target)
{
	BOOL ToTv = Target == DISPLAY_TARGET_TOGGLE ? !DisplayTvIsOnly(Tv) : Target == DISPLAY_TARGET_TV;
	WindowLayoutBefore();
	BOOL Ok = SwitchPhysicalOutput(Tv, ToTv);
	// The resident process can keep checking delayed monitor link loss
	// after this command returns, without holding up the UI.
	wchar_t Ids[2][16];
	WindowLayoutAfter(Ok && !ToTv && DisplayFakeMode() < 0 && DisplayActiveMonitors(Ids, 2) <= 1);
	return(Ok);
}
