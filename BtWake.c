// BtWake.c
// CouchSwitch - lets a game controller paired over Bluetooth wake the PC from sleep.
// See BtWake.h for what Windows needs for that and why.

#define COBJMACROS
#include <Windows.h>
#include <initguid.h>
#include <cfgmgr32.h>
#include <devpkey.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <wbemidl.h>
#include <stdio.h>
#include "BtWake.h"
#include "Tv.h"

#pragma comment(lib, "cfgmgr32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "wbemuuid.lib")
#pragma comment(lib, "shlwapi.lib")

#define BTHPORT_PARAMETERS L"SYSTEM\\CurrentControlSet\\Services\\BTHPORT\\Parameters"
#define LIST_VALUE L"WaitWake Capable COD Masks"
#define LIST_MAX_BYTES 0x140          // What the driver reads at most.
#define HID_SERVICE_PREFIX L"BTHENUM\\{00001124-0000-1000-8000-00805F9B34FB}"
#define HID_INPUT_PREFIX L"HID\\{00001124-0000-1000-8000-00805F9B34FB}"

// Class of device of a gamepad: major class "peripheral" (5), minor class "gamepad" (2).
// The mask covers the major and minor class and leaves the service bits out.
#define COD_CLASS_MASK 0x00001FFC
#define COD_GAMEPAD 0x00000508

// The list Windows uses when the value is absent: keyboards and mice.
static const BYTE gBuiltInList[] = { 0, 0, 0x1F, 0xFC, 0, 0, 0x05, 0x40,   0, 0, 0x1F, 0xFC, 0, 0, 0x05, 0x80 };
static const BYTE gGamepadEntry[] = { 0, 0, 0x1F, 0xFC, 0, 0, 0x05, 0x08 };

#define WAKE_FROM_ANY (PDCAP_WAKE_FROM_D0_SUPPORTED | PDCAP_WAKE_FROM_D1_SUPPORTED | PDCAP_WAKE_FROM_D2_SUPPORTED | PDCAP_WAKE_FROM_D3_SUPPORTED)

#define MAX_PADS 8
typedef struct _BT_PAD
{
	wchar_t Address[16];                    // As in the registry: twelve hex digits.
	BOOL Present;
	BOOL Capable;
	BOOL Armed;
	BOOL Connected;                         // The HID device under it is there right now.
	wchar_t InputId[MAX_DEVICE_ID_LEN];     // That HID device, which carries the wake switch.
} BT_PAD;

// ---- test hook -------------------------------------------------------------
// COUCHSWITCH_FAKE_BT_WAKE names a file that stands in for the whole system side: "on" in
// it means set up and working. With it set, nothing is elevated and Windows is not touched.

static BOOL FakePath(wchar_t* Path, DWORD PathCount)
{
	DWORD Length = GetEnvironmentVariableW(L"COUCHSWITCH_FAKE_BT_WAKE", Path, PathCount);
	return(Length > 0 && Length < PathCount);
}

static BOOL FakeIsOn(const wchar_t* Path)
{
	char Text[4] = { 0 };
	DWORD Read = 0;
	HANDLE File = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (File == INVALID_HANDLE_VALUE)
	{
		return(FALSE);
	}
	ReadFile(File, Text, sizeof(Text) - 1, &Read, NULL);
	CloseHandle(File);
	return(Text[0] == 'o' && Text[1] == 'n');
}

static DWORD FakeSet(const wchar_t* Path, BOOL On)
{
	DWORD Written = 0;
	HANDLE File = CreateFileW(Path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (File == INVALID_HANDLE_VALUE)
	{
		return(GetLastError());
	}
	WriteFile(File, On ? "on" : "off", On ? 2 : 3, &Written, NULL);
	CloseHandle(File);
	return(ERROR_SUCCESS);
}

// ---- the list --------------------------------------------------------------

static DWORD BigEndian(const BYTE* Bytes)
{
	return(((DWORD)Bytes[0] << 24) | ((DWORD)Bytes[1] << 16) | ((DWORD)Bytes[2] << 8) | Bytes[3]);
}

// Would a device of this class be let through by the list?
static BOOL ListAdmits(const BYTE* List, DWORD Bytes, DWORD ClassOfDevice)
{
	for (DWORD i = 0; i + 8 <= Bytes; i += 8)
	{
		if ((ClassOfDevice & BigEndian(List + i)) == BigEndian(List + i + 4))
		{
			return(TRUE);
		}
	}
	return(FALSE);
}

// Reads the list. Bytes is 0 when the value is absent (Windows then uses its built-in list).
static DWORD ReadList(HKEY Key, BYTE* List, DWORD* Bytes)
{
	DWORD Type = 0;
	*Bytes = LIST_MAX_BYTES;
	LONG Result = RegQueryValueExW(Key, LIST_VALUE, NULL, &Type, List, Bytes);
	if (Result == ERROR_FILE_NOT_FOUND || (Result == ERROR_SUCCESS && Type != REG_BINARY))
	{
		*Bytes = 0;
		return(ERROR_SUCCESS);
	}
	if (Result != ERROR_SUCCESS)
	{
		*Bytes = 0;
	}
	*Bytes -= *Bytes % 8;
	return((DWORD)Result);
}

// Adds game controllers to the list, or takes them out again. Changed tells whether the
// registry was written (and Windows needs a restart to pick it up).
static DWORD EditList(BOOL Enable, BOOL* Changed)
{
	BYTE List[LIST_MAX_BYTES + sizeof(gBuiltInList) + sizeof(gGamepadEntry)];
	DWORD Bytes = 0;
	HKEY Key = NULL;

	*Changed = FALSE;
	LONG Result = RegOpenKeyExW(HKEY_LOCAL_MACHINE, BTHPORT_PARAMETERS, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &Key);
	if (Result != ERROR_SUCCESS)
	{
		return((DWORD)Result);
	}
	Result = (LONG)ReadList(Key, List, &Bytes);
	if (Result == ERROR_SUCCESS && Enable && !ListAdmits(List, Bytes, COD_GAMEPAD))
	{
		if (Bytes == 0)
		{
			// Setting the value replaces the built-in list, so keyboards and mice go in too.
			memcpy(List, gBuiltInList, sizeof(gBuiltInList));
			Bytes = sizeof(gBuiltInList);
		}
		if (Bytes + sizeof(gGamepadEntry) > LIST_MAX_BYTES)
		{
			Result = ERROR_INSUFFICIENT_BUFFER;
		}
		else
		{
			memcpy(List + Bytes, gGamepadEntry, sizeof(gGamepadEntry));
			Bytes += sizeof(gGamepadEntry);
			Result = RegSetValueExW(Key, LIST_VALUE, 0, REG_BINARY, List, Bytes);
			*Changed = Result == ERROR_SUCCESS;
		}
	}
	else if (Result == ERROR_SUCCESS && !Enable && Bytes > 0)
	{
		// Take out exactly the entry this app adds; anything else on the list stays.
		DWORD Kept = 0;
		for (DWORD i = 0; i + 8 <= Bytes; i += 8)
		{
			if (memcmp(List + i, gGamepadEntry, sizeof(gGamepadEntry)) != 0)
			{
				memmove(List + Kept, List + i, 8);
				Kept += 8;
			}
		}
		if (Kept != Bytes)
		{
			// Back to exactly what Windows has built in: no value at all says the same.
			Result = (Kept == 0 || (Kept == sizeof(gBuiltInList) && memcmp(List, gBuiltInList, Kept) == 0)) ?
				RegDeleteValueW(Key, LIST_VALUE) :
				RegSetValueExW(Key, LIST_VALUE, 0, REG_BINARY, List, Kept);
			*Changed = Result == ERROR_SUCCESS;
		}
	}
	RegCloseKey(Key);
	return((DWORD)Result);
}

// ---- the paired controllers --------------------------------------------------

// Finds the HID device that belongs under the given Bluetooth device. It is only really
// there while the controller is connected; in between, Windows keeps it on record, with
// its settings, and that record is found here too.
static BOOL FindInputDevice(const wchar_t* ParentId, BT_PAD* Pad, DEVINST* Input)
{
	wchar_t* Ids = NULL;
	ULONG Length = 0;
	BOOL Found = FALSE;

	if (CM_Get_Device_ID_List_SizeW(&Length, L"HID", CM_GETIDLIST_FILTER_ENUMERATOR) != CR_SUCCESS || Length <= 1)
	{
		return(FALSE);
	}
	Ids = (wchar_t*)calloc(Length, sizeof(wchar_t));
	if (Ids != NULL && CM_Get_Device_ID_ListW(L"HID", Ids, Length, CM_GETIDLIST_FILTER_ENUMERATOR) == CR_SUCCESS)
	{
		for (const wchar_t* Id = Ids; *Id != L'\0' && !Found; Id += wcslen(Id) + 1)
		{
			wchar_t Parent[MAX_DEVICE_ID_LEN] = L"";
			ULONG Size = sizeof(Parent);
			ULONG Status = 0;
			ULONG Problem = 0;
			DEVPROPTYPE Type = 0;

			if (_wcsnicmp(Id, HID_INPUT_PREFIX, wcslen(HID_INPUT_PREFIX)) != 0 ||
				CM_Locate_DevNodeW(Input, (DEVINSTID_W)Id, CM_LOCATE_DEVNODE_PHANTOM) != CR_SUCCESS ||
				CM_Get_DevNode_PropertyW(*Input, &DEVPKEY_Device_Parent, &Type, (PBYTE)Parent, &Size, 0) != CR_SUCCESS ||
				Type != DEVPROP_TYPE_STRING || _wcsicmp(Parent, ParentId) != 0)
			{
				continue;
			}
			wcscpy_s(Pad->InputId, _countof(Pad->InputId), Id);
			Pad->Connected = CM_Get_DevNode_Status(&Status, &Problem, *Input, 0) == CR_SUCCESS;
			Found = TRUE;
		}
	}
	free(Ids);
	return(Found);
}

// Fills in what Windows says about the paired device with this Bluetooth address: is it
// there as a device, may it wake the PC, and is the switch of its HID device on.
static void InspectPad(BT_PAD* Pad, const wchar_t* DeviceIds)
{
	wchar_t Needle[24];
	swprintf_s(Needle, _countof(Needle), L"&%s_", Pad->Address);

	for (const wchar_t* Id = DeviceIds; *Id != L'\0'; Id += wcslen(Id) + 1)
	{
		DEVINST Device = 0;
		DEVINST Input = 0;
		CM_POWER_DATA Power = { 0 };
		ULONG Size = sizeof(Power);
		DEVPROPTYPE Type = 0;
		HKEY Key = NULL;

		if (_wcsnicmp(Id, HID_SERVICE_PREFIX, wcslen(HID_SERVICE_PREFIX)) != 0 || StrStrIW(Id, Needle) == NULL ||
			CM_Locate_DevNodeW(&Device, (DEVINSTID_W)Id, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS)
		{
			continue;
		}
		Pad->Present = TRUE;
		if (CM_Get_DevNode_PropertyW(Device, &DEVPKEY_Device_PowerData, &Type, (PBYTE)&Power, &Size, 0) == CR_SUCCESS)
		{
			Pad->Capable = (Power.PD_Capabilities & WAKE_FROM_ANY) != 0;
		}
		// The switch is kept as RemoteWakeEnabled in the HID device's own registry key, and
		// stays in force while the controller is off: that is when it has to work.
		if (FindInputDevice(Id, Pad, &Input) &&
			CM_Open_DevNode_Key(Input, KEY_QUERY_VALUE, 0, RegDisposition_OpenExisting, &Key, CM_REGISTRY_HARDWARE) == CR_SUCCESS)
		{
			DWORD Enabled = 0;
			DWORD Bytes = sizeof(Enabled);
			if (RegGetValueW(Key, NULL, L"RemoteWakeEnabled", RRF_RT_REG_DWORD, NULL, &Enabled, &Bytes) == ERROR_SUCCESS)
			{
				Pad->Armed = Pad->Capable && Enabled != 0;
			}
			RegCloseKey(Key);
		}
		return;
	}
}

// Lists the game controllers paired over classic Bluetooth. Returns how many.
static DWORD FindPads(BT_PAD* Pads, DWORD MaxPads)
{
	HKEY Devices = NULL;
	DWORD Count = 0;
	wchar_t* DeviceIds = NULL;
	ULONG IdsLength = 0;
	const ULONG Filter = CM_GETIDLIST_FILTER_ENUMERATOR | CM_GETIDLIST_FILTER_PRESENT;

	if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, BTHPORT_PARAMETERS L"\\Devices", 0, KEY_READ, &Devices) != ERROR_SUCCESS)
	{
		return(0);
	}
	for (DWORD i = 0; Count < MaxPads; i++)
	{
		wchar_t Address[32];
		DWORD Length = _countof(Address);
		DWORD ClassOfDevice = 0;
		DWORD Bytes = sizeof(ClassOfDevice);
		if (RegEnumKeyExW(Devices, i, Address, &Length, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
		{
			break;
		}
		// Bluetooth LE devices have no class of device here; they are not this app's concern.
		if (Length != 12 || RegGetValueW(Devices, Address, L"COD", RRF_RT_REG_DWORD, NULL, &ClassOfDevice, &Bytes) != ERROR_SUCCESS ||
			(ClassOfDevice & COD_CLASS_MASK) != COD_GAMEPAD)
		{
			continue;
		}
		ZeroMemory(&Pads[Count], sizeof(Pads[Count]));
		wcscpy_s(Pads[Count].Address, _countof(Pads[Count].Address), Address);
		Count++;
	}
	RegCloseKey(Devices);

	if (Count > 0 && CM_Get_Device_ID_List_SizeW(&IdsLength, L"BTHENUM", Filter) == CR_SUCCESS && IdsLength > 1)
	{
		DeviceIds = (wchar_t*)calloc(IdsLength, sizeof(wchar_t));
		if (DeviceIds != NULL && CM_Get_Device_ID_ListW(L"BTHENUM", DeviceIds, IdsLength, Filter) == CR_SUCCESS)
		{
			for (DWORD i = 0; i < Count; i++)
			{
				InspectPad(&Pads[i], DeviceIds);
			}
		}
		free(DeviceIds);
	}
	return(Count);
}

void BtWakeQuery(BT_WAKE_STATE* State)
{
	wchar_t Fake[MAX_PATH];
	BT_PAD Pads[MAX_PADS];
	BYTE List[LIST_MAX_BYTES];
	DWORD Bytes = 0;
	HKEY Key = NULL;

	ZeroMemory(State, sizeof(*State));
	if (FakePath(Fake, _countof(Fake)))
	{
		BOOL On = FakeIsOn(Fake);
		State->ListInstalled = On;
		State->Paired = State->Present = 1;
		State->Capable = State->Armed = On ? 1 : 0;
		return;
	}
	if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, BTHPORT_PARAMETERS, 0, KEY_QUERY_VALUE, &Key) == ERROR_SUCCESS)
	{
		State->ListInstalled = ReadList(Key, List, &Bytes) == ERROR_SUCCESS && ListAdmits(List, Bytes, COD_GAMEPAD);
		RegCloseKey(Key);
	}
	State->Paired = FindPads(Pads, _countof(Pads));
	for (DWORD i = 0; i < State->Paired; i++)
	{
		State->Present += Pads[i].Present ? 1 : 0;
		State->Capable += Pads[i].Capable ? 1 : 0;
		State->Armed += Pads[i].Armed ? 1 : 0;
		State->Switchable += (Pads[i].Capable && !Pads[i].Armed && Pads[i].Connected) ? 1 : 0;
	}
}

BOOL BtWakeNeedsChange(const BT_WAKE_STATE* State, BOOL Enable)
{
	return(Enable ? (!State->ListInstalled || State->Switchable > 0) : (State->ListInstalled || State->Armed > 0));
}

void BtWakeDescribe(const BT_WAKE_STATE* State, wchar_t* Text, size_t TextCount)
{
	if (!State->ListInstalled)
	{
		wcscpy_s(Text, TextCount, L"Not set up: Windows only lets Bluetooth keyboards and mice wake the PC.");
	}
	else if (State->Paired == 0)
	{
		wcscpy_s(Text, TextCount, L"Set up. No controller is paired over Bluetooth yet.");
	}
	else if (State->Armed > 0)
	{
		swprintf_s(Text, TextCount, L"Ready: %lu Bluetooth controller%s can wake the PC.", State->Armed, State->Armed == 1 ? L"" : L"s");
	}
	else if (State->Capable > 0)
	{
		wcscpy_s(Text, TextCount, State->Switchable > 0 ?
			L"The controller's wake switch is off. Save again to turn it on." :
			L"Connect the controller, then save again to turn its wake switch on.");
	}
	else if (State->Present > 0)
	{
		wcscpy_s(Text, TextCount, L"Restart Windows to finish. Then connect the controller and save again.");
	}
	else
	{
		wcscpy_s(Text, TextCount, L"Set up, but the paired controller is not known to Windows right now.");
	}
}

// ---- the wake switch ---------------------------------------------------------

// Turns the "Allow this device to wake the computer" switch of the given HID devices on
// or off, the way Device Manager does: through the MSPower_DeviceWakeEnable WMI class.
// Returns how many were changed. Needs administrator rights.
static DWORD SetWakeSwitches(const BT_PAD* Pads, DWORD Count, BOOL Enable)
{
	IWbemLocator* Locator = NULL;
	IWbemServices* Services = NULL;
	IEnumWbemClassObject* Instances = NULL;
	DWORD Changed = 0;
	BSTR Namespace = SysAllocString(L"ROOT\\WMI");
	BSTR Language = SysAllocString(L"WQL");
	BSTR Query = SysAllocString(L"SELECT * FROM MSPower_DeviceWakeEnable");
	HRESULT Initialized = CoInitializeEx(NULL, COINIT_MULTITHREADED);

	if (Namespace != NULL && Language != NULL && Query != NULL &&
		SUCCEEDED(CoCreateInstance(&CLSID_WbemLocator, NULL, CLSCTX_INPROC_SERVER, &IID_IWbemLocator, (void**)&Locator)) &&
		SUCCEEDED(IWbemLocator_ConnectServer(Locator, Namespace, NULL, NULL, NULL, 0, NULL, NULL, &Services)) &&
		SUCCEEDED(CoSetProxyBlanket((IUnknown*)Services, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, NULL,
			RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE)) &&
		SUCCEEDED(IWbemServices_ExecQuery(Services, Language, Query, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, NULL, &Instances)))
	{
		IWbemClassObject* Instance = NULL;
		ULONG Returned = 0;
		while (IEnumWbemClassObject_Next(Instances, 10000, 1, &Instance, &Returned) == S_OK && Returned == 1)
		{
			VARIANT Name;
			VariantInit(&Name);
			if (SUCCEEDED(IWbemClassObject_Get(Instance, L"InstanceName", 0, &Name, NULL, NULL)) && V_VT(&Name) == VT_BSTR)
			{
				for (DWORD i = 0; i < Count; i++)
				{
					// The instance is named after the device, with "_0" added.
					size_t Length = wcslen(Pads[i].InputId);
					if (Length > 0 && Pads[i].Connected && Pads[i].Capable && Pads[i].Armed != Enable &&
						_wcsnicmp(V_BSTR(&Name), Pads[i].InputId, Length) == 0 && V_BSTR(&Name)[Length] == L'_')
					{
						VARIANT Value;
						VariantInit(&Value);
						V_VT(&Value) = VT_BOOL;
						V_BOOL(&Value) = Enable ? VARIANT_TRUE : VARIANT_FALSE;
						if (SUCCEEDED(IWbemClassObject_Put(Instance, L"Enable", 0, &Value, 0)) &&
							SUCCEEDED(IWbemServices_PutInstance(Services, Instance, WBEM_FLAG_UPDATE_ONLY, NULL, NULL)))
						{
							Changed++;
						}
						break;
					}
				}
			}
			VariantClear(&Name);
			IWbemClassObject_Release(Instance);
		}
	}
	if (Instances != NULL) IEnumWbemClassObject_Release(Instances);
	if (Services != NULL) IWbemServices_Release(Services);
	if (Locator != NULL) IWbemLocator_Release(Locator);
	SysFreeString(Namespace);
	SysFreeString(Language);
	SysFreeString(Query);
	if (SUCCEEDED(Initialized))
	{
		CoUninitialize();
	}
	return(Changed);
}

// ---- turning it on and off -----------------------------------------------------

DWORD BtWakeApply(BOOL Enable)
{
	BT_PAD Pads[MAX_PADS];
	BOOL ListChanged = FALSE;
	DWORD Result = EditList(Enable, &ListChanged);

	if (Result != ERROR_SUCCESS)
	{
		TvLog(L"Bluetooth controller wake: could not change Windows' list of devices that may wake the PC (error %lu).", Result);
		return(Result);
	}
	DWORD Count = FindPads(Pads, _countof(Pads));
	DWORD Switched = SetWakeSwitches(Pads, Count, Enable);
	TvLog(L"Bluetooth controller wake turned %s: list %s, %lu wake switch%s changed%s.",
		Enable ? L"on" : L"off", ListChanged ? L"changed" : L"already as wanted", Switched, Switched == 1 ? L"" : L"es",
		ListChanged ? L"; restart Windows for the list to take effect" : L"");
	return(ListChanged ? ERROR_SUCCESS_REBOOT_REQUIRED : ERROR_SUCCESS);
}

DWORD BtWakeChange(BOOL Enable, HWND Owner)
{
	wchar_t Fake[MAX_PATH];
	wchar_t ExePath[MAX_PATH];
	SHELLEXECUTEINFOW Launch = { sizeof(Launch) };
	DWORD ExitCode = ERROR_GEN_FAILURE;

	if (FakePath(Fake, _countof(Fake)))
	{
		return(FakeSet(Fake, Enable));
	}
	DWORD Length = GetModuleFileNameW(NULL, ExePath, _countof(ExePath));
	if (Length == 0 || Length >= _countof(ExePath))
	{
		return(ERROR_FILENAME_EXCED_RANGE);
	}
	Launch.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
	Launch.hwnd = Owner;
	Launch.lpVerb = L"runas";
	Launch.lpFile = ExePath;
	Launch.lpParameters = Enable ? L"--bt-wake-enable" : L"--bt-wake-disable";
	Launch.nShow = SW_HIDE;
	if (!ShellExecuteExW(&Launch))
	{
		return(GetLastError());   // ERROR_CANCELLED: the person said no to the elevation prompt.
	}
	if (Launch.hProcess == NULL)
	{
		return(ERROR_GEN_FAILURE);
	}
	if (WaitForSingleObject(Launch.hProcess, 60000) != WAIT_OBJECT_0 || !GetExitCodeProcess(Launch.hProcess, &ExitCode))
	{
		ExitCode = ERROR_TIMEOUT;
	}
	CloseHandle(Launch.hProcess);
	return(ExitCode);
}
