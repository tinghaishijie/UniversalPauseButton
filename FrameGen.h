// FrameGen.h
// CouchSwitch - switches Lossless Scaling (frame generation and scaling) on and off for
// the game in front, from the Game Bar widget. With only a controller in hand there is
// no way to press Lossless Scaling's keyboard shortcut; this presses it.
#pragma once

#include <Windows.h>
#include "Tv.h"

// What the widget's row can do right now. Written to the widget's state file, so the
// numbers must match MainWidget.xaml.cs.
#define FRAMEGEN_NONE      0   // Lossless Scaling is not installed: the row is not shown.
#define FRAMEGEN_STOPPED   1   // Installed, but not running.
#define FRAMEGEN_OFF       2   // Running, and not scaling anything.
#define FRAMEGEN_ON        3   // Running, and scaling a window.
#define FRAMEGEN_WAITING   4   // A press is waiting for Game Bar to get out of the way.

// How a request ended. Also written to the state file.
#define FRAMEGEN_SENT           0   // The shortcut was sent.
#define FRAMEGEN_ERR_STOPPED    1   // Lossless Scaling is not running (or not installed).
#define FRAMEGEN_ERR_HOTKEY     2   // Its shortcut could not be read, or is a key this app does not know.
#define FRAMEGEN_ERR_TIMEOUT    3   // Game Bar stayed in front for too long.
#define FRAMEGEN_ERR_INPUT      4   // Windows did not take the key presses.
#define FRAMEGEN_CANCELLED      5   // Pressed again while waiting: the request was taken back.
#define FRAMEGEN_NO_CHANGE      6   // The shortcut was sent, but Lossless Scaling neither started nor stopped.

typedef struct _FRAMEGEN_REPORT
{
	int State;       // FRAMEGEN_NONE ... FRAMEGEN_WAITING, as of now.
	LONG Sequence;   // Counts the requests that have ended; 0: none yet.
	int Result;      // How the last one ended.
} FRAMEGEN_REPORT;

// One of FRAMEGEN_NONE ... FRAMEGEN_WAITING.
int FrameGenState(void);

// The state together with the outcome of the last request, for the widget.
void FrameGenGetReport(FRAMEGEN_REPORT* Report);

// The widget's row was pressed. The shortcut goes out once Game Bar is not the window in
// front (at once, if it is not), from a worker thread; a second press while it waits
// takes the request back. When the request has ended, Message is posted to Notify.
void FrameGenRequest(HWND Notify, UINT Message);

// Sends the shortcut right now, to whatever is in front, and waits a moment for Lossless
// Scaling to start or stop. Returns FRAMEGEN_SENT, FRAMEGEN_NO_CHANGE or an error.
int FrameGenSendNow(void);

// One line for the log: whether Lossless Scaling is installed, running and scaling, its
// shortcut and the target frame rates of its profiles. Used by --framegen-check.
void FrameGenDescribe(wchar_t* Text, size_t TextCount);
// Return the LS settings window to the tray without affecting a scaling overlay.
BOOL FrameGenTray(void);

// ---- target frame rate and HDR follow the screen ----------------------------------
//
// Lossless Scaling generates frames up to a target frame rate that is part of each of its
// profiles: right for one screen (144 on a 144 Hz monitor), wasteful on another (a 60 Hz
// TV). It has no way to change the target from outside, and reads its settings file only
// when it starts. So the target is changed in that file, in every profile, and Lossless
// Scaling is ended and started again. It is ended by force, since on a normal exit it
// writes its settings back; and because it usually runs as administrator, that part is
// done by a copy of this program that asks for administrator rights.

// How FrameGenSetTarget ended. Also the exit code of --framegen-target.
#define FRAMEGEN_TARGET_SET        0   // The target was changed (and Lossless Scaling restarted, if it ran).
#define FRAMEGEN_TARGET_UNCHANGED  1   // Every profile had the target already, or Lossless Scaling is not installed.
#define FRAMEGEN_TARGET_FAILED     2

// Sets the target frame rate of every profile and restarts Lossless Scaling if it is
// running. Does nothing when every profile has it already. Blocks, for up to half a
// minute when Lossless Scaling has to be restarted.
int FrameGenSetTarget(DWORD FramesPerSecond);

// Named CLI targets force the rate. HDR always respects the user's opt-in.
int FrameGenSetDisplay(const TV_CONFIG* Tv, int Screen, BOOL ForceRate);

// What --framegen-target-elevated runs, with administrator rights: the part of
// FrameGenSetTarget from ending Lossless Scaling onwards. Arguments: the frame rate, HDR choice and
// the path of the settings file.
int FrameGenSetTargetElevated(const wchar_t* Arguments);

// The detached worker chooses the rate after any previous restart has finished.
int FrameGenApplyScreenTarget(const TV_CONFIG* Tv);
// When following is enabled, schedule a refresh without holding up a display switch.
void FrameGenFollowScreen(const TV_CONFIG* Tv);
