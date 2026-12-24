// From a VS developer prompt, build with Display.c and Tv.c, /DUNICODE
// /D_UNICODE and user32.lib advapi32.lib shell32.lib. No display changes.
#include <assert.h>
#include <stdio.h>
#include "../Display.h"
static DWORD Width, Height, Hz;
static BOOL Saved, Physical, ExtraOutput, Sleeping, Reject, Ignore;
static int Writes;
static LONG QueryMode(UINT32 flags, UINT32* count, DISPLAYCONFIG_PATH_INFO* path,
	UINT32* modeCount, DISPLAYCONFIG_MODE_INFO* modes, DISPLAYCONFIG_TOPOLOGY_ID* topology)
{
	BOOL database = flags == QDC_DATABASE_CURRENT;
	assert(database || flags == QDC_ONLY_ACTIVE_PATHS);
	assert(database == (topology != NULL));
	assert(*count == 1 && *modeCount >= 1);
	if (ExtraOutput || (database && !Saved)) return ERROR_INSUFFICIENT_BUFFER;
	ZeroMemory(path, sizeof(*path));
	path->targetInfo.id = 42;
	path->targetInfo.refreshRate.Numerator = Hz;
	path->targetInfo.refreshRate.Denominator = 1;
	*modeCount = 1;
	ZeroMemory(modes, sizeof(*modes));
	modes->infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
	modes->sourceMode.width = Width;
	modes->sourceMode.height = Height;
	return ERROR_SUCCESS;
}
static LONG ApplyMode(UINT32 count, DISPLAYCONFIG_PATH_INFO* path, UINT32 modeCount,
	DISPLAYCONFIG_MODE_INFO* modes, UINT32 flags)
{
	assert(count == 1 && path->targetInfo.id == 42 && !Physical && !ExtraOutput);
	assert(modeCount == 1 && modes->sourceMode.width == Width && modes->sourceMode.height == Height);
	assert(flags == (SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_SAVE_TO_DATABASE));
	Writes++;
	if (Reject) return ERROR_ACCESS_DENIED;
	if (!Ignore) Saved = TRUE;
	return ERROR_SUCCESS;
}
static BOOL IsPanel(const DISPLAYCONFIG_PATH_INFO* path) { return !Physical; }
static DWORD Attributes(const wchar_t* file) { return Sleeping ? 0 : INVALID_FILE_ATTRIBUTES; }
static BOOL DataPath(const wchar_t* name, wchar_t* path, size_t size) { return TRUE; }
static void LogMode(const wchar_t* fmt, ...) { (void)fmt; }
#define QueryDisplayConfig QueryMode
#define SetDisplayConfig ApplyMode
#define DisplayIsZako IsPanel
#define GetFileAttributesW Attributes
#define TvDataPath DataPath
#define TvLog LogMode
#define DisplayFakeMode() (-1)
#include "../Stream.c"
void FrameGenFollowScreen(const TV_CONFIG* Tv) { abort(); }
HWND SteamBigPictureWindow(void) { abort(); }
BOOL SteamFitBigPicture(HWND Window) { abort(); }
void WindowLayoutBefore(void) { abort(); }
void WindowLayoutAfter(BOOL ReturningToMonitor) { abort(); }

int main(void)
{
	SCREENS original = { 0 };
	original.BigPicture = BP_OPEN;
	original.Xbox = TRUE;
	assert(!RestoreXbox(&original, RESTORE_SILENT));
	assert(!RestoreXbox(&original, RESTORE_UNDO));
	assert(RestoreXbox(&original, RESTORE_ROLLBACK));
	original.TvOnly = TRUE;
	original.Xbox = FALSE;
	original.BigPicture = BP_CLOSED;
	assert(RestoreXbox(&original, RESTORE_SILENT));
	assert(RestoreXbox(&original, RESTORE_IDLE));
	assert(!RestoreXbox(&original, RESTORE_ROLLBACK));
	puts("PASS: wake and disconnect follow verified output, failed launch follows snapshot");
	TV_CONFIG tv = { 0 };
	tv.StreamHz = Hz = 165;
	tv.StreamWidth = Width = 2560;
	tv.StreamHeight = Height = 1600;
	RememberTablet(&tv, FALSE);
	Physical = TRUE; RememberTablet(&tv, TRUE); Physical = FALSE;
	ExtraOutput = TRUE; RememberTablet(&tv, TRUE); ExtraOutput = FALSE;
	Sleeping = TRUE; RememberTablet(&tv, TRUE); Sleeping = FALSE;
	Width = 800; RememberTablet(&tv, TRUE); Width = tv.StreamWidth;
	Height = 1440; RememberTablet(&tv, TRUE); Height = tv.StreamHeight;
	Hz = 30; RememberTablet(&tv, TRUE); Hz = tv.StreamHz;
	assert(!Writes);
	puts("PASS: no writes for existing, physical, extended, sleeping or mismatched displays");
	RememberTablet(&tv, TRUE);
	assert(Writes == 1 && Saved);
	RememberTablet(&tv, TRUE);
	assert(Writes == 1);
	puts("PASS: save 2560x1600@165 even when live mode matches, no duplicate writes");
	Saved = FALSE;
	tv.StreamWidth = Width = 3040;
	tv.StreamHeight = Height = 1904;
	RememberTablet(&tv, TRUE);
	assert(Writes == 2 && Saved);
	puts("PASS: save 3040x1904@165");
	Saved = FALSE;
	Reject = TRUE; RememberTablet(&tv, TRUE); Reject = FALSE;
	assert(Writes == 3 && !Saved);
	Ignore = TRUE; RememberTablet(&tv, TRUE);
	assert(Writes == 4 && !Saved);
	puts("PASS: rejected or unconfirmed saves do not loop");
	return 0;
}
