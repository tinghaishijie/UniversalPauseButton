#pragma once

#pragma warning(disable:4820) // padding in structures

#define VERSION L"2.0.0"
#define APPNAME L"CouchSwitch"

// What the app was called before it grew beyond pausing. Used once, to bring the old
// settings over and to clean up what the old name left behind.
#define LEGACY_APPNAME L"UniversalPauseButton"
#define LEGACY_LAUNCH_PROTOCOL L"universalpausebutton"

#include "Tv.h"
#include "Display.h"
#include "Cursor.h"
#include "FrameGen.h"

// Name of the named event that the Xbox Game Bar widget sets to toggle the pause
// state. It lives in the Global namespace so the widget's UWP AppContainer and this
// desktop process can share it within the interactive session.
#define PAUSE_SIGNAL_EVENT_NAME L"Global\\CouchSwitchPause"

// Second named event, same idea: the Game Bar widget sets it to switch the picture
// between the desk monitor and the TV. Must match SwitchEventName in MainWidget.xaml.cs.
#define SWITCH_SIGNAL_EVENT_NAME L"Global\\CouchSwitchDisplay"

// Three more, for the widget's TV volume row: one step down, one step up, mute on or off.
// Must match the names in MainWidget.xaml.cs.
#define VOLUME_DOWN_SIGNAL_EVENT_NAME L"Global\\CouchSwitchVolumeDown"
#define VOLUME_UP_SIGNAL_EVENT_NAME L"Global\\CouchSwitchVolumeUp"
#define MUTE_SIGNAL_EVENT_NAME L"Global\\CouchSwitchMute"

// One more, for the widget's frame generation row: press Lossless Scaling's shortcut for
// the game in front. Must match FrameGenEventName in MainWidget.xaml.cs. See FrameGen.h.
#define FRAMEGEN_SIGNAL_EVENT_NAME L"Global\\CouchSwitchFrameGen"

// The app publishes its current pause state (and paused process name) to a small file
// inside the Game Bar widget's own AppData LocalState folder, which the sandboxed UWP
// widget can read via ApplicationData.Current.LocalFolder without any capability. This
// is used instead of shared memory because a non-elevated desktop process cannot create
// a Global\ file-mapping section (that needs SeCreateGlobalPrivilege), whereas writing to
// the widget package's LocalState folder works for the interactive user.
// WIDGET_PACKAGE_NAME_PREFIX must match the <Identity Name="..."> in the widget's
// Package.appxmanifest; the actual folder has a publisher hash suffix we resolve at
// runtime. WIDGET_STATE_FILE_NAME must match the reader in MainWidget.xaml.cs.
#define WIDGET_PACKAGE_NAME_PREFIX L"49ea3fb1-1591-434f-99ae-afec90b1a17c_"
#define WIDGET_STATE_FILE_NAME L"state.dat"

// Private URI scheme the app registers (pointing at its own exe) so the Game Bar widget
// can start the app (XboxGameBarWidget.LaunchUriAsync) when it isn't already running. Must match
// the scheme used in the widget (MainWidget.xaml.cs).
#define WIDGET_LAUNCH_PROTOCOL L"couchswitch"

// The Lord's data types.
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned long u32;
typedef unsigned long long u64;
typedef signed char i8;
typedef signed short i16;
typedef signed long i32;
typedef signed long long i64;
typedef float f32;
typedef double f64;

// WARNING: Undocumented Win32 API functions!
typedef LONG(NTAPI* _NtSuspendProcess) (IN HANDLE ProcessHandle);
typedef LONG(NTAPI* _NtResumeProcess) (IN HANDLE ProcessHandle);
typedef HWND(NTAPI* _HungWindowFromGhostWindow) (IN HWND GhostWindowHandle);


_NtSuspendProcess NtSuspendProcess;
_NtResumeProcess NtResumeProcess;
_HungWindowFromGhostWindow HungWindowFromGhostWindow;

// Configurable registry settings.
typedef struct _CONFIG
{
	u32 Debug;
	u32 TrayIcon;
	u32 PauseKey;
	u32 PauseKeyModifiers;
	wchar_t ProcessNameToPause[128];
	u32 PauseOnSleep;
	u32 WidgetPause;
	u32 Autostart;
	u32 SteamSelectKeys;   // The controller's View ("Select") button opens Steam's Big Picture menus. See SteamKeys.h.
	u32 SteamHideXboxButton;   // Steam does not see the Xbox button, which then only opens Game Bar. See SteamKeys.h.
	u32 BtControllerWake;      // A controller paired over Bluetooth may wake the PC from sleep. See BtWake.h.
	u32 XboxModeSkipRestartPrompt;   // Windows enters Xbox Mode without asking to restart first. See Display.h.
	u32 HideIdleCursor;              // The mouse pointer is hidden while nobody moves it. See Cursor.h.
	u32 CursorIdleTimeoutMs;         // How long the pointer rests before it is hidden.
	u32 HideCursorOnlyInXboxMode;    // Only hide it in Xbox Mode (0: on the desktop as well).
	u32 EpicInSteam;                 // Installed Epic Games Store games are listed in Steam. See EpicSteam.h.
	// TV integration (network control of the TV, monitor <-> TV switching). See Tv.h.
	TV_CONFIG Tv;
} CONFIG;

// Function declarations.
u32 LoadRegistrySettings(void);
void MsgBox(const wchar_t* Message, const wchar_t* Caption, u32 Flags, ...);
void DbgPrint(const wchar_t* Message, ...);
LRESULT CALLBACK SysTrayCallback(_In_ HWND Window, _In_ UINT Message, _In_ WPARAM WParam, _In_ LPARAM LParam);
void HandlePauseKeyPress(void);
void UnpausePreviouslyPausedProcess(void);
u32 FindProcessIdByName(const wchar_t* ProcessName);
BOOL IsGameBarProcessId(u32 ProcessId);
void PauseProcessById(u32 ProcessId);
void HandleSystemSuspend(void);
void HandleSystemResume(void);
HANDLE CreatePauseSignalEvent(void);
void RegisterWidgetLaunchProtocol(void);
u32 UpdateAutostartRegistration(const CONFIG* Config);
void UpdateWidgetState(void);
void RepublishWidgetStateIfMissing(void);
void DeleteWidgetStateFile(void);
void GetProcessNameById(u32 ProcessId, wchar_t* Buffer, size_t BufferCount);
void CALLBACK ForegroundChangeProc(HWINEVENTHOOK Hook, DWORD Event, HWND Window, LONG IdObject, LONG IdChild, DWORD IdEventThread, DWORD EventTime);
void OpenSettings(void);
INT_PTR CALLBACK SettingsCallback(HWND Window, UINT Message, WPARAM WParam, LPARAM LParam);
BOOL SetTrayIconEnabled(BOOL Enabled);

// TV integration glue (Main.c). The TV itself lives in Tv.c, the screens in Display.c.
HANDLE CreateWidgetSignalEvent(const wchar_t* Name);
BOOL RunOneShotCommand(const wchar_t* CmdLine, int* ExitCode);
void StartTvJob(int Kind);
void CreateVolumeSignalEvents(void);
void CloseVolumeSignalEvents(void);
void HandleVolumeSignal(int Which);
void TvPowerNoticeStart(void);
void TvPowerNoticeStop(void);
void TvHandleSuspend(BOOL Direct);
void TvHandleResume(BOOL ByUser);
void TvHandleControllerAfterWake(LONG Wake);
void TvHandleShutdown(void);
void OpenTvSettings(HWND Owner);
INT_PTR CALLBACK TvSettingsCallback(HWND Window, UINT Message, WPARAM WParam, LPARAM LParam);
BOOL SaveSettings(const CONFIG* Config);
