#pragma once
#include "Tv.h"

LONG TabletAvailability(void);
LONG TabletConnect(const TV_CONFIG* Tv, BOOL Create);
BOOL TabletActive(const TV_CONFIG* Tv);
BOOL TabletRelease(void);
BOOL StreamSleepRequested(void);
