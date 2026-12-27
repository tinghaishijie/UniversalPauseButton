// Run with the same build flags as StreamModeTest.c. Real session files in
// a private directory, simulated host state, display and TV power calls.
#include <assert.h>
#include <stdio.h>
#include "../Display.h"
#include "../Stream.h"
#include <shellapi.h>
static LONG Wakes, Inputs;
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
#define TvIsConfigured(t) TRUE
#define TvIsShowingPcWithin(t,ms) FALSE
#define TvWakeUnless(t,ms,r,c) MockWake(c)
#define TvSelectPcUnless(t,r,c) SelectInput(c)
#define CreateProcessW(...) FALSE
#define RegOpenKeyExW(...) ERROR_FILE_NOT_FOUND
#define CreateMutexW(a,b,c) CreateMutexW(a,b,L"Local\\CouchSwitch.StreamPauseTestLock")
#define OpenEventW(a,b,c) OpenEventW(a,b,L"Local\\CouchSwitch.StreamPauseTestEvent")
#include "../Stream.c"
void FrameGenFollowScreen(const TV_CONFIG* Tv) {}
HWND SteamBigPictureWindow(void) { abort(); }
HWND SteamStreamForeground(BOOL Resident) { abort(); }
BOOL SteamReturnToApp(STREAM_APP App) { abort(); }
BOOL SteamFitBigPicture(HWND Window) { abort(); }
void WindowLayoutBefore(void) { abort(); }
void WindowLayoutAfter(BOOL ReturningToMonitor) { abort(); }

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
	Remove(L"CouchSwitch.log");
	RemoveDirectoryW(Dir);
	return 0;
}
