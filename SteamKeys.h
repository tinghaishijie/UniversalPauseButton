// SteamKeys.h
// CouchSwitch - the controller's View ("Select") button opens Steam's Big
// Picture menus, so the Xbox button can stay with Windows and Game Bar.
#pragma once

#include <Windows.h>

// Tell the listener to recheck focus. It only reads Select in Big Picture.
void SteamKeysForegroundChanged(void);

// Turns the feature on or off at run time.
void SteamKeysEnable(BOOL Enabled);

// Which controller slots are occupied right now, one bit per slot. Works whether or not the
// Select-button feature is on.
DWORD SteamKeysConnectedPads(void);

// The stream hook can finish in a separate process. Let the resident
// worker recheck Steam after the physical display and shell settle.
#define WM_STEAM_RESTORED (WM_APP + 24)
void SteamPictureRestored(BOOL Xbox);
void SteamPictureSuspend(BOOL Sleeping);

// The Sunshine hook and the foreground event hook run in different processes.
#define WM_STREAM_FOREGROUND (WM_APP + 25)
#define WM_STREAM_GUARD (WM_APP + 26)
typedef struct { HWND Window; DWORD Pid; } STREAM_APP;
void SteamTrackForeground(HWND Window);
HWND SteamStreamForeground(BOOL Resident);
void SteamGuardStreamApp(STREAM_APP App);
BOOL SteamReturnToApp(STREAM_APP App);

// Keep the foreground Big Picture window at the screen's physical bounds
// in Xbox Mode. Safe to call once. Inactive under the test hooks.
void SteamBigPictureFillStart(void);
HWND SteamBigPictureWindow(void);
BOOL SteamFitBigPicture(HWND Window);

// One line for the log: which controllers are visible and how the window in front
// (and Steam's own window) would be classified. Used by --steam-check.
void SteamKeysDescribe(wchar_t* Text, size_t TextCount);

// The Xbox button for Game Bar only. Steam answers the Xbox button with its own menu or
// overlay, on top of Game Bar, and has no setting to stop that. Its controller library (SDL)
// does take button mappings from the user environment variable SDL_GAMECONTROLLERCONFIG, so
// this replaces the mapping all XInput (Xbox-type) controllers share with one that has no
// guide button. Steam reads the variable when it starts: restart Steam after a change.
// Returns ERROR_SUCCESS, a registry error, or ERROR_ALREADY_EXISTS when the variable holds
// mappings this app did not write (they are left alone).
DWORD SteamKeysHideXboxButton(BOOL Hide);

// TRUE when the variable holds this app's mapping, whoever put it there.
BOOL SteamKeysXboxButtonHidden(void);
