#pragma once
#include "Tv.h"

// Only used after an explicit return to a single desk display.
#define WM_DESK_SETTLED (WM_APP + 23)
BOOL MonitorReturnStart(HWND Receiver, const TV_CONFIG* Tv);
void MonitorReturnCancel(void);
BOOL MonitorReturnFinished(WPARAM Ticket);
