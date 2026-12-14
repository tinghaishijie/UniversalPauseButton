// SteamKeys.h
// CouchSwitch - the controller's View ("Select") button opens Steam's Big
// Picture menus, so the Xbox button can stay with Windows and Game Bar.
#pragma once

#include <Windows.h>

// Starts the background thread that watches the controller. Safe to call once.
BOOL SteamKeysStart(void);

// Turns the feature on or off at run time (the thread idles while it is off).
void SteamKeysEnable(BOOL Enabled);

// One line for the log: which controllers are visible and how the window in front
// (and Steam's own window) would be classified. Used by --steam-check.
void SteamKeysDescribe(wchar_t* Text, size_t TextCount);
