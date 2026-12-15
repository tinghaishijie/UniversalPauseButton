// Cursor.h
// CouchSwitch - hides the mouse pointer in Xbox Mode while nobody moves it.
//
// On the TV nobody holds a mouse, and a pointer left in the middle of the picture is in
// the way. Windows has no setting for this, so the app replaces the system's pointer
// shapes with an empty one while the pointer rests and puts them back when it moves.
//
// Game Bar's Gamepad Cursor (the left stick moves the pointer) needs a pointer that stays
// visible, so nothing is hidden while it is on. Game Bar keeps its state, 1 for on, in
//   HKCU\Volatile Environment\GameInput\MouseModeActive
// which is not documented: the name was read out of GameBar.exe (7.326.11042.0), which
// writes the value on every change and reads it back itself. A value that is missing
// counts as off.
#pragma once

#include <Windows.h>

// Starts, stops or changes the hiding. Call from the thread that runs the message loop:
// the work is done on a timer of that thread. Always leaves a visible pointer when off.
void CursorHideApply(BOOL Enabled, DWORD IdleTimeoutMs, BOOL OnlyInXboxMode);

// If an earlier run ended without putting the pointer back, do it now.
void CursorHideRecover(void);

// What the feature sees right now, for --cursor-check and the log.
void CursorHideDescribe(BOOL Enabled, BOOL OnlyInXboxMode, wchar_t* Text, size_t TextCount);
