// No real displays, processes or power states are changed by this test.
#include <assert.h>
#include <stdio.h>
#include <Windows.h>
static ULONGLONG Clock;
static int Switches, Published, Scenario;
static LPARAM Status;
static BOOL Streaming;
static void Delay(DWORD Ms) { Clock += Ms; }
static ULONGLONG Millis(void) { return Clock; }
static BOOL Publish(HWND Receiver, UINT Message, WPARAM Ticket, LPARAM Param)
{
	(void)Receiver; (void)Message; (void)Ticket;
	Status = Param;
	Published++;
	return TRUE;
}
#define Sleep Delay
#define GetTickCount64 Millis
#define PostMessageW Publish
#include "../MonitorReturn.c"
#undef Sleep
#undef GetTickCount64
#undef PostMessageW

int DisplayFakeMode(void) { return 1; }
BOOL TvStreamHookIsSet(void) { return FALSE; }
BOOL StreamPending(void) { return Streaming && Clock >= 4000; }
BOOL XboxModeQuery(void) { return FALSE; }
void TvLog(const wchar_t* Format, ...) { (void)Format; }
int DisplayCurrentTarget(const TV_CONFIG* Tv)
{
	(void)Tv;
	if (Clock < 2500 || Scenario == 3 || (Scenario == 0 && Switches > 0)) return DISPLAY_TARGET_MONITOR;
	return DISPLAY_TARGET_TV;
}
BOOL DisplayTargetConnected(const TV_CONFIG* Tv, BOOL WantTv)
{
	(void)Tv;
	assert(!WantTv);
	return Clock >= 8000 && Scenario != 2;
}
LONG DisplaySwitch(const TV_CONFIG* Tv, BOOL ToTv, BOOL Validate)
{
	(void)Tv;
	assert(!ToTv && !Validate && Clock >= 8650);
	++Switches;
	return Scenario == 1 ? ERROR_NOT_FOUND : ERROR_SUCCESS;
}

static void ExerciseWorker(int Mode, BOOL CancelForStream, int Expected, LPARAM ExpectedStatus)
{
	Clock = 0;
	Scenario = Mode;
	Streaming = CancelForStream;
	Switches = Published = 0;
	MONITOR_JOB* Job = calloc(1, sizeof(*Job));
	assert(Job);
	Job->Ticket = Generation;
	WatchMonitor(Job);
	assert(Published == 1 && Switches == Expected);
	assert(Status == ExpectedStatus);
	assert(Clock <= RETURN_TIMEOUT_MS + 350);
}

int main(void)
{
	const int Desk = DISPLAY_TARGET_MONITOR, Tv = DISPLAY_TARGET_TV;
	RETURN_STATE S = {0};
	S.Start = 1000;
	assert(Step(&S,1100,Desk,TRUE,FALSE) == WAIT_LINK);
	assert(Step(&S,10900,Desk,TRUE,FALSE) == WAIT_LINK);
	assert(Step(&S,11000,Desk,TRUE,FALSE) == STABLE);
	assert(S.Attempts == 0);
	// Observed twice during DP wake, including a short false reconnect.
	S = (RETURN_STATE){0};
	S.Start = 1000;
	assert(Step(&S,1200,Desk,TRUE,FALSE) == WAIT_LINK);
	assert(Step(&S,3000,Tv,FALSE,FALSE) == WAIT_LINK);
	assert(Step(&S,3600,Tv,TRUE,FALSE) == WAIT_LINK);
	assert(Step(&S,4100,Tv,TRUE,FALSE) == WAIT_LINK);
	assert(Step(&S,4200,Desk,TRUE,FALSE) == WAIT_LINK);
	assert(Step(&S,5400,Tv,FALSE,FALSE) == WAIT_LINK);
	assert(Step(&S,7700,Tv,FALSE,FALSE) == WAIT_LINK);
	assert(Step(&S,32000,Tv,TRUE,FALSE) == WAIT_LINK);
	assert(Step(&S,32700,Tv,TRUE,FALSE) == APPLY_DESK);
	assert(Step(&S,32900,Desk,TRUE,FALSE) == WAIT_LINK);
	assert(Step(&S,36200,Desk,TRUE,FALSE) == WAIT_LINK);
	assert(Step(&S,37000,Desk,TRUE,FALSE) == STABLE);
	assert(S.Attempts == 1);
	// Never keep reapplying if the monitor is gone or Windows refuses.
	S = (RETURN_STATE){0};
	assert(Step(&S,45100,Tv,FALSE,FALSE) == GIVE_UP);
	assert(!S.Attempts);
	assert(Step(&S,1000,Tv,TRUE,FALSE) == WAIT_LINK);
	assert(Step(&S,1700,Tv,TRUE,FALSE) == APPLY_DESK);
	assert(Step(&S,1800,Tv,TRUE,FALSE) == WAIT_LINK);
	assert(Step(&S,2500,Tv,TRUE,FALSE) == WAIT_LINK);
	assert(Step(&S,5700,Tv,TRUE,FALSE) == APPLY_DESK);
	assert(Step(&S,5800,Tv,TRUE,FALSE) == WAIT_LINK);
	assert(Step(&S,9700,Tv,TRUE,FALSE) == APPLY_DESK);
	assert(Step(&S,9800,Tv,TRUE,FALSE) == WAIT_LINK);
	assert(Step(&S,15000,Tv,TRUE,FALSE) == GIVE_UP);
	assert(S.Attempts == 3);
	assert(Step(&S,15500,DISPLAY_TARGET_VIRTUAL,TRUE,FALSE) == CANCEL);
	assert(Step(&S,15500,Tv,TRUE,TRUE) == CANCEL);
	assert(MonitorReturnFinished(0));
	MonitorReturnCancel();
	assert(!MonitorReturnFinished(0) && MonitorReturnFinished(1));
	ExerciseWorker(0, FALSE, 1, DESK_STABLE | DESK_RECHECK_RATE); // Reconnected after a dropout.
	ExerciseWorker(1, FALSE, 3, 0); // Windows refused all switch requests.
	ExerciseWorker(2, FALSE, 0, 0); // Cable never returned.
	ExerciseWorker(0, TRUE, 0, 0);  // A new client took over.
	ExerciseWorker(3, FALSE, 0, DESK_STABLE); // Stable throughout, no frame rate recheck needed.
	puts("PASS: full worker replay, stable return, two dropouts, delayed reconnect, cooldown, timeout, retry limit, cancel and stale ticket");
	return 0;
}
