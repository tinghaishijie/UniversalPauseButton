// DP monitors can disappear twice during link training. Windows can silently
// select a standby HDMI TV after the first SetDisplayConfig has succeeded.
#include <Windows.h>
#include <stdlib.h>
#include "Display.h"
#include "MonitorReturn.h"
#include "Stream.h"

#define FIRST_WATCH_MS 10000ULL
#define RETURN_TIMEOUT_MS 45000ULL
#define RETURN_QUIET_MS 4000ULL
#define AVAILABLE_MS 650ULL
#define MAX_RETRIES 3

typedef enum { WAIT_LINK, APPLY_DESK, STABLE, GIVE_UP, CANCEL } ACTION;
typedef struct
{
	ULONGLONG Start, GoodSince, ReadySince, RetryAfter;
	UINT Attempts;
	BOOL Lost;
} RETURN_STATE;

static ACTION Step(RETURN_STATE* State, ULONGLONG Now, int Target, BOOL Connected, BOOL Cancelled)
{
	if (Cancelled || Target == DISPLAY_TARGET_VIRTUAL) return(CANCEL);
	if (Target == DISPLAY_TARGET_MONITOR)
	{
		State->ReadySince = 0;
		if (!State->GoodSince) State->GoodSince = Now;
		if (Now - State->Start >= FIRST_WATCH_MS && Now - State->GoodSince >= RETURN_QUIET_MS)
			return(STABLE);
	}
	else
	{
		State->Lost = TRUE;
		State->GoodSince = 0;
		if (Target != DISPLAY_TARGET_TV || !Connected)
			State->ReadySince = 0;
		else if (!State->ReadySince)
			State->ReadySince = Now;
	}
	if (Now - State->Start >= RETURN_TIMEOUT_MS)
		return(Target == DISPLAY_TARGET_MONITOR ? STABLE : GIVE_UP);
	if (State->ReadySince && Now - State->ReadySince >= AVAILABLE_MS && Now >= State->RetryAfter)
	{
		if (State->Attempts >= MAX_RETRIES) return(GIVE_UP);
		State->ReadySince = 0;
		State->Attempts++;
		State->RetryAfter = Now + RETURN_QUIET_MS;
		return(APPLY_DESK);
	}
	return(WAIT_LINK);
}

typedef struct
{
	HWND Receiver;
	LONG Ticket;
	TV_CONFIG Tv;
} MONITOR_JOB;

static volatile LONG Generation;

void MonitorReturnCancel(void)
{
	InterlockedIncrement(&Generation);
}

BOOL MonitorReturnFinished(WPARAM Ticket)
{
	return((LONG)Ticket == InterlockedCompareExchange(&Generation, 0, 0));
}

static BOOL Superseded(const MONITOR_JOB* Job)
{
	return(!MonitorReturnFinished((WPARAM)Job->Ticket) || StreamPending() ||
		TvStreamHookIsSet() || XboxModeQuery());
}

static DWORD WINAPI WatchMonitor(void* Parameter)
{
	MONITOR_JOB* Job = Parameter;
	RETURN_STATE State = { 0 };
	State.Start = GetTickCount64();
	LPARAM Status = 0;
	for (;;)
	{
		Sleep(350);
		if (Superseded(Job)) break;
		int Target = DisplayCurrentTarget(&Job->Tv);
		BOOL Connected = Target == DISPLAY_TARGET_TV && DisplayTargetConnected(&Job->Tv, FALSE);
		BOOL WasLost = State.Lost;
		ACTION Next = Step(&State, GetTickCount64(), Target, Connected, FALSE);
		if (Next == CANCEL) break;
		if (!WasLost && State.Lost)
			TvLog(L"Monitor return: output changed after %llu ms (target %d, desk available %d).",
				GetTickCount64() - State.Start, Target, Connected);
		if (Next == STABLE || Next == GIVE_UP)
		{
			if (Next == STABLE) Status = DESK_STABLE | (State.Lost ? DESK_RECHECK_RATE : 0);
			TvLog(L"Monitor return: %s after %llu ms, %u retries.",
				Next == STABLE ? L"desk stable" : L"desk unavailable", GetTickCount64() - State.Start, State.Attempts);
			break;
		}
		if (Next != APPLY_DESK) continue;
		// Re-enumerate: cached path IDs can expire on a disconnect. Do not
		// send TV commands, switch Xbox Mode, or disturb a new stream.
		if (Superseded(Job) || DisplayCurrentTarget(&Job->Tv) != DISPLAY_TARGET_TV) continue;
		LONG Result = DisplaySwitch(&Job->Tv, FALSE, FALSE);
		TvLog(L"Monitor return: desk reconnected, reapplied monitor output (attempt %u, result %ld).",
			State.Attempts, Result);
	}
	PostMessageW(Job->Receiver, WM_DESK_SETTLED, (WPARAM)Job->Ticket, Status);
	free(Job);
	return 0;
}

BOOL MonitorReturnStart(HWND Receiver, const TV_CONFIG* Tv)
{
	if (DisplayFakeMode() >= 0 || GetEnvironmentVariableW(L"COUCHSWITCH_FAKE_STREAM",NULL,0) ||
		GetEnvironmentVariableW(L"COUCHSWITCH_TV_TEST_REGISTRY",NULL,0)) return(FALSE);
	MONITOR_JOB* Job = calloc(1, sizeof(*Job));
	if (!Job) return(FALSE);
	Job->Tv = *Tv;
	Job->Receiver = Receiver;
	Job->Ticket = InterlockedIncrement(&Generation);
	HANDLE Thread = CreateThread(NULL, 0, WatchMonitor, Job, 0, NULL);
	if (!Thread)
	{
		free(Job);
		return(FALSE);
	}
	CloseHandle(Thread);
	return(TRUE);
}
