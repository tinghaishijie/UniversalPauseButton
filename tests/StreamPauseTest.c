// Run with the same build flags as StreamModeTest.c. Real session files in
// a private directory, simulated host state, display and TV power calls.
#include <assert.h>
#include <stdio.h>
#include "../Display.h"
#include "../Stream.h"
#include <shellapi.h>
static LONG Wakes, Inputs, Changes;
static volatile LONG MockPid = 100, CreatedAt = 123;
static BOOL VirtualOnly;
static BOOL Identity(DWORD* Pid, FILETIME* Created)
{
	if (!MockPid) return FALSE;
	*Pid = MockPid;
	*Created = (FILETIME){(DWORD)CreatedAt, 0};
	return TRUE;
}
#define TvStreamHostIdentity Identity
#define DisplayCurrentTarget(t) (VirtualOnly ? DISPLAY_TARGET_VIRTUAL : DisplayCurrentTarget(t))
#define DisplaySwitchMode(t,which) (abort(), FALSE)
static ULONGLONG Jump;
static BOOL MockWake(BOOL (*Cancelled)(void))
{
	if (Cancelled()) return FALSE;
	InterlockedIncrement(&Wakes);
	return TRUE;
}
static BOOL SelectInput(BOOL (*Cancelled)(void))
{
	if (Cancelled()) return FALSE;
	InterlockedIncrement(&Inputs);
	return TRUE;
}
#define GetTickCount64() (GetTickCount64() + Jump)
#define TvIsShowingPcWithin(t,ms) FALSE
#define TvWakeUnless(t,ms,r,c) MockWake(c)
#define TvSelectPcUnless(t,r,c) SelectInput(c)
#define CreateProcessW(...) FALSE
#define RegOpenKeyExW(...) ERROR_FILE_NOT_FOUND
#define CreateMutexW(a,b,c) CreateMutexW(a,b,L"Local\\CouchSwitch.StreamPauseTestLock")
#define OpenEventW(a,b,c) OpenEventW(a,b,L"Local\\CouchSwitch.StreamPauseTestEvent")
#include "../Stream.c"
void FrameGenFollowScreen(const TV_CONFIG* Tv) { InterlockedIncrement(&Changes); }
HWND SteamBigPictureWindow(void) { abort(); }
HWND SteamStreamForeground(BOOL Resident) { abort(); }
BOOL SteamReturnToApp(STREAM_APP App) { abort(); }
BOOL SteamFitBigPicture(HWND Window) { abort(); }
void WindowLayoutBefore(void) { assert(DisplayFakeMode() >= 0); }
void WindowLayoutAfter(BOOL ReturningToMonitor) { assert(DisplayFakeMode() >= 0 && !ReturningToMonitor); }

int main(void)
{
	wchar_t Dir[MAX_PATH], Client[MAX_PATH], Temp[MAX_PATH];
	assert(GetTempPathW(MAX_PATH, Temp));
	assert(GetTempFileNameW(Temp,L"csp",0,Dir) && DeleteFileW(Dir) && CreateDirectoryW(Dir,NULL));
	assert(SetEnvironmentVariableW(L"COUCHSWITCH_DATA_DIR",Dir));
	assert(SetEnvironmentVariableW(L"COUCHSWITCH_FAKE_TV_MODE",L"1"));
	assert(TvDataPath(L"client",Client,MAX_PATH));
	assert(SetEnvironmentVariableW(L"COUCHSWITCH_FAKE_STREAM",Client));
	TV_CONFIG Tv;
	TvDefaults(&Tv);
	Tv.Enabled = TRUE;
	wcscpy_s(Tv.Host, _countof(Tv.Host), L"localhost");
	HANDLE Event = CreateEventW(NULL,FALSE,FALSE,L"Local\\CouchSwitch.StreamPauseTestEvent");
	assert(Event && Mark(L"client") && StreamStart(&Tv)==0);
	ULONGLONG Session = SessionTime();
	assert(Session && CreateThread(NULL,0,WatchThread,Event,0,NULL));
	Sleep(1200);
	Remove(L"client");
	Jump = 65000;
	Sleep(2400);
	assert(SessionTime()==Session && TvStreamHookIsSet() && !Wakes && !Inputs);
	puts("PASS: pause past idle and handshake deadlines keeps TV off");
	assert(Mark(L"client"));
	Sleep(1900);
	assert(SessionTime()==Session && !Wakes && !Inputs);
	Remove(L"client");
	Sleep(3000);
	assert(SessionTime()==Session && !Wakes && !Inputs);
	assert(StreamEnd(&Tv)==0 && !StreamPending() && !TvStreamHookIsSet());
	assert(Wakes==1 && Inputs==1 && !FileExists(WATCH_FILE));
	assert(StreamEnd(&Tv)==0 && Wakes==1 && Inputs==1);
	puts("PASS: resume and second pause stay dark; explicit Undo wakes and selects HDMI once");
	assert(StreamStart(&Tv)==0);
	assert(Mark(L"client.stopped"));
	Sleep(4500);
	assert(!StreamPending() && !TvStreamHookIsSet() && !FileExists(WATCH_FILE) && Wakes==1 && Inputs==1);
	Remove(L"client.stopped");
	puts("PASS: host loss clears the session silently");
	assert(StreamStart(&Tv)==0);
	assert(Mark(SLEEP_FILE));
	assert(StreamEnd(&Tv)==0 && Wakes==1);
	Sleep(1800);
	assert(!StreamPending() && Wakes==1 && Inputs==1);
	puts("PASS: Undo during sleep cannot wake the TV");
	// App-specific Do and Undo must never change another entry's session.
	assert(Tv.TabletWidth == 3040 && Tv.TabletHeight == 1904 && Tv.TabletHz == 165 && Tv.TabletHdr);
	assert(Tv.LsTargetOnTablet == 165 && Tv.LsHdrOnTablet);
	assert(Mark(L"client") && StreamTabletStart(&Tv)==0);
	Session = SessionTime();
	assert(Session && TabletWatch() && StreamSettledTarget(&Tv)==DISPLAY_TARGET_VIRTUAL);
	assert(StreamStart(&Tv)!=0 && StreamEnd(&Tv)==0 && SessionTime()==Session);
	assert(StreamTabletStart(&Tv)==0 && SessionTime()==Session);
	Sleep(1100);
	Remove(L"client");
	Sleep(3100);
	assert(SessionTime()==Session && TabletWatch() && Wakes==1);
	assert(Mark(L"client"));
	Sleep(2000);
	assert(SessionTime()==Session && StreamSettledTarget(&Tv)==DISPLAY_TARGET_VIRTUAL);
	Remove(L"client");
	assert(StreamTabletEnd(&Tv)==0 && !StreamPending() && !FileExists(WATCH_FILE));
	assert(StreamSettledTarget(&Tv)==DISPLAY_TARGET_TV && Wakes==2 && Inputs==2);
	assert(StreamStart(&Tv)==0 && !TabletWatch());
	assert(StreamTabletStart(&Tv)!=0 && StreamTabletEnd(&Tv)==0 && StreamPending());
	assert(StreamEnd(&Tv)==0 && !StreamPending() && Wakes==3 && Inputs==3);
	puts("PASS: tablet pause, resume, profile isolation, wrong Undo and return to TV");
	assert(StreamTabletStart(&Tv)==0 && Mark(L"client.stopped"));
	Sleep(4200);
	assert(!StreamPending() && !FileExists(WATCH_FILE) && Wakes==3 && Inputs==3);
	Remove(L"client.stopped");
	puts("PASS: abnormal tablet exit returns to the TV output without waking it");
	// Simulate a monitor at launch, then Xbox Mode on the destination.
	// No real devices or network calls are used in this test.
	for (int tablet = 0; tablet <= 1; ++tablet)
	{
		LONG before = Wakes;
		assert(SetEnvironmentVariableW(L"COUCHSWITCH_FAKE_TV_MODE", L"0"));
		assert(StartMode(&Tv, tablet) == 0 && StreamPending());
		assert(SetEnvironmentVariableW(L"COUCHSWITCH_FAKE_TV_MODE", L"1"));
		assert(EndMode(&Tv, tablet) == 0 && !StreamPending());
		assert(Wakes == before + 1 && Inputs == Wakes);
		assert(EndMode(&Tv, tablet) == 0 && Wakes == before + 1);

		assert(SetEnvironmentVariableW(L"COUCHSWITCH_FAKE_TV_MODE", L"0"));
		assert(StartMode(&Tv, tablet) == 0 && StreamPending());
		assert(SetEnvironmentVariableW(L"COUCHSWITCH_FAKE_TV_MODE", L"1"));
		BOOL follow = FALSE;
		assert(StreamSuspend(&Tv, &follow) && follow);
		TvStreamClear();
		assert(EndMode(&Tv, tablet) == 0 && StreamPending());
		StreamResume();
		for (int i = 0; i < 60 && StreamPending(); ++i) Sleep(100);
		assert(!StreamPending() && !StreamSleepRequested() && !FileExists(WATCH_FILE));
		assert(Wakes == before + 1 && Inputs == Wakes);
	}
	puts("PASS: desk to either profile, explicit exit wakes once, local wake eligible, sleep cleanup stays dark");
	// Replace Sunshine without giving the watcher even one "no host" poll.
	LONG before = Wakes;
	assert(StreamTabletStart(&Tv) == 0);
	assert(FileExists(BACKUP_FILE));
	Remove(STATE_FILE);
	assert(StreamPending() && StreamSettledTarget(&Tv) == DISPLAY_TARGET_VIRTUAL);
	MockPid = 0;
	Jump += 120000;
	Sleep(2100);
	assert(StreamPending() && Wakes == before); // inaccessible identity is inconclusive
	MockPid = 100;
	CreatedAt++; // even the same PID may have been recycled
	for (int i=0; i<45 && StreamPending(); ++i) Sleep(100);
	assert(!StreamPending() && !FileExists(WATCH_FILE) && Wakes == before);
	puts("PASS: lost primary record, unknown identity, PID reuse and rapid host restart");

	assert(StreamTabletStart(&Tv) == 0);
	assert(Mark(STATE_FILE)); // truncated record
	before++;
	assert(StreamTabletEnd(&Tv) == 0 && !StreamPending() && Wakes == before);
	assert(Mark(L"client") && StreamTabletStart(&Tv) == 0);
	MockPid++;
	Sleep(2000);
	assert(StreamPending() && Wakes == before); // no automatic takeover of a live client
	Remove(L"client");
	for (int i=0; i<45 && StreamPending(); ++i) Sleep(100);
	assert(!StreamPending() && Wakes == before);
	puts("PASS: truncated record recovers from backup, replacement while streaming waits for idle");

	VirtualOnly = TRUE;
	LONG n = Changes;
	assert(Mark(L"client"));
	ScheduleRecoveryCheck(1);
	Sleep(1900);
	assert(Changes == n);
	Remove(L"client");
	ScheduleRecoveryCheck(1);
	for (int i=0; i<40 && Changes==n; ++i) Sleep(100);
	assert(Changes == n+1 && Wakes == before);
	assert(StreamTabletStart(&Tv) == 0);
	assert(RecoverOutput(&Tv, FALSE) && StreamPending());
	before++;
	assert(StreamEmergencyTv(&Tv) && !StreamPending() && Wakes == before);
	assert(Inputs == Wakes && !FileExists(WATCH_FILE));
	assert(StreamTabletStart(&Tv) == 0);
	assert(Mark(STATE_FILE) && Mark(BACKUP_FILE));
	assert(RecoverOutput(&Tv, FALSE) && StreamPending() && TabletWatch());
	assert(StreamEnd(&Tv) == 0 && StreamPending() && TabletWatch());
	before++;
	assert(StreamTabletEnd(&Tv) == 0 && !StreamPending() && Wakes == before);
	assert(!TvStreamHookIsSet() && !FileExists(WATCH_FILE));
	assert(StreamTabletStart(&Tv) == 0);
	Remove(STATE_FILE);
	Remove(BACKUP_FILE);
	assert(RecoverOutput(&Tv, FALSE) && TabletWatch() && TvStreamHookIsSet());
	before++;
	assert(StreamEmergencyTv(&Tv) && Wakes == before && Inputs == Wakes);
	assert(!FileExists(WATCH_FILE) && !TvStreamHookIsSet());
	puts("PASS: double record loss preserves pause, matching Undo and manual TV recovery");
	assert(StreamTabletStart(&Tv) == 0);
	HANDLE Guard = LockStream();
	assert(Guard && StreamSuspend(&Tv, NULL));
	assert(!StreamEmergencyTv(&Tv) && StreamSleepRequested() && Wakes == before);
	StreamResume();
	// Simulate a stale sleep marker while the physical output is still unavailable.
	before++;
	assert(StreamEmergencyTv(&Tv) && !StreamSleepRequested() && !StreamPending());
	assert(Wakes == before && Inputs == Wakes);
	UnlockStream(Guard);
	puts("PASS: emergency return blocked during suspend and available after wake with pending cleanup");
	VirtualOnly = FALSE;
	assert(StreamEmergencyTv(&Tv) && Wakes == before);
	puts("PASS: orphan-only recovery, active client guard, emergency override and physical TV no-op");
	Remove(L"CouchSwitch.log");
	RemoveDirectoryW(Dir);
	return 0;
}
