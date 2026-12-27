#pragma once
#include "Tv.h"

typedef struct
{
	LUID Adapter;
	UINT32 Target;
	wchar_t Device[128];
} TABLET_ID;

LONG TabletAvailability(void);
BOOL TabletIdentity(TABLET_ID* Id);
LONG TabletConnect(const TV_CONFIG* Tv, BOOL Create, BOOL* Created);
BOOL TabletActive(const TV_CONFIG* Tv);
BOOL TabletRelease(const TABLET_ID* Owned);
BOOL StreamSleepRequested(void);
