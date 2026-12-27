// Tv.h
// CouchSwitch - network control of a Sony BRAVIA TV (the Windows stand-in
// for HDMI-CEC, which Windows does not expose), plus the stream guard.
#pragma once

#include <Windows.h>

// Settings for the TV integration. Stored next to the other settings under
// HKCU\Software\CouchSwitch, all prefixed "Tv".
typedef struct _TV_CONFIG
{
	DWORD Enabled;               // Master switch for everything TV-related.
	wchar_t Host[64];            // IP address or name of the TV, optionally "host:port".
	wchar_t Mac[24];             // MAC address, used to wake the TV's network interface.
	wchar_t PskProtected[1024];  // Pre-shared key, DPAPI-encrypted for this user, base64.
	DWORD HdmiPort;              // HDMI input on the TV this PC is plugged into.
	DWORD OffOnSleep;            // Turn the TV off when the PC goes to sleep.
	DWORD OnOnResume;            // Turn it back on (and select the input) on wake.
	DWORD OnAtStartup;           // Turn it on when the PC boots.
	DWORD OffOnShutdown;         // Turn it off when the PC shuts down.
	DWORD OnlyInXboxTvMode;      // Only do the above in Xbox Mode with the TV as the only display.
	DWORD WakeOnlyForUser;       // On wake, turn the TV on only once a person is there (not on Wake-on-LAN).
	DWORD StreamOnTv;         // Use the TV output, retaining its Windows mode.
	DWORD TabletWidth, TabletHeight, TabletHz, TabletHdr; // Only the tablet entry uses these.
	wchar_t MonitorId[16];       // How the TV shows up as a monitor: start of its model ID ("SNY").
	// Not about the TV, but about which screen is in use. See FrameGen.h.
	DWORD LsTargetFollowsScreen; // Lossless Scaling's target frame rate follows the screen.
	DWORD LsTargetOnTv;          // Target when the TV is the only output.
	DWORD LsTargetOnMonitor;     // Desktop monitor target.
	DWORD LsHdrFollowsScreen;    // Controls LS profiles independently of Windows HDR.
	DWORD LsHdrOnTv, LsHdrOnMonitor;
	DWORD LsTargetOnTablet, LsHdrOnTablet;
} TV_CONFIG;

// Result codes of the blocking TV calls.
#define TV_OK            0
#define TV_ERR_NETWORK  (-1)     // Could not reach the TV.
#define TV_ERR_AUTH      403     // The TV rejected the pre-shared key (or IP control is off).
#define TV_ERR_CONFIG   (-2)     // No TV address configured.
#define TV_ERR_OFF      (-3)     // The TV is in standby, where it accepts volume keys and ignores them.

void TvDefaults(TV_CONFIG* Tv);
DWORD TvLoadConfig(HKEY Key, TV_CONFIG* Tv);
DWORD TvSaveConfig(HKEY Key, const TV_CONFIG* Tv);
BOOL TvIsConfigured(const TV_CONFIG* Tv);
BOOL TvSetPsk(TV_CONFIG* Tv, const wchar_t* PlainKey);
BOOL TvImportCecMote(const wchar_t* JsonPath, TV_CONFIG* Tv);
const wchar_t* TvDescribeError(int Result);

// Single requests. All block for at most a few seconds.
int TvGetPower(const TV_CONFIG* Tv, BOOL* IsOn);
int TvSetPower(const TV_CONFIG* Tv, BOOL On, DWORD TimeoutMs);
int TvSetInput(const TV_CONFIG* Tv);
int TvVolumeStep(const TV_CONFIG* Tv, BOOL Up);
int TvMuteToggle(const TV_CONFIG* Tv);
int TvGetVolume(const TV_CONFIG* Tv, int* Volume, int* Muted);
int TvQuerySystem(const TV_CONFIG* Tv, wchar_t* Model, size_t ModelCount, wchar_t* Mac, size_t MacCount);
BOOL TvIsShowingPc(const TV_CONFIG* Tv);
BOOL TvIsShowingPcWithin(const TV_CONFIG* Tv, DWORD TimeoutMs);
BOOL TvIsOnPcInputWithin(const TV_CONFIG* Tv, DWORD TimeoutMs);

// When the current sign-in began (FILETIME units): the later of Windows' start and the
// user's sign-in.
ULONGLONG TvSessionStartTime(void);

// Network helpers.
BOOL TvSendWol(const wchar_t* Mac);
BOOL TvLookupMac(const wchar_t* Host, wchar_t* Mac, size_t MacCount);
BOOL TvDiscover(wchar_t* Host, size_t HostCount, DWORD WaitMs);

// Whole actions, with retries and logging. With StopIfStreaming the action gives up
// as soon as a game stream starts (the stream guard then wants the TV off).
BOOL TvTurnOn(const TV_CONFIG* Tv, DWORD TotalWaitMs, const wchar_t* Reason, BOOL StopIfStreaming);
// Streaming restores the Windows path between power-on and HDMI selection.
BOOL TvWakeUnless(const TV_CONFIG* Tv, DWORD TotalWaitMs, const wchar_t* Reason, BOOL (*Cancelled)(void));
BOOL TvSelectPcUnless(const TV_CONFIG* Tv, const wchar_t* Reason, BOOL (*Cancelled)(void));
BOOL TvTurnOff(const TV_CONFIG* Tv, DWORD TimeoutMs, const wchar_t* Reason);

// Stream guard: while a game stream (Sunshine / Apollo) is running the TV stays off.
// A stream counts as running when its start hook has run (TvStreamSet, until
// TvStreamClear) or when the streaming host has a client connected right now; the
// second covers a session that is resumed, for which the host runs no hook.
BOOL TvStreamIsActive(void);
BOOL TvStreamHookIsSet(void);
void TvStreamSet(void);
void TvStreamClear(void);

#define TV_STREAM_HOST_NONE   0   // The streaming host is not running.
#define TV_STREAM_HOST_IDLE   1   // Running, nobody connected.
#define TV_STREAM_HOST_CLIENT 2   // A client is connected.
// FirstPort (may be NULL) receives the first of the host's three stream ports.
int TvStreamHostState(USHORT* FirstPort);
// Query and wait on the configured portable host in the current user session.
HANDLE TvOpenStreamHost(const wchar_t* Exe);
// Only bind a new session when a single Sunshine host can be identified.
BOOL TvStreamHostIdentity(DWORD* Pid, FILETIME* Created);
void TvStreamDescribe(wchar_t* Text, size_t TextCount);


// Appends a line to %LOCALAPPDATA%\CouchSwitch\CouchSwitch.log and
// passes it to TvLogSink (the debug console) when that is set.
void TvLog(const wchar_t* Format, ...);
extern void (*TvLogSink)(const wchar_t* Line);
BOOL TvDataPath(const wchar_t* FileName, wchar_t* Path, size_t PathCount);
