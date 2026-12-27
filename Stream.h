#pragma once
#include "Tv.h"

int StreamStart(const TV_CONFIG* Tv);
int StreamTabletStart(const TV_CONFIG* Tv);
int StreamTabletEnd(const TV_CONFIG* Tv);
int StreamDesktop(void);
int StreamEnd(const TV_CONFIG* Tv);
BOOL StreamPending(void);
BOOL StreamEmergencyTv(const TV_CONFIG* Tv);
void StreamRecheck(const TV_CONFIG* Tv, ULONGLONG Started);
int StreamSettledTarget(const TV_CONFIG* Tv);
// FollowOnWake is based on the local wake destination. The screen in use
// before the session does not determine TV power.
BOOL StreamSuspend(const TV_CONFIG* Tv, BOOL* FollowOnWake);
void StreamResume(void);
void StreamWaitForLaunch(void);
void StreamWatchStart(void);
