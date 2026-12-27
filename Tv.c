// Tv.c
// CouchSwitch - network control of a Sony BRAVIA TV.
//
// Windows has no API for HDMI-CEC, so instead of CEC this talks to the TV over the
// LAN using the BRAVIA REST API (JSON-RPC over HTTP, authenticated with a pre-shared
// key) and, as a fallback for volume, IRCC remote-control codes.

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define _WINSOCK_DEPRECATED_NO_WARNINGS

#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <winhttp.h>
#include <wincrypt.h>
#include <iphlpapi.h>
#include <tlhelp32.h>
#include <shlobj.h>
#include <wtsapi32.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Tv.h"

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "wtsapi32.lib")

// Extra entropy mixed into the DPAPI encryption of the pre-shared key. Kept identical
// to the earlier standalone tool (cec-mote-win) so its saved key can be imported as-is.
#define TV_PSK_ENTROPY "cec-mote-win/psk/v1"

#define IRCC_VOLUME_UP   "AAAAAQAAAAEAAAASAw=="
#define IRCC_VOLUME_DOWN "AAAAAQAAAAEAAAATAw=="
#define IRCC_MUTE        "AAAAAQAAAAEAAAAUAw=="

#define SSDP_SEARCH_TARGET "urn:schemas-sony-com:service:ScalarWebAPI:1"

void (*TvLogSink)(const wchar_t* Line) = NULL;
static SRWLOCK gLogLock = SRWLOCK_INIT;

// ---- data folder, log, stream guard ---------------------------------------

// Builds the path of a file in the app's data folder. COUCHSWITCH_DATA_DIR overrides the
// folder so tests can run without touching the real log and stream flag.
BOOL TvDataPath(const wchar_t* FileName, wchar_t* Path, size_t PathCount)
{
	wchar_t Folder[MAX_PATH];
	DWORD Length = GetEnvironmentVariableW(L"COUCHSWITCH_DATA_DIR", Folder, _countof(Folder));
	if (Length == 0 || Length >= _countof(Folder))
	{
		wchar_t Base[MAX_PATH];
		if (FAILED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA | CSIDL_FLAG_CREATE, NULL, 0, Base)))
		{
			return(FALSE);
		}
		if (swprintf_s(Folder, _countof(Folder), L"%s\\CouchSwitch", Base) < 0)
		{
			return(FALSE);
		}
	}
	CreateDirectoryW(Folder, NULL);
	return(swprintf_s(Path, PathCount, L"%s\\%s", Folder, FileName) >= 0);
}

void TvLog(const wchar_t* Format, ...)
{
	wchar_t Message[768];
	va_list Args;
	va_start(Args, Format);
	_vsnwprintf_s(Message, _countof(Message), _TRUNCATE, Format, Args);
	va_end(Args);

	if (TvLogSink != NULL)
	{
		TvLogSink(Message);
	}

	wchar_t Path[MAX_PATH];
	if (!TvDataPath(L"CouchSwitch.log", Path, _countof(Path)))
	{
		return;
	}

	SYSTEMTIME Time;
	GetLocalTime(&Time);
	wchar_t Line[900];
	int LineLength = swprintf_s(Line, _countof(Line), L"%04d-%02d-%02d %02d:%02d:%02d  %s\r\n",
		Time.wYear, Time.wMonth, Time.wDay, Time.wHour, Time.wMinute, Time.wSecond, Message);
	if (LineLength < 0)
	{
		return;
	}
	char Utf8[2800];
	int Utf8Length = WideCharToMultiByte(CP_UTF8, 0, Line, LineLength, Utf8, sizeof(Utf8), NULL, NULL);
	if (Utf8Length <= 0)
	{
		return;
	}

	AcquireSRWLockExclusive(&gLogLock);
	WIN32_FILE_ATTRIBUTE_DATA Info;
	if (GetFileAttributesExW(Path, GetFileExInfoStandard, &Info) && Info.nFileSizeLow > 512 * 1024)
	{
		wchar_t Old[MAX_PATH];
		if (swprintf_s(Old, _countof(Old), L"%s.old", Path) >= 0)
		{
			MoveFileExW(Path, Old, MOVEFILE_REPLACE_EXISTING);
		}
	}
	HANDLE File = CreateFileW(Path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
		OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (File != INVALID_HANDLE_VALUE)
	{
		DWORD Written = 0;
		WriteFile(File, Utf8, (DWORD)Utf8Length, &Written, NULL);
		CloseHandle(File);
	}
	ReleaseSRWLockExclusive(&gLogLock);
}

static BOOL StreamFlagPath(wchar_t* Path, size_t PathCount)
{
	return(TvDataPath(L"stream.active", Path, PathCount));
}

// ---- is a client connected to the streaming host right now? -----------------
//
// The start hook alone cannot answer that: Sunshine only runs it when an app is
// launched. A client that reconnects to a session it left - after the PC slept and
// woke, say - resumes it, and no hook runs. So the host itself is looked at as well.
// Sunshine (and Apollo, same program name) opens its video, control and audio ports,
// three UDP ports in a row, when the first client connects and closes them when the
// last one has gone; idle, it has no UDP port open at all.

// Testing aid: COUCHSWITCH_FAKE_STREAM names a file that stands in for the streaming
// host. A client is connected while the file exists; the real host is not looked at.
static BOOL FakeStreamPath(wchar_t* Path, DWORD PathCount)
{
	DWORD Length = GetEnvironmentVariableW(L"COUCHSWITCH_FAKE_STREAM", Path, PathCount);
	return(Length > 0 && Length < PathCount);
}

static int StreamHostProcesses(DWORD* Ids, int Maximum)
{
	int Count = 0;
	HANDLE Snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (Snapshot == INVALID_HANDLE_VALUE)
	{
		return(0);
	}
	PROCESSENTRY32W Entry = { sizeof(Entry) };
	if (Process32FirstW(Snapshot, &Entry))
	{
		do
		{
			if (Count < Maximum && _wcsicmp(Entry.szExeFile, L"sunshine.exe") == 0)
			{
				Ids[Count++] = Entry.th32ProcessID;
			}
		} while (Process32NextW(Snapshot, &Entry));
	}
	CloseHandle(Snapshot);
	return(Count);
}

BOOL TvStreamHostIdentity(DWORD* Pid, FILETIME* Created)
{
	wchar_t Fake[MAX_PATH];
	DWORD Ids[2];
	if (FakeStreamPath(Fake, _countof(Fake)) || StreamHostProcesses(Ids, 2) != 1) return FALSE;
	HANDLE Host = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, Ids[0]);
	if (!Host) return FALSE;
	FILETIME Start, Exit, Kernel, User;
	BOOL Ok = GetProcessTimes(Host, &Start, &Exit, &Kernel, &User);
	CloseHandle(Host);
	if (!Ok) return FALSE;
	*Pid = Ids[0];
	*Created = Start;
	return TRUE;
}

HANDLE TvOpenStreamHost(const wchar_t* Exe)
{
	DWORD Ids[8], Session;
	if (!Exe[0] || !ProcessIdToSessionId(GetCurrentProcessId(), &Session) || !Session) return(NULL);
	int Count = StreamHostProcesses(Ids, _countof(Ids));
	for (int i = 0; i < Count; i++)
	{
		DWORD Other;
		if (!ProcessIdToSessionId(Ids[i], &Other) || Other != Session) continue;
		HANDLE Process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, Ids[i]);
		if (!Process) continue;
		wchar_t Path[MAX_PATH];
		DWORD Length = _countof(Path);
		if (QueryFullProcessImageNameW(Process, 0, Path, &Length) && !_wcsicmp(Path, Exe)) return(Process);
		CloseHandle(Process);
	}
	return(NULL);
}

// The system's list of open UDP ports with their owning processes, for IPv4 or IPv6.
static void* UdpPortTable(ULONG Family)
{
	void* Table = NULL;
	ULONG Size = 0;
	for (int Attempt = 0; Attempt < 4; Attempt++)
	{
		DWORD Result = GetExtendedUdpTable(Table, &Size, FALSE, Family, UDP_TABLE_OWNER_PID, 0);
		if (Result == NO_ERROR && Table != NULL)
		{
			return(Table);
		}
		free(Table);
		Table = NULL;
		if (Result != ERROR_INSUFFICIENT_BUFFER || Size == 0)
		{
			return(NULL);
		}
		Table = malloc(Size);
		if (Table == NULL)
		{
			return(NULL);
		}
	}
	free(Table);
	return(NULL);
}

static void NotePort(USHORT* Ports, int* Count, int Maximum, const DWORD* Ids, int IdCount, DWORD Owner, DWORD NetworkPort)
{
	for (int i = 0; i < IdCount; i++)
	{
		if (Ids[i] == Owner && *Count < Maximum)
		{
			Ports[(*Count)++] = ntohs((u_short)NetworkPort);
			return;
		}
	}
}

int TvStreamHostState(USHORT* FirstPort)
{
	wchar_t Fake[MAX_PATH];
	DWORD Ids[8];
	USHORT Ports[64];
	int PortCount = 0;

	if (FirstPort != NULL)
	{
		*FirstPort = 0;
	}
	if (FakeStreamPath(Fake, _countof(Fake)))
	{
		wchar_t Stopped[MAX_PATH];
		if (swprintf_s(Stopped, _countof(Stopped), L"%s.stopped", Fake) > 0 &&
			GetFileAttributesW(Stopped) != INVALID_FILE_ATTRIBUTES) return(TV_STREAM_HOST_NONE);
		return(GetFileAttributesW(Fake) != INVALID_FILE_ATTRIBUTES ? TV_STREAM_HOST_CLIENT : TV_STREAM_HOST_IDLE);
	}

	int IdCount = StreamHostProcesses(Ids, _countof(Ids));
	if (IdCount == 0)
	{
		return(TV_STREAM_HOST_NONE);
	}

	MIB_UDPTABLE_OWNER_PID* Table4 = (MIB_UDPTABLE_OWNER_PID*)UdpPortTable(AF_INET);
	if (Table4 != NULL)
	{
		for (DWORD i = 0; i < Table4->dwNumEntries; i++)
		{
			NotePort(Ports, &PortCount, _countof(Ports), Ids, IdCount, Table4->table[i].dwOwningPid, Table4->table[i].dwLocalPort);
		}
		free(Table4);
	}
	MIB_UDP6TABLE_OWNER_PID* Table6 = (MIB_UDP6TABLE_OWNER_PID*)UdpPortTable(AF_INET6);
	if (Table6 != NULL)
	{
		for (DWORD i = 0; i < Table6->dwNumEntries; i++)
		{
			NotePort(Ports, &PortCount, _countof(Ports), Ids, IdCount, Table6->table[i].dwOwningPid, Table6->table[i].dwLocalPort);
		}
		free(Table6);
	}

	for (int i = 0; i < PortCount; i++)
	{
		BOOL Next = FALSE;
		BOOL Third = FALSE;
		for (int j = 0; j < PortCount; j++)
		{
			Next = Next || Ports[j] == Ports[i] + 1;
			Third = Third || Ports[j] == Ports[i] + 2;
		}
		if (Next && Third)
		{
			if (FirstPort != NULL)
			{
				*FirstPort = Ports[i];
			}
			return(TV_STREAM_HOST_CLIENT);
		}
	}
	return(TV_STREAM_HOST_IDLE);
}

BOOL TvStreamIsActive(void)
{
	return(TvStreamHookIsSet() || TvStreamHostState(NULL) == TV_STREAM_HOST_CLIENT);
}

void TvStreamDescribe(wchar_t* Text, size_t TextCount)
{
	USHORT FirstPort = 0;
	wchar_t Host[96];
	switch (TvStreamHostState(&FirstPort))
	{
		case TV_STREAM_HOST_CLIENT:
			if (FirstPort != 0)
			{
				swprintf_s(Host, _countof(Host), L"has a client connected (UDP ports %u to %u)", FirstPort, FirstPort + 2);
			}
			else
			{
				wcscpy_s(Host, _countof(Host), L"has a client connected (simulated)");
			}
			break;
		case TV_STREAM_HOST_IDLE:
			wcscpy_s(Host, _countof(Host), L"is running, no client connected");
			break;
		default:
			wcscpy_s(Host, _countof(Host), L"is not running");
			break;
	}
	swprintf_s(Text, TextCount, L"start hook %s; streaming host (sunshine.exe) %s",
		TvStreamHookIsSet() ? L"has run" : L"has not run", Host);
}

// When the current sign-in began, as a FILETIME value: the later of Windows' start and
// the user's sign-in. Windows' start alone is not enough: with Fast Startup a shutdown
// hibernates the kernel, so the tick count carries on across it and "since boot" can be
// days, although the user's session and everything in it are new.
ULONGLONG TvSessionStartTime(void)
{
	FILETIME Now;
	ULARGE_INTEGER NowTicks;
	WTSINFOW* Info = NULL;
	DWORD Bytes = 0;

	GetSystemTimeAsFileTime(&Now);
	NowTicks.LowPart = Now.dwLowDateTime;
	NowTicks.HighPart = Now.dwHighDateTime;
	ULONGLONG Start = NowTicks.QuadPart - GetTickCount64() * 10000ULL;
	if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSSessionInfo, (LPWSTR*)&Info, &Bytes))
	{
		if (Info != NULL && Bytes >= sizeof(*Info) &&
			(ULONGLONG)Info->LogonTime.QuadPart > Start && (ULONGLONG)Info->LogonTime.QuadPart <= NowTicks.QuadPart)
		{
			Start = (ULONGLONG)Info->LogonTime.QuadPart;
		}
		WTSFreeMemory(Info);
	}
	return(Start);
}

// A flag left over from before this sign-in does not count: the stream that set it is
// certainly gone.
BOOL TvStreamHookIsSet(void)
{
	wchar_t Path[MAX_PATH];
	WIN32_FILE_ATTRIBUTE_DATA Info;
	if (!StreamFlagPath(Path, _countof(Path)) || !GetFileAttributesExW(Path, GetFileExInfoStandard, &Info))
	{
		return(FALSE);
	}

	ULARGE_INTEGER WriteTicks;
	WriteTicks.LowPart = Info.ftLastWriteTime.dwLowDateTime;
	WriteTicks.HighPart = Info.ftLastWriteTime.dwHighDateTime;
	if (WriteTicks.QuadPart < TvSessionStartTime())
	{
		DeleteFileW(Path);
		return(FALSE);
	}
	return(TRUE);
}

static BOOL WriteSmallFile(const wchar_t* Path, const char* Text)
{
	HANDLE File = CreateFileW(Path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (File == INVALID_HANDLE_VALUE)
	{
		return(FALSE);
	}
	DWORD Written = 0;
	WriteFile(File, Text, (DWORD)strlen(Text), &Written, NULL);
	CloseHandle(File);
	return(TRUE);
}

void TvStreamSet(void)
{
	wchar_t Path[MAX_PATH];
	if (!StreamFlagPath(Path, _countof(Path)) || !WriteSmallFile(Path, "active"))
	{
		TvLog(L"Could not write the stream flag (error %lu).", GetLastError());
	}
}

void TvStreamClear(void)
{
	wchar_t Path[MAX_PATH];
	if (StreamFlagPath(Path, _countof(Path)))
	{
		DeleteFileW(Path);
	}
}

// ---- settings --------------------------------------------------------------

void TvDefaults(TV_CONFIG* Tv)
{
	ZeroMemory(Tv, sizeof(*Tv));
	Tv->HdmiPort = 1;
	Tv->OffOnSleep = 1;
	Tv->OnOnResume = 1;
	Tv->OnAtStartup = 1;
	Tv->OffOnShutdown = 0;
	Tv->OnlyInXboxTvMode = 1;
	Tv->WakeOnlyForUser = 1;
	Tv->StreamOnTv = 1;
	wcscpy_s(Tv->MonitorId, _countof(Tv->MonitorId), L"SNY");
	Tv->TabletWidth = 3040;
	Tv->TabletHeight = 1904;
	Tv->TabletHz = 165;
	Tv->TabletHdr = 1;
	Tv->LsTargetOnTablet = 165;
	Tv->LsHdrOnTablet = 1;
	Tv->LsTargetOnTv = 60;
	Tv->LsTargetOnMonitor = 144;
	Tv->LsHdrOnTv = 1;
}

static void LoadDword(HKEY Key, const wchar_t* Name, DWORD Minimum, DWORD Maximum, DWORD* Value)
{
	DWORD Data = 0;
	DWORD Size = sizeof(Data);
	if (RegGetValueW(Key, NULL, Name, RRF_RT_DWORD, NULL, &Data, &Size) == ERROR_SUCCESS &&
		Data >= Minimum && Data <= Maximum)
	{
		*Value = Data;
	}
}

static void LoadText(HKEY Key, const wchar_t* Name, wchar_t* Buffer, size_t BufferCount)
{
	DWORD Size = (DWORD)(BufferCount * sizeof(wchar_t));
	wchar_t* Data = (wchar_t*)malloc(Size);
	if (Data == NULL)
	{
		return;
	}
	if (RegGetValueW(Key, NULL, Name, RRF_RT_REG_SZ, NULL, Data, &Size) == ERROR_SUCCESS)
	{
		wcscpy_s(Buffer, BufferCount, Data);
	}
	free(Data);
}

// Missing or out-of-range values keep their defaults.
DWORD TvLoadConfig(HKEY Key, TV_CONFIG* Tv)
{
	TvDefaults(Tv);
	LoadDword(Key, L"TvEnabled", 0, 1, &Tv->Enabled);
	LoadText(Key, L"TvHost", Tv->Host, _countof(Tv->Host));
	LoadText(Key, L"TvMac", Tv->Mac, _countof(Tv->Mac));
	LoadText(Key, L"TvPskProtected", Tv->PskProtected, _countof(Tv->PskProtected));
	LoadDword(Key, L"TvHdmiPort", 1, 16, &Tv->HdmiPort);
	LoadDword(Key, L"TvOffOnSleep", 0, 1, &Tv->OffOnSleep);
	LoadDword(Key, L"TvOnOnResume", 0, 1, &Tv->OnOnResume);
	LoadDword(Key, L"TvOnAtStartup", 0, 1, &Tv->OnAtStartup);
	LoadDword(Key, L"TvOffOnShutdown", 0, 1, &Tv->OffOnShutdown);
	LoadDword(Key, L"TvOnlyInXboxTvMode", 0, 1, &Tv->OnlyInXboxTvMode);
	LoadDword(Key, L"TvWakeOnlyForUser", 0, 1, &Tv->WakeOnlyForUser);
	LoadDword(Key, L"TvStreamOnTv", 0, 1, &Tv->StreamOnTv);
	LoadText(Key, L"TvMonitorId", Tv->MonitorId, _countof(Tv->MonitorId));
	if (Tv->MonitorId[0] == L'\0')
	{
		wcscpy_s(Tv->MonitorId, _countof(Tv->MonitorId), L"SNY");
	}
	LoadDword(Key, L"LsTargetFollowsScreen", 0, 1, &Tv->LsTargetFollowsScreen);
	LoadDword(Key, L"TabletWidth", 640, 8192, &Tv->TabletWidth);
	LoadDword(Key, L"TabletHeight", 480, 8192, &Tv->TabletHeight);
	LoadDword(Key, L"TabletHz", 24, 480, &Tv->TabletHz);
	LoadDword(Key, L"TabletHdr", 0, 1, &Tv->TabletHdr);
	LoadDword(Key, L"LsTargetOnTablet", 10, 1000, &Tv->LsTargetOnTablet);
	LoadDword(Key, L"LsHdrOnTablet", 0, 1, &Tv->LsHdrOnTablet);
	LoadDword(Key, L"LsTargetOnTv", 10, 1000, &Tv->LsTargetOnTv);
	LoadDword(Key, L"LsTargetOnMonitor", 10, 1000, &Tv->LsTargetOnMonitor);
	LoadDword(Key, L"LsHdrFollowsScreen", 0, 1, &Tv->LsHdrFollowsScreen);
	LoadDword(Key, L"LsHdrOnTv", 0, 1, &Tv->LsHdrOnTv);
	LoadDword(Key, L"LsHdrOnMonitor", 0, 1, &Tv->LsHdrOnMonitor);
	return(ERROR_SUCCESS);
}

DWORD TvSaveConfig(HKEY Key, const TV_CONFIG* Tv)
{
	struct { const wchar_t* Name; DWORD Value; } Numbers[] = {
		{ L"TvEnabled", Tv->Enabled },
		{ L"TvHdmiPort", Tv->HdmiPort },
		{ L"TvOffOnSleep", Tv->OffOnSleep },
		{ L"TvOnOnResume", Tv->OnOnResume },
		{ L"TvOnAtStartup", Tv->OnAtStartup },
		{ L"TvOffOnShutdown", Tv->OffOnShutdown },
		{ L"TvOnlyInXboxTvMode", Tv->OnlyInXboxTvMode },
		{ L"TvWakeOnlyForUser", Tv->WakeOnlyForUser },
		{ L"TvStreamOnTv", Tv->StreamOnTv },
		{ L"LsTargetFollowsScreen", Tv->LsTargetFollowsScreen },
		{ L"TabletWidth", Tv->TabletWidth },
		{ L"TabletHeight", Tv->TabletHeight },
		{ L"TabletHz", Tv->TabletHz },
		{ L"TabletHdr", Tv->TabletHdr },
		{ L"LsTargetOnTablet", Tv->LsTargetOnTablet },
		{ L"LsHdrOnTablet", Tv->LsHdrOnTablet },
		{ L"LsTargetOnTv", Tv->LsTargetOnTv },
		{ L"LsTargetOnMonitor", Tv->LsTargetOnMonitor },
		{ L"LsHdrFollowsScreen", Tv->LsHdrFollowsScreen },
		{ L"LsHdrOnTv", Tv->LsHdrOnTv },
		{ L"LsHdrOnMonitor", Tv->LsHdrOnMonitor },
	};
	struct { const wchar_t* Name; const wchar_t* Value; } Texts[] = {
		{ L"TvHost", Tv->Host },
		{ L"TvMac", Tv->Mac },
		{ L"TvPskProtected", Tv->PskProtected },
		{ L"TvMonitorId", Tv->MonitorId },
	};

	for (size_t i = 0; i < _countof(Numbers); i++)
	{
		LONG Result = RegSetValueExW(Key, Numbers[i].Name, 0, REG_DWORD,
			(const BYTE*)&Numbers[i].Value, sizeof(DWORD));
		if (Result != ERROR_SUCCESS)
		{
			return((DWORD)Result);
		}
	}
	for (size_t i = 0; i < _countof(Texts); i++)
	{
		LONG Result = RegSetValueExW(Key, Texts[i].Name, 0, REG_SZ, (const BYTE*)Texts[i].Value,
			(DWORD)((wcslen(Texts[i].Value) + 1) * sizeof(wchar_t)));
		if (Result != ERROR_SUCCESS)
		{
			return((DWORD)Result);
		}
	}
	return(ERROR_SUCCESS);
}

BOOL TvIsConfigured(const TV_CONFIG* Tv)
{
	return(Tv->Enabled && Tv->Host[0] != L'\0');
}

// Encrypts the key for the current Windows user (DPAPI) and stores it as base64.
// An empty key clears the stored one.
BOOL TvSetPsk(TV_CONFIG* Tv, const wchar_t* PlainKey)
{
	if (PlainKey == NULL || PlainKey[0] == L'\0')
	{
		Tv->PskProtected[0] = L'\0';
		return(TRUE);
	}

	char Utf8[256];
	int Utf8Length = WideCharToMultiByte(CP_UTF8, 0, PlainKey, -1, Utf8, sizeof(Utf8), NULL, NULL);
	if (Utf8Length <= 1)
	{
		return(FALSE);
	}

	DATA_BLOB Input = { (DWORD)(Utf8Length - 1), (BYTE*)Utf8 };
	DATA_BLOB Entropy = { (DWORD)strlen(TV_PSK_ENTROPY), (BYTE*)TV_PSK_ENTROPY };
	DATA_BLOB Output = { 0 };
	BOOL Ok = CryptProtectData(&Input, NULL, &Entropy, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &Output);
	SecureZeroMemory(Utf8, sizeof(Utf8));
	if (!Ok)
	{
		return(FALSE);
	}

	DWORD Chars = (DWORD)_countof(Tv->PskProtected);
	Ok = CryptBinaryToStringW(Output.pbData, Output.cbData, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
		Tv->PskProtected, &Chars);
	LocalFree(Output.pbData);
	if (!Ok)
	{
		Tv->PskProtected[0] = L'\0';
	}
	return(Ok);
}

// Decrypts the stored key into Psk (UTF-8). Leaves it empty when there is none or it
// cannot be decrypted (for example after copying settings to another Windows account).
static void GetPsk(const TV_CONFIG* Tv, char* Psk, size_t PskCount)
{
	Psk[0] = '\0';
	if (Tv->PskProtected[0] == L'\0')
	{
		return;
	}

	BYTE Blob[1024];
	DWORD BlobSize = sizeof(Blob);
	if (!CryptStringToBinaryW(Tv->PskProtected, 0, CRYPT_STRING_BASE64, Blob, &BlobSize, NULL, NULL))
	{
		return;
	}

	DATA_BLOB Input = { BlobSize, Blob };
	DATA_BLOB Entropy = { (DWORD)strlen(TV_PSK_ENTROPY), (BYTE*)TV_PSK_ENTROPY };
	DATA_BLOB Output = { 0 };
	if (!CryptUnprotectData(&Input, NULL, &Entropy, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &Output))
	{
		TvLog(L"Could not decrypt the TV pre-shared key (error %lu). Enter it again in Settings.", GetLastError());
		return;
	}
	if (Output.cbData < PskCount)
	{
		memcpy(Psk, Output.pbData, Output.cbData);
		Psk[Output.cbData] = '\0';
	}
	SecureZeroMemory(Output.pbData, Output.cbData);
	LocalFree(Output.pbData);
}

const wchar_t* TvDescribeError(int Result)
{
	switch (Result)
	{
		case TV_OK:          return(L"ok");
		case TV_ERR_NETWORK: return(L"could not reach the TV");
		case TV_ERR_AUTH:    return(L"the TV rejected the pre-shared key, or IP control is not enabled on the TV");
		case TV_ERR_CONFIG:  return(L"no TV address is configured");
		case TV_ERR_OFF:     return(L"the TV is off");
		default:             return(L"the TV refused the request");
	}
}

// ---- HTTP ------------------------------------------------------------------

// WinHTTP pools connections within a session. Share one for the lifetime of the
// app, keeping timeouts and authentication on each request.
static INIT_ONCE gHttpInit = INIT_ONCE_STATIC_INIT;
static HINTERNET gHttpSession;

static BOOL CALLBACK OpenTvSession(PINIT_ONCE Once, PVOID Parameter, PVOID* Context)
{
	UNREFERENCED_PARAMETER(Once);
	UNREFERENCED_PARAMETER(Parameter);
	UNREFERENCED_PARAMETER(Context);
	gHttpSession = WinHttpOpen(L"CouchSwitch", WINHTTP_ACCESS_TYPE_NO_PROXY,
		WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
	return(gHttpSession != NULL);
}

// POSTs Body to http://<Tv->Host><Path>. Returns the HTTP status code, or
// TV_ERR_NETWORK / TV_ERR_CONFIG. The response body is copied into Response.
static int HttpPost(const TV_CONFIG* Tv, const wchar_t* Path, const wchar_t* ContentType,
	const wchar_t* ExtraHeader, const char* Body, char* Response, DWORD ResponseSize, DWORD TimeoutMs)
{
	int Result = TV_ERR_NETWORK;
	HINTERNET Connection = NULL, Request = NULL;
	wchar_t HostName[64];
	INTERNET_PORT Port = 80;

	if (Response != NULL && ResponseSize > 0)
	{
		Response[0] = '\0';
	}
	if (Tv->Host[0] == L'\0')
	{
		return(TV_ERR_CONFIG);
	}

	wcscpy_s(HostName, _countof(HostName), Tv->Host);
	wchar_t* Colon = wcschr(HostName, L':');
	if (Colon != NULL)
	{
		*Colon = L'\0';
		int Parsed = _wtoi(Colon + 1);
		if (Parsed > 0 && Parsed <= 65535)
		{
			Port = (INTERNET_PORT)Parsed;
		}
	}

	char Psk[256];
	wchar_t PskWide[256] = { 0 };
	GetPsk(Tv, Psk, sizeof(Psk));
	MultiByteToWideChar(CP_UTF8, 0, Psk, -1, PskWide, _countof(PskWide));
	SecureZeroMemory(Psk, sizeof(Psk));

	wchar_t Headers[768];
	int HeaderLength = swprintf_s(Headers, _countof(Headers), L"Content-Type: %s\r\n%s%s%s%s",
		ContentType,
		PskWide[0] != L'\0' ? L"X-Auth-PSK: " : L"", PskWide, PskWide[0] != L'\0' ? L"\r\n" : L"",
		ExtraHeader != NULL ? ExtraHeader : L"");
	SecureZeroMemory(PskWide, sizeof(PskWide));
	if (HeaderLength < 0)
	{
		return(TV_ERR_NETWORK);
	}

	if (!InitOnceExecuteOnce(&gHttpInit, OpenTvSession, NULL, NULL))
	{
		goto Exit;
	}
	Connection = WinHttpConnect(gHttpSession, HostName, Port, 0);
	if (Connection == NULL)
	{
		goto Exit;
	}
	Request = WinHttpOpenRequest(Connection, L"POST", Path, NULL, WINHTTP_NO_REFERER,
		WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
	if (Request == NULL ||
		!WinHttpSetTimeouts(Request, (int)TimeoutMs, (int)TimeoutMs, (int)TimeoutMs, (int)TimeoutMs))
	{
		goto Exit;
	}

	DWORD BodyLength = (DWORD)strlen(Body);
	if (!WinHttpSendRequest(Request, Headers, (DWORD)HeaderLength, (LPVOID)Body, BodyLength, BodyLength, 0) ||
		!WinHttpReceiveResponse(Request, NULL))
	{
		goto Exit;
	}

	DWORD Status = 0;
	DWORD StatusSize = sizeof(Status);
	if (!WinHttpQueryHeaders(Request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
			WINHTTP_HEADER_NAME_BY_INDEX, &Status, &StatusSize, WINHTTP_NO_HEADER_INDEX))
	{
		goto Exit;
	}

	if (Response != NULL && ResponseSize > 1)
	{
		DWORD Total = 0;
		for (;;)
		{
			DWORD Read = 0;
			if (Total >= ResponseSize - 1 ||
				!WinHttpReadData(Request, Response + Total, ResponseSize - 1 - Total, &Read) || Read == 0)
			{
				break;
			}
			Total += Read;
		}
		Response[Total] = '\0';
	}
	Result = (int)Status;

Exit:
	SecureZeroMemory(Headers, sizeof(Headers));
	if (Request != NULL) WinHttpCloseHandle(Request);
	if (Connection != NULL) WinHttpCloseHandle(Connection);
	return(Result);
}

// ---- tiny JSON readers (the TV's replies are small and flat) ----------------

// Returns a pointer to the value that follows "Key": in Json, or NULL.
static const char* JsonValue(const char* Json, const char* Key)
{
	char Pattern[64];
	if (sprintf_s(Pattern, sizeof(Pattern), "\"%s\"", Key) < 0)
	{
		return(NULL);
	}
	const char* Cursor = strstr(Json, Pattern);
	if (Cursor == NULL)
	{
		return(NULL);
	}
	Cursor += strlen(Pattern);
	while (*Cursor == ' ' || *Cursor == '\t' || *Cursor == '\r' || *Cursor == '\n') Cursor++;
	if (*Cursor != ':')
	{
		return(NULL);
	}
	Cursor++;
	while (*Cursor == ' ' || *Cursor == '\t' || *Cursor == '\r' || *Cursor == '\n') Cursor++;
	return(Cursor);
}

static BOOL JsonString(const char* Json, const char* Key, char* Out, size_t OutCount)
{
	const char* Cursor = JsonValue(Json, Key);
	Out[0] = '\0';
	if (Cursor == NULL || *Cursor != '"')
	{
		return(FALSE);
	}
	Cursor++;
	size_t Length = 0;
	while (*Cursor != '\0' && *Cursor != '"' && Length + 1 < OutCount)
	{
		if (*Cursor == '\\' && Cursor[1] != '\0')
		{
			Cursor++;   // keep the escaped character itself (\/ and \" are the only ones seen)
		}
		Out[Length++] = *Cursor++;
	}
	Out[Length] = '\0';
	return(TRUE);
}

// Returns 0 when the reply carries no "error" member, otherwise its numeric code.
static int JsonError(const char* Json)
{
	const char* Cursor = JsonValue(Json, "error");
	if (Cursor == NULL)
	{
		return(0);
	}
	if (*Cursor == '[') Cursor++;
	int Code = atoi(Cursor);
	return(Code != 0 ? Code : 1);
}

// ---- REST API --------------------------------------------------------------

static int GetPowerWithin(const TV_CONFIG* Tv, BOOL* IsOn, DWORD TimeoutMs);

// Calls one JSON-RPC method. Params is the JSON object for the single parameter, or
// NULL for none. Returns TV_OK, TV_ERR_*, or the TV's own error code (> 0).
static int TvCall(const TV_CONFIG* Tv, const wchar_t* Service, const char* Method, const char* Params,
	char* Response, DWORD ResponseSize, DWORD TimeoutMs)
{
	char Body[512];
	wchar_t Path[64];
	char Local[2048];

	if (Response == NULL)
	{
		Response = Local;
		ResponseSize = sizeof(Local);
	}
	if (sprintf_s(Body, sizeof(Body), "{\"method\":\"%s\",\"id\":1,\"params\":[%s],\"version\":\"1.0\"}",
			Method, Params != NULL ? Params : "") < 0 ||
		swprintf_s(Path, _countof(Path), L"/sony/%s", Service) < 0)
	{
		return(TV_ERR_NETWORK);
	}

	int Status = HttpPost(Tv, Path, L"application/json; charset=UTF-8", NULL, Body, Response, ResponseSize, TimeoutMs);
	if (Status < 0)
	{
		return(Status);
	}
	if (Status == 401 || Status == 403)
	{
		return(TV_ERR_AUTH);
	}
	int Error = JsonError(Response);
	if (Error == 401 || Error == 403)
	{
		return(TV_ERR_AUTH);
	}
	if (Error != 0)
	{
		return(Error);
	}
	return(Status == 200 ? TV_OK : Status);
}

// Needs no key on most models.
int TvGetPower(const TV_CONFIG* Tv, BOOL* IsOn)
{
	return(GetPowerWithin(Tv, IsOn, 2500));
}

static int GetPowerWithin(const TV_CONFIG* Tv, BOOL* IsOn, DWORD TimeoutMs)
{
	char Response[1024];
	char Status[32];
	*IsOn = FALSE;
	int Result = TvCall(Tv, L"system", "getPowerStatus", NULL, Response, sizeof(Response), TimeoutMs);
	if (Result != TV_OK)
	{
		return(Result);
	}
	JsonString(Response, "status", Status, sizeof(Status));
	*IsOn = strcmp(Status, "active") == 0;
	return(TV_OK);
}

int TvSetPower(const TV_CONFIG* Tv, BOOL On, DWORD TimeoutMs)
{
	return(TvCall(Tv, L"system", "setPowerStatus", On ? "{\"status\":true}" : "{\"status\":false}", NULL, 0, TimeoutMs));
}

int TvSetInput(const TV_CONFIG* Tv)
{
	char Params[96];
	sprintf_s(Params, sizeof(Params), "{\"uri\":\"extInput:hdmi?port=%lu\"}", Tv->HdmiPort);
	return(TvCall(Tv, L"avContent", "setPlayContent", Params, NULL, 0, 3000));
}

// Sends one remote-control key press.
static int TvIrcc(const TV_CONFIG* Tv, const char* Code)
{
	char Body[640];
	char Response[512];
	sprintf_s(Body, sizeof(Body),
		"<?xml version=\"1.0\"?>"
		"<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
		"<s:Body><u:X_SendIRCC xmlns:u=\"urn:schemas-sony-com:service:IRCC:1\"><IRCCCode>%s</IRCCCode></u:X_SendIRCC></s:Body></s:Envelope>",
		Code);
	int Status = HttpPost(Tv, L"/sony/ircc", L"text/xml; charset=UTF-8",
		L"SOAPACTION: \"urn:schemas-sony-com:service:IRCC:1#X_SendIRCC\"\r\n", Body, Response, sizeof(Response), 3000);
	if (Status < 0)
	{
		return(Status);
	}
	if (Status == 401 || Status == 403)
	{
		return(TV_ERR_AUTH);
	}
	return(Status == 200 ? TV_OK : Status);
}

// The REST call is tried first. When the TV itself refuses it (for example because a
// soundbar handles the audio), the matching remote-control key is sent instead. A
// network or key failure is final: the fallback would fail the same way.
int TvVolumeStep(const TV_CONFIG* Tv, BOOL Up)
{
	int Result = TvCall(Tv, L"audio", "setAudioVolume",
		Up ? "{\"target\":\"speaker\",\"volume\":\"+1\"}" : "{\"target\":\"speaker\",\"volume\":\"-1\"}", NULL, 0, 3000);
	if (Result == TV_OK || Result < 0 || Result == TV_ERR_AUTH)
	{
		return(Result);
	}
	return(TvIrcc(Tv, Up ? IRCC_VOLUME_UP : IRCC_VOLUME_DOWN));
}

int TvMuteToggle(const TV_CONFIG* Tv)
{
	char Response[2048];
	int Result = TvCall(Tv, L"audio", "getVolumeInformation", NULL, Response, sizeof(Response), 3000);
	if (Result == TV_OK)
	{
		const char* Mute = JsonValue(Response, "mute");
		if (Mute != NULL)
		{
			BOOL IsMuted = strncmp(Mute, "true", 4) == 0;
			Result = TvCall(Tv, L"audio", "setAudioMute", IsMuted ? "{\"status\":false}" : "{\"status\":true}", NULL, 0, 3000);
		}
		else
		{
			Result = 1;
		}
	}
	if (Result == TV_OK || Result < 0 || Result == TV_ERR_AUTH)
	{
		return(Result);
	}
	return(TvIrcc(Tv, IRCC_MUTE));
}

// Reads the volume and mute state of the TV's own speakers. Each is -1 when the TV
// does not say, which is also what a TV that leaves the sound to a soundbar does.
int TvGetVolume(const TV_CONFIG* Tv, int* Volume, int* Muted)
{
	char Response[2048];
	*Volume = -1;
	*Muted = -1;
	int Result = TvCall(Tv, L"audio", "getVolumeInformation", NULL, Response, sizeof(Response), 3000);
	if (Result != TV_OK)
	{
		return(Result);
	}
	// One entry per output; the speakers come first, and are named in case they do not.
	const char* Speaker = strstr(Response, "\"speaker\"");
	const char* Entry = Speaker != NULL ? Speaker : Response;
	const char* Level = JsonValue(Entry, "volume");
	const char* Mute = JsonValue(Entry, "mute");
	if (Level != NULL && (*Level == '-' || (*Level >= '0' && *Level <= '9')))
	{
		*Volume = atoi(Level);
	}
	if (Mute != NULL)
	{
		*Muted = strncmp(Mute, "true", 4) == 0;
	}
	return(TV_OK);
}

// Requires the key, so it doubles as the "is the key right?" test. Model and Mac may be NULL.
int TvQuerySystem(const TV_CONFIG* Tv, wchar_t* Model, size_t ModelCount, wchar_t* Mac, size_t MacCount)
{
	char Response[2048];
	char Text[96];
	int Result = TvCall(Tv, L"system", "getSystemInformation", NULL, Response, sizeof(Response), 3000);
	if (Result != TV_OK)
	{
		return(Result);
	}
	if (Model != NULL && ModelCount > 0)
	{
		JsonString(Response, "model", Text, sizeof(Text));
		MultiByteToWideChar(CP_UTF8, 0, Text, -1, Model, (int)ModelCount);
		Model[ModelCount - 1] = L'\0';
	}
	if (Mac != NULL && MacCount > 0)
	{
		JsonString(Response, "macAddr", Text, sizeof(Text));
		MultiByteToWideChar(CP_UTF8, 0, Text, -1, Mac, (int)MacCount);
		Mac[MacCount - 1] = L'\0';
	}
	return(TV_OK);
}

// TRUE when the TV is on and showing this PC's HDMI input, i.e. nobody is watching
// something else on it.
BOOL TvIsShowingPc(const TV_CONFIG* Tv)
{
	return(TvIsShowingPcWithin(Tv, 2500));
}

// The same with a limit on how long each of the two questions to the TV may take.
BOOL TvIsShowingPcWithin(const TV_CONFIG* Tv, DWORD TimeoutMs)
{
	BOOL IsOn = FALSE;

	if (!TvIsConfigured(Tv) || GetPowerWithin(Tv, &IsOn, TimeoutMs) != TV_OK || !IsOn)
	{
		return(FALSE);
	}
	return(TvIsOnPcInputWithin(Tv, TimeoutMs));
}

// TRUE when the TV's picture comes from this PC's HDMI input. One question to the TV
// instead of two, for the moment the PC goes to sleep or shuts down: every question
// costs time then, and Windows leaves very little. Whether the TV is on is not asked,
// because a TV that is off answers this question with an error; and should one ever
// name its input all the same, turning it off again does no harm.
BOOL TvIsOnPcInputWithin(const TV_CONFIG* Tv, DWORD TimeoutMs)
{
	char Response[2048];
	char Uri[128];
	char Expected[64];

	if (!TvIsConfigured(Tv))
	{
		return(FALSE);
	}
	if (TvCall(Tv, L"avContent", "getPlayingContentInfo", NULL, Response, sizeof(Response), TimeoutMs) != TV_OK)
	{
		return(FALSE);   // Off, in an app or on the home screen: no "playing content".
	}
	JsonString(Response, "uri", Uri, sizeof(Uri));
	sprintf_s(Expected, sizeof(Expected), "extInput:hdmi?port=%lu", Tv->HdmiPort);
	return(_stricmp(Uri, Expected) == 0);
}

// ---- network helpers -------------------------------------------------------

static BOOL EnsureWinsock(void)
{
	static LONG Started = 0;
	if (InterlockedCompareExchange(&Started, 1, 0) == 0)
	{
		WSADATA Data;
		if (WSAStartup(MAKEWORD(2, 2), &Data) != 0)
		{
			InterlockedExchange(&Started, 0);
			return(FALSE);
		}
	}
	return(TRUE);
}

static BOOL ParseMac(const wchar_t* Mac, BYTE* Bytes)
{
	int Digits = 0;
	BYTE Value[6] = { 0 };
	for (const wchar_t* Cursor = Mac; *Cursor != L'\0'; Cursor++)
	{
		int Nibble;
		if (*Cursor >= L'0' && *Cursor <= L'9') Nibble = *Cursor - L'0';
		else if (*Cursor >= L'a' && *Cursor <= L'f') Nibble = *Cursor - L'a' + 10;
		else if (*Cursor >= L'A' && *Cursor <= L'F') Nibble = *Cursor - L'A' + 10;
		else if (*Cursor == L':' || *Cursor == L'-' || *Cursor == L'.' || *Cursor == L' ') continue;
		else return(FALSE);
		if (Digits >= 12)
		{
			return(FALSE);
		}
		Value[Digits / 2] = (BYTE)((Value[Digits / 2] << 4) | Nibble);
		Digits++;
	}
	if (Digits != 12)
	{
		return(FALSE);
	}
	memcpy(Bytes, Value, 6);
	return(TRUE);
}

// Runs Callback once per active IPv4 interface, with a UDP socket bound to it.
typedef void (*INTERFACE_CALLBACK)(SOCKET Socket, ULONG Address, ULONG Mask, void* Context);

static int ForEachInterface(INTERFACE_CALLBACK Callback, void* Context, SOCKET* KeepSockets, int KeepMax)
{
	int Count = 0;
	ULONG Size = 0;
	if (!EnsureWinsock() || GetAdaptersInfo(NULL, &Size) != ERROR_BUFFER_OVERFLOW)
	{
		return(0);
	}
	IP_ADAPTER_INFO* Adapters = (IP_ADAPTER_INFO*)malloc(Size);
	if (Adapters == NULL)
	{
		return(0);
	}
	if (GetAdaptersInfo(Adapters, &Size) == NO_ERROR)
	{
		for (IP_ADAPTER_INFO* Adapter = Adapters; Adapter != NULL; Adapter = Adapter->Next)
		{
			ULONG Address = inet_addr(Adapter->IpAddressList.IpAddress.String);
			ULONG Mask = inet_addr(Adapter->IpAddressList.IpMask.String);
			if (Address == 0 || Address == INADDR_NONE || (ntohl(Address) >> 16) == 0xA9FE)
			{
				continue;   // not connected, or link-local only
			}
			SOCKET Socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
			if (Socket == INVALID_SOCKET)
			{
				continue;
			}
			BOOL Broadcast = TRUE;
			setsockopt(Socket, SOL_SOCKET, SO_BROADCAST, (const char*)&Broadcast, sizeof(Broadcast));
			struct sockaddr_in Local = { 0 };
			Local.sin_family = AF_INET;
			Local.sin_addr.s_addr = Address;
			if (bind(Socket, (struct sockaddr*)&Local, sizeof(Local)) != 0)
			{
				closesocket(Socket);
				continue;
			}
			Callback(Socket, Address, Mask, Context);
			if (KeepSockets != NULL && Count < KeepMax)
			{
				KeepSockets[Count] = Socket;
			}
			else
			{
				closesocket(Socket);
			}
			Count++;
		}
	}
	free(Adapters);
	return(Count);
}

static void SendWolOnInterface(SOCKET Socket, ULONG Address, ULONG Mask, void* Context)
{
	const BYTE* Packet = (const BYTE*)Context;
	struct sockaddr_in Target = { 0 };
	Target.sin_family = AF_INET;
	Target.sin_port = htons(9);
	Target.sin_addr.s_addr = Address | ~Mask;         // this subnet's broadcast address
	sendto(Socket, (const char*)Packet, 102, 0, (struct sockaddr*)&Target, sizeof(Target));
	Target.sin_addr.s_addr = INADDR_BROADCAST;
	sendto(Socket, (const char*)Packet, 102, 0, (struct sockaddr*)&Target, sizeof(Target));
}

// Sends a Wake-on-LAN magic packet out of every active interface. Harmless when the
// TV is already awake; needed when its network interface went to sleep in standby.
BOOL TvSendWol(const wchar_t* Mac)
{
	BYTE Address[6];
	BYTE Packet[102];
	if (!ParseMac(Mac, Address))
	{
		return(FALSE);
	}
	memset(Packet, 0xFF, 6);
	for (int i = 1; i <= 16; i++)
	{
		memcpy(Packet + i * 6, Address, 6);
	}
	return(ForEachInterface(SendWolOnInterface, Packet, NULL, 0) > 0);
}

// Looks up the MAC address of a host on the local subnet.
BOOL TvLookupMac(const wchar_t* Host, wchar_t* Mac, size_t MacCount)
{
	char Narrow[64];
	BYTE Address[6];
	ULONG Length = sizeof(Address);

	Mac[0] = L'\0';
	if (WideCharToMultiByte(CP_ACP, 0, Host, -1, Narrow, sizeof(Narrow), NULL, NULL) <= 0)
	{
		return(FALSE);
	}
	char* Colon = strchr(Narrow, ':');
	if (Colon != NULL)
	{
		*Colon = '\0';
	}
	ULONG Ip = inet_addr(Narrow);
	if (Ip == INADDR_NONE || SendARP(Ip, 0, Address, &Length) != NO_ERROR || Length != 6)
	{
		return(FALSE);
	}
	return(swprintf_s(Mac, MacCount, L"%02X:%02X:%02X:%02X:%02X:%02X",
		Address[0], Address[1], Address[2], Address[3], Address[4], Address[5]) >= 0);
}

static void SendSearchOnInterface(SOCKET Socket, ULONG Address, ULONG Mask, void* Context)
{
	UNREFERENCED_PARAMETER(Address);
	UNREFERENCED_PARAMETER(Mask);
	UNREFERENCED_PARAMETER(Context);
	static const char Search[] =
		"M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\nST: " SSDP_SEARCH_TARGET "\r\n\r\n";
	struct sockaddr_in Group = { 0 };
	Group.sin_family = AF_INET;
	Group.sin_port = htons(1900);
	Group.sin_addr.s_addr = inet_addr("239.255.255.250");
	sendto(Socket, Search, (int)sizeof(Search) - 1, 0, (struct sockaddr*)&Group, sizeof(Group));
	sendto(Socket, Search, (int)sizeof(Search) - 1, 0, (struct sockaddr*)&Group, sizeof(Group));
}

// Finds a BRAVIA TV on the LAN with an SSDP search. Returns the first one that answers.
BOOL TvDiscover(wchar_t* Host, size_t HostCount, DWORD WaitMs)
{
	SOCKET Sockets[16];
	BOOL Found = FALSE;
	int Count = ForEachInterface(SendSearchOnInterface, NULL, Sockets, _countof(Sockets));
	if (Count > (int)_countof(Sockets))
	{
		Count = (int)_countof(Sockets);
	}

	ULONGLONG Deadline = GetTickCount64() + WaitMs;
	while (!Found && Count > 0 && GetTickCount64() < Deadline)
	{
		fd_set ReadSet;
		FD_ZERO(&ReadSet);
		for (int i = 0; i < Count; i++)
		{
			FD_SET(Sockets[i], &ReadSet);
		}
		struct timeval Timeout = { 0, 200 * 1000 };
		if (select(0, &ReadSet, NULL, NULL, &Timeout) <= 0)
		{
			continue;
		}
		for (int i = 0; i < Count && !Found; i++)
		{
			if (!FD_ISSET(Sockets[i], &ReadSet))
			{
				continue;
			}
			char Reply[2048];
			struct sockaddr_in From = { 0 };
			int FromLength = sizeof(From);
			int Received = recvfrom(Sockets[i], Reply, sizeof(Reply) - 1, 0, (struct sockaddr*)&From, &FromLength);
			if (Received <= 0)
			{
				continue;
			}
			Reply[Received] = '\0';
			if (strstr(Reply, "ScalarWebAPI") != NULL)
			{
				MultiByteToWideChar(CP_ACP, 0, inet_ntoa(From.sin_addr), -1, Host, (int)HostCount);
				Host[HostCount - 1] = L'\0';
				Found = TRUE;
			}
		}
	}
	for (int i = 0; i < Count; i++)
	{
		closesocket(Sockets[i]);
	}
	return(Found);
}

// ---- whole actions ---------------------------------------------------------

BOOL TvTurnOff(const TV_CONFIG* Tv, DWORD TimeoutMs, const wchar_t* Reason)
{
	if (!TvIsConfigured(Tv))
	{
		return(FALSE);
	}
	int Result = TvSetPower(Tv, FALSE, TimeoutMs);
	if (Result != TV_OK)
	{
		TvLog(L"TV off failed (%s): %s.", Reason, TvDescribeError(Result));
		return(FALSE);
	}
	TvLog(L"TV turned off (%s).", Reason);
	return(TRUE);
}

// Some BRAVIA models accept the command before they are actually awake.
// Keep each attempt bounded, and stop on an authentication error or suspend.
BOOL TvWakeUnless(const TV_CONFIG* Tv, DWORD TotalWaitMs, const wchar_t* Reason, BOOL (*Cancelled)(void))
{
	if (!TvIsConfigured(Tv)) return(FALSE);
	ULONGLONG Deadline = GetTickCount64() + TotalWaitMs;
	int Result = TV_ERR_NETWORK;
	do
	{
		if (Cancelled && Cancelled()) return(FALSE);
		TvSendWol(Tv->Mac);
		if (Cancelled && Cancelled()) return(FALSE);
		Result = TvSetPower(Tv, TRUE, 2000);
		if (Result == TV_OK)
		{
			BOOL On = FALSE;
			if (Cancelled && Cancelled()) return(FALSE);
			Result = GetPowerWithin(Tv, &On, 1200);
			if (Result == TV_OK && On)
			{
				TvLog(L"TV turned on (%s).", Reason);
				return(TRUE);
			}
			if (Result == TV_OK) Result = TV_ERR_OFF;
		}
		if (Result == TV_ERR_AUTH || GetTickCount64() >= Deadline) break;
		Sleep(1000);
	} while (GetTickCount64() < Deadline);
	TvLog(L"TV on failed (%s): %s.", Reason, TvDescribeError(Result));
	return(FALSE);
}

// A successful setPlayContent response does not guarantee the TV changed inputs.
// Give the panel time to switch before repeating a command.
BOOL TvSelectPcUnless(const TV_CONFIG* Tv, const wchar_t* Reason, BOOL (*Cancelled)(void))
{
	ULONGLONG Deadline = GetTickCount64() + 8000;
	int Result = TV_ERR_NETWORK;
	for (int Attempt = 0; Attempt < 5 && GetTickCount64() < Deadline; Attempt++)
	{
		if (Cancelled && Cancelled()) return(FALSE);
		Result = TvSetInput(Tv);
		if (Result == TV_ERR_AUTH) break;
		if (Result == TV_OK)
		{
			for (int Check = 0; Check < 2; Check++)
			{
				if (Check) Sleep(400);
				if (Cancelled && Cancelled()) return(FALSE);
				if (TvIsShowingPcWithin(Tv, 750))
				{
					TvLog(L"TV switched to HDMI %lu.", Tv->HdmiPort);
					return(TRUE);
				}
			}
		}
		if (Attempt < 4 && GetTickCount64() < Deadline) Sleep(750);
	}
	TvLog(L"Could not confirm HDMI %lu (%s): %s.", Tv->HdmiPort, Reason,
		Result == TV_OK ? L"TV accepted the command but did not confirm the PC input" : TvDescribeError(Result));
	return(FALSE);
}

BOOL TvTurnOn(const TV_CONFIG* Tv, DWORD TotalWaitMs, const wchar_t* Reason, BOOL StopIfStreaming)
{
	BOOL (*Cancelled)(void) = StopIfStreaming ? TvStreamIsActive : NULL;
	return(TvWakeUnless(Tv, TotalWaitMs, Reason, Cancelled) && TvSelectPcUnless(Tv, Reason, Cancelled));
}

// ---- import from the earlier standalone tool ---------------------------------

static void ImportText(const char* Json, const char* Key, wchar_t* Out, size_t OutCount)
{
	char Text[1400];
	if (JsonString(Json, Key, Text, sizeof(Text)) && Text[0] != '\0')
	{
		MultiByteToWideChar(CP_UTF8, 0, Text, -1, Out, (int)OutCount);
		Out[OutCount - 1] = L'\0';
	}
}

static void ImportBool(const char* Json, const char* Key, DWORD* Out)
{
	const char* Value = JsonValue(Json, Key);
	if (Value != NULL)
	{
		*Out = strncmp(Value, "true", 4) == 0;
	}
}

// Reads the config.json of cec-mote-win into Tv. The pre-shared key is taken over in
// its encrypted form (same DPAPI scheme), so it only works for the same Windows user.
BOOL TvImportCecMote(const wchar_t* JsonPath, TV_CONFIG* Tv)
{
	char Json[8192];
	DWORD Read = 0;
	HANDLE File = CreateFileW(JsonPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (File == INVALID_HANDLE_VALUE)
	{
		return(FALSE);
	}
	BOOL Ok = ReadFile(File, Json, sizeof(Json) - 1, &Read, NULL);
	CloseHandle(File);
	if (!Ok || Read == 0)
	{
		return(FALSE);
	}
	Json[Read] = '\0';

	wchar_t Host[_countof(Tv->Host)] = L"";
	ImportText(Json, "TvHost", Host, _countof(Host));
	if (Host[0] == L'\0')
	{
		return(FALSE);
	}
	wcscpy_s(Tv->Host, _countof(Tv->Host), Host);
	ImportText(Json, "TvMac", Tv->Mac, _countof(Tv->Mac));
	ImportText(Json, "PskProtected", Tv->PskProtected, _countof(Tv->PskProtected));
	ImportText(Json, "TvMonitorId", Tv->MonitorId, _countof(Tv->MonitorId));
	const char* Port = JsonValue(Json, "HdmiPort");
	if (Port != NULL && atoi(Port) >= 1 && atoi(Port) <= 16)
	{
		Tv->HdmiPort = (DWORD)atoi(Port);
	}
	ImportBool(Json, "TvOffOnSleep", &Tv->OffOnSleep);
	ImportBool(Json, "TvOnOnResume", &Tv->OnOnResume);
	ImportBool(Json, "TvOnAtStartup", &Tv->OnAtStartup);
	ImportBool(Json, "TvOffOnShutdown", &Tv->OffOnShutdown);
	ImportBool(Json, "OnlyInXboxTvMode", &Tv->OnlyInXboxTvMode);
	Tv->Enabled = 1;
	return(TRUE);
}
