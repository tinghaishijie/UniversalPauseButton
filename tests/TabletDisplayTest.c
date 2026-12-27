// Simulated CCD mode verification only. No driver command or physical display changes.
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
#define QueryDisplayConfig QueryMode
#define SetDisplayConfig ApplyMode
#define DisplayIsZako IsPanel
#define DisplayFakeMode() (-1)
#define Sleep(ms) ((void)0)
#include "../TabletDisplay.c"
BOOL StreamSleepRequested(void) { return Sleeping; }
void TvLog(const wchar_t* Format, ...) { (void)Format; }
BOOL DisplaySameTarget(const DISPLAYCONFIG_PATH_INFO* a, const DISPLAYCONFIG_PATH_INFO* b)
{
	return a->targetInfo.id == b->targetInfo.id;
}
LONG DisplayQueryPaths(UINT32 Flags, DISPLAYCONFIG_PATH_INFO** Paths, UINT32* Count)
{
	(void)Flags; (void)Paths; (void)Count;
	abort();
}

int main(void)
{
	TABLET_ID owner = { {123,0}, 7, L"DISPLAY#test" }, other = owner;
	assert(SamePanel(&owner, &other) && !SamePanel(NULL, &other));
	other.Target++;
	assert(!SamePanel(&owner, &other));
	other = owner;
	other.Adapter.HighPart++;
	assert(!SamePanel(&owner, &other));
	other = owner;
	other.Device[8] = L'X';
	assert(!SamePanel(&owner, &other));
	ZeroMemory(&other, sizeof(other));
	assert(!SamePanel(&other, &other));
	puts("PASS: reject unowned, different adapter, target and monitor path");
	TV_CONFIG tv = {0};
	tv.TabletWidth = Width = 3040;
	tv.TabletHeight = Height = 1904;
	tv.TabletHz = Hz = 165;
	Physical = TRUE; RememberTablet(&tv); Physical = FALSE;
	ExtraOutput = TRUE; RememberTablet(&tv); ExtraOutput = FALSE;
	Sleeping = TRUE; RememberTablet(&tv); Sleeping = FALSE;
	Width = 800; RememberTablet(&tv); Width = tv.TabletWidth;
	Height = 1440; RememberTablet(&tv); Height = tv.TabletHeight;
	Hz = 60; RememberTablet(&tv); Hz = tv.TabletHz;
	assert(!Writes);
	RememberTablet(&tv);
	assert(Saved && Writes == 1);
	RememberTablet(&tv);
	assert(Writes == 1);
	Saved = FALSE;
	Reject = TRUE; RememberTablet(&tv); Reject = FALSE;
	assert(!Saved && Writes == 2);
	Ignore = TRUE; RememberTablet(&tv);
	assert(!Saved && Writes == 3);
	puts("PASS: save verified 3040x1904@165 only, no TV, sleep or transitional mode writes, bounded retries");
}
