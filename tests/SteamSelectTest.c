// cl /nologo /Gy /I. tests\SteamSelectTest.c user32.lib advapi32.lib shell32.lib /link /OPT:REF
// Exercise the real worker with simulated input, focus changes and shortcut output.
#ifdef NDEBUG
#error Build this test with assertions enabled.
#endif
#include <Windows.h>
#include <Xinput.h>
#include <assert.h>
#include <stdio.h>

static volatile LONG Reads, Buttons, Registered, Menu, Quick, IdleWaits;

static DWORD WINAPI Pad(DWORD Slot, XINPUT_STATE* State)
{
	if (Slot) return ERROR_DEVICE_NOT_CONNECTED;
	State->Gamepad.wButtons = (WORD)Buttons;
	InterlockedIncrement(&Reads);
	return ERROR_SUCCESS;
}

static BOOL Registration(PCRAWINPUTDEVICE Devices, UINT Count, UINT Size)
{
	assert(Count == 2 && Size == sizeof(*Devices));
	InterlockedExchange(&Registered, (Devices[0].dwFlags & RIDEV_REMOVE) == 0);
	return TRUE;
}

static UINT Shortcut(UINT Count, LPINPUT Inputs, int Size)
{
	assert(Count == 2 && Size == sizeof(*Inputs));
	if (!(Inputs[0].ki.dwFlags & KEYEVENTF_KEYUP))
	{
		assert(Inputs[0].ki.wVk == VK_CONTROL);
		assert(Inputs[1].ki.wVk == '1' || Inputs[1].ki.wVk == '2');
		InterlockedIncrement(Inputs[1].ki.wVk == '1' ? &Menu : &Quick);
	}
	return Count;
}

static DWORD TestWait(HANDLE Event, DWORD Timeout)
{
	if (Timeout == INFINITE) InterlockedIncrement(&IdleWaits);
	return WaitForSingleObject(Event, Timeout);
}

static volatile LONG Recoveries;
static BOOL TestRecovery(HWND Receiver, UINT Msg)
{
	assert(Receiver == (HWND)42 && Msg == WM_APP + 27);
	InterlockedIncrement(&Recoveries);
	return TRUE;
}
#define PostMessageW(w,m,p,l) TestRecovery(w,m)
#define RegisterRawInputDevices Registration
#define SendInput Shortcut
#define WaitForSingleObject TestWait
#include "../SteamKeys.c"

void TvLog(const wchar_t* Format, ...) { (void)Format; }
BOOL XboxModeQuery(void) { abort(); }
BOOL XboxModeAvailable(void) { abort(); }
int DisplayFakeMode(void) { return 1; }
BOOL TvStreamHookIsSet(void) { abort(); }
BOOL StreamPending(void) { abort(); }

static void Focus(const wchar_t* Target)
{
	assert(SetEnvironmentVariableW(L"COUCHSWITCH_FAKE_FOREGROUND", Target));
	SteamKeysForegroundChanged();
}

static void ExpectActive(void)
{
	LONG Before = Reads;
	for (int i = 0; i < 200 && Reads < Before + 3; ++i) Sleep(10);
	assert(Registered && Reads >= Before + 3);
}

static void ExpectIdle(void)
{
	for (int i = 0; i < 200 && (Registered || !IdleWaits); ++i) Sleep(10);
	assert(!Registered && IdleWaits);
	LONG Before = Reads;
	Sleep(350);
	assert(!Registered && Reads == Before);
}

static void Hold(WORD Value, DWORD Duration)
{
	InterlockedExchange(&Buttons, Value);
	Sleep(Duration);
	InterlockedExchange(&Buttons, 0);
	Sleep(150);
}

int main(void)
{
	SetEnvironmentVariableW(L"COUCHSWITCH_FAKE_PAD", NULL);
	gGetState = Pad;
	Focus(L"game");
	SteamKeysEnable(TRUE);
	ExpectIdle();
	Hold(XINPUT_GAMEPAD_BACK, 650);
	assert(!Reads && !Menu && !Quick);

	Focus(L"bigpicture");
	ExpectActive();
	Hold(XINPUT_GAMEPAD_BACK, 120);
	assert(Menu == 1 && !Quick);
	Hold(XINPUT_GAMEPAD_BACK, 700);
	assert(Menu == 1 && Quick == 1);
	Hold(XINPUT_GAMEPAD_BACK | XINPUT_GAMEPAD_A, 650);
	assert(Menu == 1 && Quick == 1);

	// Leave midway through a hold, then return without releasing it.
	InterlockedExchange(&Buttons, XINPUT_GAMEPAD_BACK);
	Sleep(100);
	Focus(L"game");
	ExpectIdle();
	Focus(L"bigpicture");
	ExpectActive();
	Sleep(650);
	InterlockedExchange(&Buttons, 0);
	Sleep(150);
	assert(Menu == 1 && Quick == 1);
	Hold(XINPUT_GAMEPAD_BACK, 120);
	assert(Menu == 2 && Quick == 1);

	Focus(L"gamebar");
	ExpectIdle();
	Focus(L"desktop");
	ExpectIdle();
	Focus(L"bigpicture");
	ExpectActive();
	SteamPictureSuspend(TRUE);
	ExpectIdle();
	SteamPictureSuspend(FALSE);
	ExpectActive();
	SteamKeysEnable(FALSE);
	ExpectIdle();
	SteamKeysEnable(TRUE);
	ExpectActive();
	SteamKeysEnable(FALSE);
	ExpectIdle();
	assert(Menu == 2 && Quick == 1);

	// A foreground event arrived too early. Steam becomes recognizable
	// without sending another event. The existing window check must recover.
	Focus(L"desktop");
	SteamKeysEnable(TRUE);
	ExpectIdle();
	assert(SetEnvironmentVariableW(L"COUCHSWITCH_FAKE_FOREGROUND", L"bigpicture"));
	ReconcileSelectFocus(TRUE);
	ExpectActive();
	Hold(XINPUT_GAMEPAD_BACK, 120);
	assert(Menu == 3 && Quick == 1);
	InterlockedExchange(&Buttons, XINPUT_GAMEPAD_BACK);
	Sleep(280);
	ReconcileSelectFocus(TRUE);  // Stable focus must not cancel a long hold.
	Sleep(420);
	InterlockedExchange(&Buttons, 0);
	Sleep(150);
	assert(Menu == 3 && Quick == 2);

	assert(SetEnvironmentVariableW(L"COUCHSWITCH_FAKE_FOREGROUND", L"game"));
	ReconcileSelectFocus(FALSE);
	ExpectIdle();
	SteamKeysEnable(FALSE);
	assert(SetEnvironmentVariableW(L"COUCHSWITCH_FAKE_FOREGROUND", L"bigpicture"));
	ReconcileSelectFocus(TRUE);
	ExpectIdle();
	puts("PASS: short, long, chord, hold across focus, idle, suspend, settings, missed focus recovery");
	RECOVERY_HOLD h = {0};
	for (int i=0; i<5000; i+=100) assert(!HoldForTv(&h, 1, i));
	assert(!HoldForTv(&h, 2, 5000)); // changing controllers restarts the clock
	assert(!HoldForTv(&h, 2, 12000)); // long gap cannot count as time held
	assert(!HoldForTv(&h, 0, 12001));
	for(int i=0; i<5000; i+=100) assert(!HoldForTv(&h, 2, 13000+i));
	assert(HoldForTv(&h, 2, 18000) && !HoldForTv(&h, 2, 18100));
	assert(!HoldForTv(&h, 0, 18200) && !h.Fired);
	Focus(L"game");
	SteamKeysRecovery((HWND)42);
	ExpectActive();
	Hold(RECOVERY_BUTTONS, 300);
	assert(!Recoveries);
	Hold(RECOVERY_BUTTONS | XINPUT_GAMEPAD_A, 200);
	assert(!Recoveries);
	Hold(RECOVERY_BUTTONS, 5550);
	assert(Recoveries == 1 && Menu == 3 && Quick == 2);
	SteamKeysRecovery(NULL);
	ExpectIdle();
	puts("PASS: independent 5-second TV shortcut in game, once per hold, idle after return");
	return 0;
}
