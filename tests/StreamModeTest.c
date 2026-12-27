// From a VS developer prompt, build with Display.c, Tv.c and TabletDisplay.c, /DUNICODE
// /D_UNICODE and user32.lib advapi32.lib shell32.lib. No display changes.
#include <assert.h>
#include <stdio.h>
#include "../Display.h"
static BOOL OnTv, Connected, Ignore, Sleeping, Reject;
static int Switches, Queries;
static BOOL TvOnly(const TV_CONFIG* Tv) { ++Queries; return OnTv; }
static BOOL ConnectedTv(const TV_CONFIG* Tv, BOOL WantTv) { assert(WantTv); return Connected; }
static LONG Route(const TV_CONFIG* Tv, BOOL ToTv, BOOL Validate)
{
	assert(ToTv && !Validate);
	++Switches;
	if (Reject) return ERROR_ACCESS_DENIED;
	if (!Ignore) OnTv = TRUE;
	return ERROR_SUCCESS;
}
static int Releases;
static BOOL ReleasePanel(void) { assert(OnTv); ++Releases; return TRUE; }
#include "../TabletDisplay.h"
static LONG RejectCreate(const TV_CONFIG* Tv, BOOL Create, BOOL* Created)
{
	assert(Create);
	*Created = FALSE;
	return ERROR_DEVICE_NOT_CONNECTED;
}
#define TabletConnect RejectCreate
#define TabletRelease(id) ReleasePanel()
#define DisplayTvIsOnly TvOnly
#define DisplayTargetConnected ConnectedTv
#define DisplaySwitch Route
#define DisplayFakeMode() (-1)
#define Sleep(ms) ((void)0)
#define GetFileAttributesW(f) (Sleeping ? 0 : INVALID_FILE_ATTRIBUTES)
// A failed create must not even attempt to read the session or adopt a panel.
#define TvDataPath(n,p,c) ((void)(p), abort(), FALSE)
#define TvLog(...) ((void)0)
#include "../Stream.c"
void FrameGenFollowScreen(const TV_CONFIG* Tv) {}
HWND SteamBigPictureWindow(void) { return NULL; }
HWND SteamStreamForeground(BOOL Resident) { abort(); }
BOOL SteamReturnToApp(STREAM_APP App) { abort(); }
BOOL SteamFitBigPicture(HWND Window) { return TRUE; }
void WindowLayoutBefore(void) {}
void WindowLayoutAfter(BOOL ReturningToMonitor) { assert(!ReturningToMonitor); }

int main(void)
{
	TV_CONFIG tv = {0};
	tv.StreamOnTv = TRUE;
	assert(ConnectTablet(&tv, TRUE) == ERROR_DEVICE_NOT_CONNECTED && !Releases);
	puts("PASS: failed driver create cannot take ownership of a different panel");
	OnTv = TRUE;
	assert(EnsureTvOutput(&tv) == ERROR_SUCCESS && !Switches);
	puts("PASS: active TV needs no switch or reconfiguration");
	OnTv = FALSE;
	assert(EnsureTvOutput(&tv) == ERROR_NOT_FOUND && !Switches);
	Connected = TRUE;
	Reject = TRUE;
	assert(EnsureTvOutput(&tv) == ERROR_ACCESS_DENIED && Switches == 1);
	Reject = FALSE;
	Ignore = TRUE;
	assert(EnsureTvOutput(&tv) == ERROR_TIMEOUT && Switches == 2);
	Ignore = FALSE;
	Queries = 0;
	assert(EnsureTvOutput(&tv) == ERROR_SUCCESS && Switches == 3 && Queries == 3);
	assert(EnsureTvOutput(&tv) == ERROR_SUCCESS && Switches == 3);
	puts("PASS: missing TV, rejected request, timeout, stable TV and no duplicate route");
	TABLET_ID Owned = {0};
	OnTv = Connected = FALSE;
	assert(!ReturnFromTablet(&tv, FALSE, &Owned) && !Releases && Switches == 3);
	Connected = TRUE;
	assert(ReturnFromTablet(&tv, FALSE, &Owned) && Releases == 1 && Switches == 4);
	assert(ReturnFromTablet(&tv, FALSE, NULL) && Releases == 1 && Switches == 4);
	puts("PASS: retain tablet until HDMI returns, release only with ownership");
	return 0;
}
