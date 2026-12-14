// BtWake.h
// CouchSwitch - lets a game controller paired over Bluetooth wake the PC from sleep.
//
// Windows only lets a paired Bluetooth device wake the PC when its class of device is on
// a list, and the built-in list has keyboards and mice only. The Bluetooth enumerator
// (BthEnum.sys) reads a replacement list from
//   HKLM\SYSTEM\CurrentControlSet\Services\BTHPORT\Parameters\WaitWake Capable COD Masks
// when the adapter starts. The value is not documented: its name, place and format (eight
// bytes per entry, a mask and the value the masked class must equal, both big-endian)
// were read out of the driver. With game controllers on the list, a paired controller
// gets the usual "Allow this device to wake the computer" switch, which is off at first.
//
// Changing either needs administrator rights and the list a restart of Windows, so the
// app starts an elevated copy of itself for it (--bt-wake-enable / --bt-wake-disable).
// Only classic Bluetooth is concerned: Bluetooth LE controllers have the switch anyway.
#pragma once

#include <Windows.h>

typedef struct _BT_WAKE_STATE
{
	BOOL ListInstalled;   // Game controllers are on the list in the registry.
	DWORD Paired;         // Game controllers paired over classic Bluetooth.
	DWORD Present;        // Of those: known to Windows as a device right now.
	DWORD Capable;        // Of those: allowed to wake the PC (the list has taken effect).
	DWORD Armed;          // Of those: the wake switch is on.
	DWORD Switchable;     // Allowed, switch off, and connected: the switch can be turned on now.
} BT_WAKE_STATE;

// Reads the current state. Needs no special rights.
void BtWakeQuery(BT_WAKE_STATE* State);

// TRUE when turning the feature on (or off) has something left to do.
BOOL BtWakeNeedsChange(const BT_WAKE_STATE* State, BOOL Enable);

// One sentence for the settings window and the log.
void BtWakeDescribe(const BT_WAKE_STATE* State, wchar_t* Text, size_t TextCount);

// Starts an elevated copy of this program to turn the feature on or off and waits for it.
// Returns ERROR_SUCCESS, ERROR_SUCCESS_REBOOT_REQUIRED (done, the list takes effect after a
// restart), ERROR_CANCELLED (the person declined) or another error.
DWORD BtWakeChange(BOOL Enable, HWND Owner);

// The work itself, for the elevated copy. Same return values as BtWakeChange.
DWORD BtWakeApply(BOOL Enable);
