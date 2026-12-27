#pragma once
#include "Tv.h"

int StreamStart(const TV_CONFIG* Tv);
int StreamTabletStart(const TV_CONFIG* Tv);
int StreamTabletEnd(const TV_CONFIG* Tv);
int StreamDesktop(void);
int StreamEnd(const TV_CONFIG* Tv);
BOOL StreamPending(void);
void StreamRecheck(const TV_CONFIG* Tv, ULONGLONG Started);
int StreamSettledTarget(const TV_CONFIG* Tv);
// Returns whether this sleep ended a stream. FollowOnWake is based on the
// selected physical output and survives an Undo before the user wakes.
BOOL StreamSuspend(const TV_CONFIG* Tv, BOOL* FollowOnWake);
void StreamResume(void);
void StreamWaitForLaunch(void);
void StreamWatchStart(void);
