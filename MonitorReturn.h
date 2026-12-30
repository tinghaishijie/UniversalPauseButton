#pragma once
#include "Tv.h"

// Only used after an explicit return to a single desk display.
#define WM_DESK_SETTLED (WM_APP + 23)
// LPARAM flags. A cancelled or unsuccessful watch still releases layout.
#define DESK_STABLE 1
#define DESK_RECHECK_RATE 2
BOOL MonitorReturnStart(HWND Receiver, const TV_CONFIG* Tv);
void MonitorReturnCancel(void);
BOOL MonitorReturnFinished(WPARAM Ticket);
