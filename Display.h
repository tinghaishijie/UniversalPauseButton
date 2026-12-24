// Display.h
// CouchSwitch - which screens are in use, switching between the desk
// monitor and the TV, and entering / leaving Xbox Mode (the full screen experience).
#pragma once

#include <Windows.h>
#include "Tv.h"

// -1 normally, 0 or 1 in the display smoke tests.
int DisplayFakeMode(void);
BOOL DisplaySameTarget(const DISPLAYCONFIG_PATH_INFO* A, const DISPLAYCONFIG_PATH_INFO* B);
BOOL DisplayIsZako(const DISPLAYCONFIG_PATH_INFO* Path);
LONG DisplayQueryPaths(UINT32 Flags, DISPLAYCONFIG_PATH_INFO** PathsOut, UINT32* PathCountOut);

#define DISPLAY_TARGET_MONITOR 0
#define DISPLAY_TARGET_TV      1
#define DISPLAY_TARGET_TOGGLE  2
#define DISPLAY_TARGET_VIRTUAL 3
#define DISPLAY_TARGET_UNKNOWN (-1)

// Classify the very same snapshot that will be restored after streaming.
int DisplayClassifyPaths(const TV_CONFIG* Tv, const DISPLAYCONFIG_PATH_INFO* Paths, UINT32 Count);
int DisplayCurrentTarget(const TV_CONFIG* Tv);

// Model IDs (e.g. "SNYAA04") of the monitors Windows is currently displaying on.
int DisplayActiveMonitors(wchar_t Ids[][16], int Maximum);

// TRUE when the TV is displaying and nothing else is (no desk monitor, no virtual display).
BOOL DisplayTvIsOnly(const TV_CONFIG* Tv);

// TRUE when a monitor of that kind is connected (whether or not it is displaying).
BOOL DisplayTargetConnected(const TV_CONFIG* Tv, BOOL WantTv);

// Makes the TV (or the desk monitors, excluding Zako) the only active display. With
// ValidateOnly the change is checked but not applied. Returns a Win32 error code.
LONG DisplaySwitch(const TV_CONFIG* Tv, BOOL ToTv, BOOL ValidateOnly);

// One line for the log: Xbox Mode state and the monitors in use.
void DisplayDescribe(const TV_CONFIG* Tv, wchar_t* Text, size_t TextCount);

// Xbox Mode (the Windows full screen experience).
BOOL XboxModeAvailable(void);
BOOL XboxModeQuery(void);
BOOL XboxModeSet(BOOL Enter, DWORD WaitMs);

// Skip Windows entry confirmations without changing the startup mode.
// The getter recognises the legacy setting. The setter handles every entry variant.
BOOL XboxModeRestartPromptSkipped(void);
DWORD XboxModeSkipRestartPrompt(BOOL Skip);

// Whether the TV should follow the PC right now: TV configured, and either the
// "only in Xbox Mode with the TV as the only display" restriction is off or it holds.
BOOL TvAutomationAllowed(const TV_CONFIG* Tv);
// The Xbox Mode half of that condition alone.
BOOL TvXboxModeOrUnrestricted(const TV_CONFIG* Tv);

// The whole "switch screens" action (blocking, can take up to a minute):
//   to the TV:      TV on + select input, show Windows on the TV only, enter Xbox Mode
//   to the monitor: leave Xbox Mode, show Windows on the monitor only, TV off
// Target is one of DISPLAY_TARGET_*. Returns TRUE on success.
BOOL DisplaySwitchMode(const TV_CONFIG* Tv, int Target);
