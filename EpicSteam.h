// EpicSteam.h
// CouchSwitch - installed Epic Games Store games in Steam's library.
//
// Steam can list programs that are not its own ("non-Steam games"). With this feature on,
// every installed Epic game gets such an entry, with its pictures, and loses it again when
// the Epic Games Launcher uninstalls the game. See EpicSteam.c for how each part works.
#pragma once

#include <Windows.h>

// What one pass over Steam's shortcut files came to.
typedef struct _EPIC_SYNC_REPORT
{
	int Installed;        // Epic games installed on this PC.
	int Users;            // Steam accounts on this PC whose shortcut file was looked at.
	int Added;
	int Removed;
	int Updated;          // Entries that pointed at another copy of this program.
	BOOL Changed;         // A shortcut file was written.
	BOOL SteamRunning;    // Steam reads the file when it starts: it has to restart to show a change.
} EPIC_SYNC_REPORT;

// Brings Steam's shortcuts in line with the installed Epic games. Show FALSE takes this
// app's entries out again. Entries of other programs and the user's own are never touched.
// Returns ERROR_SUCCESS, ERROR_PATH_NOT_FOUND when Epic's or Steam's data is not there, or
// the error that stopped it.
DWORD EpicSteamSync(BOOL Show, EPIC_SYNC_REPORT* Report);

// Writes what a pass did to the log, in one line. Nothing when nothing changed, unless Always.
void EpicSteamLogReport(DWORD Result, const EPIC_SYNC_REPORT* Report, BOOL Show, BOOL Always);

// One line for the log: where Epic's and Steam's data are and what was found. Used by --epic-check.
void EpicSteamDescribe(wchar_t* Text, size_t TextCount);

// What Steam's entry for a game runs (--epic-launch <namespace:item:app>): starts the game
// through the Epic Games Launcher and stays until the game has ended, so that Steam shows
// it as running for that long. Returns the process exit code.
int EpicSteamLaunch(const wchar_t* Key);

// Keeps Steam's shortcuts up to date in the background while the app runs: once now, and
// again whenever Epic installs or removes a game. Turning it off removes the entries.
void EpicSteamWatchEnable(BOOL Enabled);
