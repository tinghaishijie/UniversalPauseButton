#pragma once
#include <Windows.h>
#include "Tv.h"

// Only the resident tray window owns layout history. The command processes
// send notifications without exchanging pointers or writing window data to disk.
#define WM_LAYOUT_BEFORE (WM_APP + 21)
#define WM_LAYOUT_AFTER  (WM_APP + 22)
#define LAYOUT_TIMER 0x5712
#define LAYOUT_FOCUS_TIMER 0x5713
#define GAMEBAR_LAYOUT_TIMER 0x5714
#define LAYOUT_WAKE_TIMER 0x5715
#define LAYOUT_STEAM_TIMER 0x5718

void WindowLayoutBefore(void);
void WindowLayoutAfter(BOOL ReturningToMonitor);
void WindowLayoutInit(void);
void WindowLayoutPower(HWND Receiver, BOOL Resume);
void WindowLayoutForeground(HWND Receiver, HWND Window);
void WindowLayoutMessage(HWND Receiver, UINT Message, const TV_CONFIG* Tv);
void WindowLayoutSettings(HWND Owner);
void WindowLayoutCheck(void);
void GameBarLayoutCheck(void);
