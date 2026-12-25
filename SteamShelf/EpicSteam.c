// EpicSteam.c
// SteamShelf - installed Epic Games Store games in Steam's library.
//
// What is where:
//
//   Epic Games Launcher (the 2026 rewrite, data folder "com.epicgames.eglv2")
//     installations.jsonl             one line per change to an installation; the last
//                                     line of an installation is its state
//     cache\prod\catalog-cache.json   per game: its name and its pictures
//     images\<md5>.jpg                the covers the launcher has already downloaded
//   A game is started with the launcher's own link, the one its desktop shortcuts use:
//     com.epicgames.launcher://apps/<namespace>:<item>:<app>?action=launch&silent=true
//
//   Steam
//     userdata\<account>\config\shortcuts.vdf     the non-Steam games, in Valve's binary format
//     userdata\<account>\config\grid\<id>p.jpg    a cover for one of them (also <id>.jpg, <id>_hero.jpg)
//   Steam reads the file when it starts and rewrites it when its list changes, so a change
//   made here shows after Steam restarts, and is made again if Steam has overwritten it.
//
// Entries written here are recognised by their launch options ("--epic-launch ...").
// Everything else in the file is carried over byte for byte.
//
// Steam shows a non-Steam game as running for as long as the program it started lives. The
// launcher hands a game its sign-in, so the game has to be started through the launcher, by
// a link, and the launcher is usually running already: the process Steam started would be
// gone at once. So Steam starts this program, which opens the link and then stays until no
// program from the game's folder is running any more.
//
// Not supported: the launcher before the rewrite (its data is laid out differently).

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <Windows.h>
#include <winhttp.h>
#include <shellapi.h>
#include <shlobj.h>
#include <TlHelp32.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "EpicSteam.h"

// Supplied by EpicBridge.
void EpicLog(const wchar_t* Format, ...);

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "shell32.lib")

#define EPIC_ID_COUNT          80
#define EPIC_TITLE_COUNT       160
#define EPIC_URL_COUNT         420
#define STEAM_MAX_USERS        8
#define STEAM_MAX_SHORTCUTS    4096
#define MAX_FILE_BYTES         (64 * 1024 * 1024)
#define MAX_PICTURE_BYTES      (32 * 1024 * 1024)

#define LAUNCH_OPTION          "--epic-launch "

// Waiting for a game that was started through the launcher.
#define RUN_POLL_MS            1500
#define RUN_START_TIMEOUT_MS   180000   // The launcher may have to start, sign in and sync saves first.
#define RUN_SETTLE_MS          180000   // Early on a game may hand over to another program of its own...
#define RUN_HANDOFF_GRACE_MS   40000    // ...so a gap this long is not yet the end,
#define RUN_EXIT_GRACE_MS      5000     // while later a gap this long is.

// ---- files -------------------------------------------------------------------

static BOOL FileExists(const wchar_t* Path)
{
	DWORD Attributes = GetFileAttributesW(Path);
	return(Attributes != INVALID_FILE_ATTRIBUTES && (Attributes & FILE_ATTRIBUTE_DIRECTORY) == 0);
}

static BOOL FolderExists(const wchar_t* Path)
{
	DWORD Attributes = GetFileAttributesW(Path);
	return(Attributes != INVALID_FILE_ATTRIBUTES && (Attributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
}

static void TrimSlashes(wchar_t* Path)
{
	size_t Length = wcslen(Path);
	while (Length > 3 && (Path[Length - 1] == L'\\' || Path[Length - 1] == L'/'))
	{
		Path[--Length] = L'\0';
	}
}

static void FreeFile(void* Data)
{
	if (Data != NULL)
	{
		HeapFree(GetProcessHeap(), 0, Data);
	}
}

// Reads a whole file, which another program may have open. Two zero bytes follow the data,
// so text can be used as a string. On failure returns NULL and *Error says why.
static BYTE* ReadWholeFile(const wchar_t* Path, size_t* Size, DWORD* Error)
{
	BYTE* Data = NULL;
	LARGE_INTEGER Length;
	DWORD Failure = ERROR_SUCCESS;

	*Size = 0;
	HANDLE File = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
		OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (File == INVALID_HANDLE_VALUE)
	{
		Failure = GetLastError();
	}
	else
	{
		if (!GetFileSizeEx(File, &Length))
		{
			Failure = GetLastError();
		}
		else if (Length.QuadPart > MAX_FILE_BYTES)
		{
			Failure = ERROR_FILE_TOO_LARGE;
		}
		else if ((Data = (BYTE*)HeapAlloc(GetProcessHeap(), 0, (size_t)Length.QuadPart + 2)) == NULL)
		{
			Failure = ERROR_NOT_ENOUGH_MEMORY;
		}
		else
		{
			DWORD Total = 0;
			DWORD Read = 0;
			while (Total < Length.LowPart && ReadFile(File, Data + Total, Length.LowPart - Total, &Read, NULL) && Read > 0)
			{
				Total += Read;
			}
			if (Total != Length.LowPart)
			{
				Failure = ERROR_READ_FAULT;
				FreeFile(Data);
				Data = NULL;
			}
			else
			{
				Data[Total] = 0;
				Data[Total + 1] = 0;
				*Size = Total;
			}
		}
		CloseHandle(File);
	}
	if (Error != NULL)
	{
		*Error = Failure;
	}
	return(Data);
}

// Writes next to the file and then swaps it in, so a reader never sees half a file.
static DWORD WriteWholeFile(const wchar_t* Path, const BYTE* Data, size_t Size)
{
	wchar_t Temp[MAX_PATH + 32];
	DWORD Written = 0;
	DWORD Error = ERROR_SUCCESS;

	if (swprintf_s(Temp, _countof(Temp), L"%s.couchswitch.tmp", Path) < 0)
	{
		return(ERROR_FILENAME_EXCED_RANGE);
	}
	HANDLE File = CreateFileW(Temp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (File == INVALID_HANDLE_VALUE)
	{
		return(GetLastError());
	}
	if (!WriteFile(File, Data, (DWORD)Size, &Written, NULL) || Written != (DWORD)Size)
	{
		Error = GetLastError();
		if (Error == ERROR_SUCCESS) Error = ERROR_WRITE_FAULT;
	}
	CloseHandle(File);
	if (Error == ERROR_SUCCESS && !MoveFileExW(Temp, Path, MOVEFILE_REPLACE_EXISTING))
	{
		Error = GetLastError();
	}
	if (Error != ERROR_SUCCESS)
	{
		DeleteFileW(Temp);
	}
	return(Error);
}

static BOOL ToUtf8(const wchar_t* Wide, char* Out, size_t OutCount)
{
	Out[0] = '\0';
	return(WideCharToMultiByte(CP_UTF8, 0, Wide, -1, Out, (int)OutCount, NULL, NULL) > 0);
}

static BOOL IsProcessRunning(const wchar_t* Name)
{
	BOOL Running = FALSE;
	HANDLE Snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (Snapshot != INVALID_HANDLE_VALUE)
	{
		PROCESSENTRY32W Entry = { sizeof(Entry) };
		if (Process32FirstW(Snapshot, &Entry))
		{
			do
			{
				if (_wcsicmp(Entry.szExeFile, Name) == 0)
				{
					Running = TRUE;
					break;
				}
			} while (Process32NextW(Snapshot, &Entry));
		}
		CloseHandle(Snapshot);
	}
	return(Running);
}

// ---- JSON --------------------------------------------------------------------
// The launcher's files are nested, so the flat readers in Tv.c are not enough. These walk
// the text in place: a value is a pointer to its first character.

static const char* JsonSpace(const char* Cursor)
{
	while (*Cursor == ' ' || *Cursor == '\t' || *Cursor == '\r' || *Cursor == '\n') Cursor++;
	return(Cursor);
}

// Cursor is at the opening quote. Returns the character after the closing one, or NULL.
static const char* JsonSkipString(const char* Cursor)
{
	Cursor++;
	while (*Cursor != '\0' && *Cursor != '"')
	{
		if (*Cursor == '\\' && Cursor[1] != '\0') Cursor++;
		Cursor++;
	}
	return(*Cursor == '"' ? Cursor + 1 : NULL);
}

// Returns the character after the value that starts at Cursor, or NULL if it is malformed.
static const char* JsonSkipValue(const char* Cursor)
{
	Cursor = JsonSpace(Cursor);
	if (*Cursor == '"')
	{
		return(JsonSkipString(Cursor));
	}
	if (*Cursor == '{' || *Cursor == '[')
	{
		int Depth = 0;
		while (*Cursor != '\0')
		{
			if (*Cursor == '"')
			{
				Cursor = JsonSkipString(Cursor);
				if (Cursor == NULL) return(NULL);
				continue;
			}
			if (*Cursor == '{' || *Cursor == '[')
			{
				Depth++;
			}
			else if (*Cursor == '}' || *Cursor == ']')
			{
				if (--Depth == 0) return(Cursor + 1);
			}
			Cursor++;
		}
		return(NULL);
	}
	if (*Cursor == '\0' || *Cursor == ',' || *Cursor == '}' || *Cursor == ']')
	{
		return(NULL);
	}
	while (*Cursor != '\0' && *Cursor != ',' && *Cursor != '}' && *Cursor != ']' &&
		*Cursor != ' ' && *Cursor != '\t' && *Cursor != '\r' && *Cursor != '\n')
	{
		Cursor++;
	}
	return(Cursor);
}

// Steps through the members of an object. *Cursor starts at its '{' and is moved along.
// Returns the member's value and sets *Name to the quote that opens its name; NULL at the end.
static const char* JsonNextMember(const char** Cursor, const char** Name)
{
	const char* At = JsonSpace(*Cursor);
	if (*At == '{' || *At == ',') At = JsonSpace(At + 1);
	if (*At != '"') return(NULL);
	*Name = At;
	At = JsonSkipString(At);
	if (At == NULL) return(NULL);
	At = JsonSpace(At);
	if (*At != ':') return(NULL);
	const char* Value = JsonSpace(At + 1);
	const char* End = JsonSkipValue(Value);
	if (End == NULL) return(NULL);
	*Cursor = End;
	return(Value);
}

// The same for the elements of an array; *Cursor starts at its '['.
static const char* JsonNextElement(const char** Cursor)
{
	const char* At = JsonSpace(*Cursor);
	if (*At == '[' || *At == ',') At = JsonSpace(At + 1);
	if (*At == ']' || *At == '\0') return(NULL);
	const char* End = JsonSkipValue(At);
	if (End == NULL) return(NULL);
	*Cursor = End;
	return(At);
}

// The value of the member called Name in the object at Object, or NULL.
static const char* JsonMember(const char* Object, const char* Name)
{
	if (Object == NULL || *Object != '{') return(NULL);
	size_t Length = strlen(Name);
	const char* Cursor = Object;
	const char* Key;
	const char* Value;
	while ((Value = JsonNextMember(&Cursor, &Key)) != NULL)
	{
		if (strncmp(Key + 1, Name, Length) == 0 && Key[1 + Length] == '"')
		{
			return(Value);
		}
	}
	return(NULL);
}

static BOOL JsonIsTrue(const char* Value)
{
	return(Value != NULL && strncmp(Value, "true", 4) == 0);
}

// A string value as text. Too long a string is cut off.
static BOOL JsonText(const char* Value, wchar_t* Out, size_t OutCount)
{
	size_t Length = 0;
	Out[0] = L'\0';
	if (Value == NULL || *Value != '"') return(FALSE);
	const unsigned char* Cursor = (const unsigned char*)Value + 1;
	while (*Cursor != '\0' && *Cursor != '"')
	{
		unsigned long Code;
		if (*Cursor == '\\')
		{
			Cursor++;
			switch (*Cursor)
			{
				case 'n': Code = '\n'; break;
				case 't': Code = '\t'; break;
				case 'r': Code = '\r'; break;
				case 'b': Code = '\b'; break;
				case 'f': Code = '\f'; break;
				case 'u':
				{
					Code = 0;
					for (int i = 1; i <= 4; i++)
					{
						unsigned char Digit = Cursor[i];
						unsigned long Number;
						if (Digit >= '0' && Digit <= '9') Number = (unsigned long)(Digit - '0');
						else if (Digit >= 'a' && Digit <= 'f') Number = (unsigned long)(Digit - 'a' + 10);
						else if (Digit >= 'A' && Digit <= 'F') Number = (unsigned long)(Digit - 'A' + 10);
						else return(FALSE);
						Code = Code * 16 + Number;
					}
					Cursor += 4;
					break;
				}
				case '\0': return(FALSE);
				default: Code = *Cursor; break;
			}
			Cursor++;
			// An escaped \uXXXX is one UTF-16 unit as it stands, surrogates included.
			if (Length + 1 >= OutCount) break;
			Out[Length++] = (wchar_t)Code;
			continue;
		}
		int Extra = 0;
		if (*Cursor < 0x80) Code = *Cursor;
		else if ((*Cursor & 0xE0) == 0xC0) { Code = *Cursor & 0x1FUL; Extra = 1; }
		else if ((*Cursor & 0xF0) == 0xE0) { Code = *Cursor & 0x0FUL; Extra = 2; }
		else if ((*Cursor & 0xF8) == 0xF0) { Code = *Cursor & 0x07UL; Extra = 3; }
		else Code = 0xFFFD;
		Cursor++;
		while (Extra-- > 0 && (*Cursor & 0xC0) == 0x80)
		{
			Code = (Code << 6) | (*Cursor++ & 0x3FUL);
		}
		if (Code >= 0x10000)
		{
			if (Length + 2 >= OutCount) break;
			Code -= 0x10000;
			Out[Length++] = (wchar_t)(0xD800 + (Code >> 10));
			Out[Length++] = (wchar_t)(0xDC00 + (Code & 0x3FF));
		}
		else
		{
			if (Length + 1 >= OutCount) break;
			Out[Length++] = (wchar_t)Code;
		}
	}
	Out[Length] = L'\0';
	return(TRUE);
}

// A string value that has to be an identifier: letters, digits, '.', '_' and '-' only.
// These end up in a link and on a command line, so anything else is refused.
static BOOL JsonId(const char* Value, char* Out, size_t OutCount)
{
	size_t Length = 0;
	Out[0] = '\0';
	if (Value == NULL || *Value != '"') return(FALSE);
	for (const char* Cursor = Value + 1; *Cursor != '"'; Cursor++)
	{
		char Letter = *Cursor;
		BOOL Allowed = (Letter >= '0' && Letter <= '9') || (Letter >= 'a' && Letter <= 'z') ||
			(Letter >= 'A' && Letter <= 'Z') || Letter == '.' || Letter == '_' || Letter == '-';
		if (!Allowed || Length + 1 >= OutCount)
		{
			Out[0] = '\0';
			return(FALSE);
		}
		Out[Length++] = Letter;
	}
	Out[Length] = '\0';
	return(Length > 0);
}

// A string value of plain printable ASCII, such as a web address.
static BOOL JsonAscii(const char* Value, char* Out, size_t OutCount)
{
	size_t Length = 0;
	Out[0] = '\0';
	if (Value == NULL || *Value != '"') return(FALSE);
	for (const char* Cursor = Value + 1; *Cursor != '"'; Cursor++)
	{
		char Letter = *Cursor;
		if (Letter == '\\') Letter = *++Cursor;
		if (Letter < 0x20 || Letter > 0x7E || Length + 1 >= OutCount)
		{
			Out[0] = '\0';
			return(FALSE);
		}
		Out[Length++] = Letter;
	}
	Out[Length] = '\0';
	return(TRUE);
}

static const char* JsonStart(const BYTE* Data)
{
	const char* Text = (const char*)Data;
	if ((BYTE)Text[0] == 0xEF && (BYTE)Text[1] == 0xBB && (BYTE)Text[2] == 0xBF) Text += 3;
	return(JsonSpace(Text));
}

// ---- the installed Epic games ---------------------------------------------------

typedef struct _EPIC_GAME
{
	char Namespace[EPIC_ID_COUNT];
	char ItemId[EPIC_ID_COUNT];
	char AppName[EPIC_ID_COUNT];
	wchar_t Title[EPIC_TITLE_COUNT];
	wchar_t InstallDir[MAX_PATH];   // No slash at the end.
	wchar_t Executable[MAX_PATH];   // Full path of the program the launcher starts.
	char TallMd5[40];               // The cover: its name in the launcher's picture folder...
	char TallUrl[EPIC_URL_COUNT];   // ...and where it comes from.
	char WideMd5[40];               // The same for the wide picture.
	char WideUrl[EPIC_URL_COUNT];
} EPIC_GAME;

typedef struct _EPIC_LIBRARY
{
	wchar_t Folder[MAX_PATH];       // The launcher's data folder.
	EPIC_GAME* Games;
	int Count;
	int Capacity;
} EPIC_LIBRARY;

// The launcher's data folder. COUCHSWITCH_EPIC_DIR overrides it for the tests.
static BOOL EpicFolder(wchar_t* Folder, DWORD FolderCount)
{
	DWORD Length = GetEnvironmentVariableW(L"COUCHSWITCH_EPIC_DIR", Folder, FolderCount);
	if (Length > 0 && Length < FolderCount)
	{
		TrimSlashes(Folder);
		return(FolderExists(Folder));
	}
	DWORD Bytes = FolderCount * sizeof(wchar_t);
	if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Epic Games\\EpicGamesLauncher", L"AppDataPath",
		RRF_RT_REG_SZ, NULL, Folder, &Bytes) == ERROR_SUCCESS)
	{
		TrimSlashes(Folder);
		if (FolderExists(Folder)) return(TRUE);
	}
	wchar_t Base[MAX_PATH];
	if (FAILED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, Base)) ||
		swprintf_s(Folder, FolderCount, L"%s\\com.epicgames.eglv2", Base) < 0)
	{
		return(FALSE);
	}
	return(FolderExists(Folder));
}

static void LibraryFree(EPIC_LIBRARY* Library)
{
	if (Library->Games != NULL)
	{
		HeapFree(GetProcessHeap(), 0, Library->Games);
	}
	Library->Games = NULL;
	Library->Count = 0;
	Library->Capacity = 0;
}

static int LibraryFind(const EPIC_LIBRARY* Library, const char* Namespace, const char* ItemId, const char* AppName)
{
	for (int i = 0; i < Library->Count; i++)
	{
		const EPIC_GAME* Game = &Library->Games[i];
		if (strcmp(Game->AppName, AppName) == 0 && strcmp(Game->ItemId, ItemId) == 0 &&
			strcmp(Game->Namespace, Namespace) == 0)
		{
			return(i);
		}
	}
	return(-1);
}

// Returns the index of a new, empty game, or -1 when memory has run out.
static int LibraryAdd(EPIC_LIBRARY* Library, const char* Namespace, const char* ItemId, const char* AppName)
{
	if (Library->Count == Library->Capacity)
	{
		int Capacity = Library->Capacity == 0 ? 128 : Library->Capacity * 2;
		EPIC_GAME* Games = Library->Games == NULL ?
			(EPIC_GAME*)HeapAlloc(GetProcessHeap(), 0, (size_t)Capacity * sizeof(EPIC_GAME)) :
			(EPIC_GAME*)HeapReAlloc(GetProcessHeap(), 0, Library->Games, (size_t)Capacity * sizeof(EPIC_GAME));
		if (Games == NULL) return(-1);
		Library->Games = Games;
		Library->Capacity = Capacity;
	}
	EPIC_GAME* Game = &Library->Games[Library->Count];
	ZeroMemory(Game, sizeof(*Game));
	strcpy_s(Game->Namespace, sizeof(Game->Namespace), Namespace);
	strcpy_s(Game->ItemId, sizeof(Game->ItemId), ItemId);
	strcpy_s(Game->AppName, sizeof(Game->AppName), AppName);
	return(Library->Count++);
}

static void GameKey(const EPIC_GAME* Game, char* Key, size_t KeyCount)
{
	sprintf_s(Key, KeyCount, "%s:%s:%s", Game->Namespace, Game->ItemId, Game->AppName);
}

// Whether the drive a folder is on can be reached. A network path counts as reachable.
static BOOL DriveIsThere(const wchar_t* Folder)
{
	wchar_t Root[4] = L"?:\\";
	if (Folder[0] == L'\0' || Folder[1] != L':') return(TRUE);
	Root[0] = Folder[0];
	return(GetFileAttributesW(Root) != INVALID_FILE_ATTRIBUTES);
}

// What is installed. The file is a journal: the last line of an installation counts, and
// when the launcher tidies the file up, an installation that is gone has no line at all.
// An add-on has its own line, which names the game it belongs to; those are skipped.
// A file that cannot be read, or is not there, is an error, not "nothing installed": the
// caller must not take all the shortcuts out of Steam because the launcher was rewriting
// the file. The same goes for a game on a drive that is not there right now.
static DWORD ReadInstalled(EPIC_LIBRARY* Library)
{
	typedef struct _LATEST { char Id[64]; const char* Line; } LATEST;
	enum { MAX_INSTALLATIONS = 1024 };
	wchar_t Path[MAX_PATH];
	BYTE* Data = NULL;
	size_t Size = 0;
	DWORD Error = ERROR_SUCCESS;
	DWORD Result = ERROR_SUCCESS;
	int Count = 0;

	if (swprintf_s(Path, _countof(Path), L"%s\\installations.jsonl", Library->Folder) < 0)
	{
		return(ERROR_FILENAME_EXCED_RANGE);
	}
	for (int Attempt = 0; Attempt < 5 && Data == NULL; Attempt++)
	{
		if (Attempt > 0) Sleep(200);
		Data = ReadWholeFile(Path, &Size, &Error);
	}
	if (Data == NULL)
	{
		// No file at all is what a launcher that has never installed anything has, but
		// also what one in the middle of replacing its file has: like no launcher.
		return(Error == ERROR_FILE_NOT_FOUND ? ERROR_PATH_NOT_FOUND : Error);
	}
	LATEST* Latest = (LATEST*)HeapAlloc(GetProcessHeap(), 0, MAX_INSTALLATIONS * sizeof(LATEST));
	if (Latest == NULL)
	{
		FreeFile(Data);
		return(ERROR_NOT_ENOUGH_MEMORY);
	}

	char* Line = (char*)Data;
	while (*Line != '\0')
	{
		char* End = strchr(Line, '\n');
		if (End != NULL) *End = '\0';
		const char* Object = JsonSpace(Line);
		char Id[64];
		if (*Object == '{' && JsonId(JsonMember(Object, "installationId"), Id, sizeof(Id)))
		{
			int Slot = 0;
			while (Slot < Count && strcmp(Latest[Slot].Id, Id) != 0) Slot++;
			if (Slot < MAX_INSTALLATIONS)
			{
				strcpy_s(Latest[Slot].Id, sizeof(Latest[Slot].Id), Id);
				Latest[Slot].Line = Object;
				if (Slot == Count) Count++;
			}
		}
		if (End == NULL) break;
		Line = End + 1;
	}

	for (int i = 0; i < Count; i++)
	{
		const char* Object = Latest[i].Line;
		char Namespace[EPIC_ID_COUNT], ItemId[EPIC_ID_COUNT], AppName[EPIC_ID_COUNT];
		wchar_t Folder[MAX_PATH], Program[MAX_PATH], Full[MAX_PATH];
		const char* Parent = JsonMember(Object, "parentInstallationId");
		if (Parent != NULL && Parent[0] == '"' && Parent[1] != '"') continue;
		if (!JsonIsTrue(JsonMember(Object, "complete"))) continue;
		if (!JsonId(JsonMember(Object, "namespace"), Namespace, sizeof(Namespace)) ||
			!JsonId(JsonMember(Object, "itemId"), ItemId, sizeof(ItemId)) ||
			!JsonId(JsonMember(Object, "artifactId"), AppName, sizeof(AppName)) ||
			!JsonText(JsonMember(Object, "dir"), Folder, _countof(Folder)) ||
			!JsonText(JsonMember(Object, "launchExecutable"), Program, _countof(Program)) ||
			Folder[0] == L'\0' || Program[0] == L'\0')
		{
			continue;
		}
		TrimSlashes(Folder);
		for (wchar_t* Letter = Program; *Letter != L'\0'; Letter++)
		{
			if (*Letter == L'/') *Letter = L'\\';
		}
		if (swprintf_s(Full, _countof(Full), L"%s\\%s", Folder, Program) < 0) continue;
		if (!FileExists(Full))
		{
			// Deleted by hand, or on a drive that is not there right now (unplugged, still
			// locked, not mounted yet)? In the second case nothing is known about the game.
			if (DriveIsThere(Folder)) continue;
			Result = ERROR_NOT_READY;
			break;
		}

		int Index = LibraryFind(Library, Namespace, ItemId, AppName);
		if (Index < 0) Index = LibraryAdd(Library, Namespace, ItemId, AppName);
		if (Index < 0)
		{
			Result = ERROR_NOT_ENOUGH_MEMORY;
			break;
		}
		EPIC_GAME* Game = &Library->Games[Index];
		wcscpy_s(Game->InstallDir, _countof(Game->InstallDir), Folder);
		wcscpy_s(Game->Executable, _countof(Game->Executable), Full);
	}
	HeapFree(GetProcessHeap(), 0, Latest);
	FreeFile(Data);
	return(Result);
}

// The name and the pictures of each installed game, from the launcher's catalog.
static void ReadCatalog(EPIC_LIBRARY* Library)
{
	wchar_t Path[MAX_PATH];
	size_t Size;

	if (swprintf_s(Path, _countof(Path), L"%s\\cache\\prod\\catalog-cache.json", Library->Folder) < 0) return;
	BYTE* Data = ReadWholeFile(Path, &Size, NULL);
	if (Data == NULL) return;
	const char* Items = JsonMember(JsonStart(Data), "items");
	const char* Cursor = Items;
	const char* Name;
	const char* Entry;
	while (Items != NULL && *Items == '{' && (Entry = JsonNextMember(&Cursor, &Name)) != NULL)
	{
		char Id[EPIC_ID_COUNT];
		const char* Item = JsonMember(Entry, "item");
		if (Item == NULL || !JsonId(JsonMember(Item, "id"), Id, sizeof(Id))) continue;
		for (int i = 0; i < Library->Count; i++)
		{
			EPIC_GAME* Game = &Library->Games[i];
			if (strcmp(Game->ItemId, Id) != 0) continue;
			JsonText(JsonMember(Item, "title"), Game->Title, _countof(Game->Title));
			const char* Images = JsonMember(Item, "keyImages");
			const char* Walk = Images;
			const char* Image;
			while (Images != NULL && *Images == '[' && (Image = JsonNextElement(&Walk)) != NULL)
			{
				char Kind[48];
				if (!JsonAscii(JsonMember(Image, "type"), Kind, sizeof(Kind))) continue;
				if (strcmp(Kind, "DieselGameBoxTall") == 0)
				{
					JsonAscii(JsonMember(Image, "url"), Game->TallUrl, sizeof(Game->TallUrl));
					JsonId(JsonMember(Image, "md5"), Game->TallMd5, sizeof(Game->TallMd5));
				}
				else if (strcmp(Kind, "DieselGameBox") == 0)
				{
					JsonAscii(JsonMember(Image, "url"), Game->WideUrl, sizeof(Game->WideUrl));
					JsonId(JsonMember(Image, "md5"), Game->WideMd5, sizeof(Game->WideMd5));
				}
			}
		}
	}
	FreeFile(Data);
}

// Reads which games are installed. Returns ERROR_PATH_NOT_FOUND when the launcher's data is
// not there, or why the list of installations could not be read.
static DWORD LibraryLoad(EPIC_LIBRARY* Library)
{
	ZeroMemory(Library, sizeof(*Library));
	if (!EpicFolder(Library->Folder, _countof(Library->Folder)))
	{
		return(ERROR_PATH_NOT_FOUND);
	}
	DWORD Result = ReadInstalled(Library);
	if (Result != ERROR_SUCCESS)
	{
		LibraryFree(Library);
		return(Result);
	}
	ReadCatalog(Library);
	for (int i = 0; i < Library->Count; i++)
	{
		// Not in the catalog: the name of its folder will do.
		EPIC_GAME* Game = &Library->Games[i];
		const wchar_t* Slash = wcsrchr(Game->InstallDir, L'\\');
		if (Game->Title[0] == L'\0')
		{
			wcscpy_s(Game->Title, _countof(Game->Title), Slash != NULL ? Slash + 1 : Game->InstallDir);
		}
	}
	return(ERROR_SUCCESS);
}

// COUCHSWITCH_EPIC_FAKE_LINKS=1 only logs the links, for the tests. The test then plays
// the launcher's part itself, and the waits further down are cut short.
static BOOL FakeLinks(void)
{
	wchar_t Value[4];
	return(GetEnvironmentVariableW(L"COUCHSWITCH_EPIC_FAKE_LINKS", Value, _countof(Value)) == 1 && Value[0] == L'1');
}

// Asks the launcher to start a game, with the link it registers itself.
static BOOL OpenEpicLink(const EPIC_GAME* Game)
{
	wchar_t Link[4 * EPIC_ID_COUNT + 96];
	if (swprintf_s(Link, _countof(Link), L"com.epicgames.launcher://apps/%S%%3A%S%%3A%S?action=launch&silent=true",
		Game->Namespace, Game->ItemId, Game->AppName) < 0)
	{
		return(FALSE);
	}
	if (FakeLinks())
	{
		EpicLog(L"Test mode: would open %s", Link);
		return(TRUE);
	}
	return((INT_PTR)ShellExecuteW(NULL, L"open", Link, NULL, NULL, SW_SHOWNORMAL) > 32);
}

// ---- Steam's shortcut file ----------------------------------------------------

// Steam's folder. COUCHSWITCH_STEAM_DIR overrides it for the tests.
static BOOL SteamFolder(wchar_t* Folder, DWORD FolderCount)
{
	BOOL Found = FALSE;
	DWORD Length = GetEnvironmentVariableW(L"COUCHSWITCH_STEAM_DIR", Folder, FolderCount);
	if (Length > 0 && Length < FolderCount)
	{
		Found = TRUE;
	}
	else
	{
		DWORD Bytes = FolderCount * sizeof(wchar_t);
		Found = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath",
			RRF_RT_REG_SZ, NULL, Folder, &Bytes) == ERROR_SUCCESS;
		if (!Found)
		{
			Bytes = FolderCount * sizeof(wchar_t);
			Found = RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", L"InstallPath",
				RRF_RT_REG_SZ, NULL, Folder, &Bytes) == ERROR_SUCCESS;
		}
	}
	if (!Found) return(FALSE);
	for (wchar_t* Letter = Folder; *Letter != L'\0'; Letter++)
	{
		if (*Letter == L'/') *Letter = L'\\';
	}
	TrimSlashes(Folder);
	return(FolderExists(Folder));
}

// The "config" folder of every Steam account that has signed in on this PC.
static int SteamUserFolders(wchar_t Folders[][MAX_PATH], int Maximum)
{
	wchar_t Steam[MAX_PATH];
	wchar_t Pattern[MAX_PATH];
	WIN32_FIND_DATAW Found;
	int Count = 0;

	if (!SteamFolder(Steam, _countof(Steam)) ||
		swprintf_s(Pattern, _countof(Pattern), L"%s\\userdata\\*", Steam) < 0)
	{
		return(0);
	}
	HANDLE Find = FindFirstFileW(Pattern, &Found);
	if (Find == INVALID_HANDLE_VALUE) return(0);
	do
	{
		BOOL Digits = Found.cFileName[0] != L'\0';
		for (const wchar_t* Letter = Found.cFileName; *Letter != L'\0'; Letter++)
		{
			if (*Letter < L'0' || *Letter > L'9') Digits = FALSE;
		}
		if ((Found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 || !Digits || wcscmp(Found.cFileName, L"0") == 0) continue;
		if (Count < Maximum &&
			swprintf_s(Folders[Count], MAX_PATH, L"%s\\userdata\\%s\\config", Steam, Found.cFileName) >= 0 &&
			FolderExists(Folders[Count]))
		{
			Count++;
		}
	} while (FindNextFileW(Find, &Found));
	FindClose(Find);
	return(Count);
}

static DWORD Crc32(const char* Text)
{
	DWORD Crc = 0xFFFFFFFF;
	for (const unsigned char* Cursor = (const unsigned char*)Text; *Cursor != '\0'; Cursor++)
	{
		Crc ^= *Cursor;
		for (int Bit = 0; Bit < 8; Bit++)
		{
			Crc = (Crc >> 1) ^ (0xEDB88320 & (0 - (Crc & 1)));
		}
	}
	return(~Crc);
}

// A growing run of bytes. A failed allocation is remembered and checked once, at the end.
typedef struct _BYTES
{
	BYTE* Data;
	size_t Size;
	size_t Capacity;
	BOOL Failed;
} BYTES;

static void BytesAdd(BYTES* Bytes, const void* Data, size_t Size)
{
	if (Bytes->Failed) return;
	if (Bytes->Size + Size > Bytes->Capacity)
	{
		size_t Capacity = Bytes->Capacity == 0 ? 4096 : Bytes->Capacity;
		while (Capacity < Bytes->Size + Size) Capacity *= 2;
		BYTE* Grown = Bytes->Data == NULL ?
			(BYTE*)HeapAlloc(GetProcessHeap(), 0, Capacity) :
			(BYTE*)HeapReAlloc(GetProcessHeap(), 0, Bytes->Data, Capacity);
		if (Grown == NULL)
		{
			Bytes->Failed = TRUE;
			return;
		}
		Bytes->Data = Grown;
		Bytes->Capacity = Capacity;
	}
	memcpy(Bytes->Data + Bytes->Size, Data, Size);
	Bytes->Size += Size;
}

static void BytesByte(BYTES* Bytes, BYTE Value)
{
	BytesAdd(Bytes, &Value, 1);
}

static void BytesText(BYTES* Bytes, const char* Text)
{
	BytesAdd(Bytes, Text, strlen(Text) + 1);
}

static void BytesFree(BYTES* Bytes)
{
	if (Bytes->Data != NULL) HeapFree(GetProcessHeap(), 0, Bytes->Data);
	ZeroMemory(Bytes, sizeof(*Bytes));
}

// Valve's binary format: each member is a type byte, a name and a value. Type 0 is a
// group of members that ends with a byte 8, type 1 a string, type 2 a 32-bit number.
#define VDF_GROUP   0
#define VDF_STRING  1
#define VDF_NUMBER  2
#define VDF_END     8

static void VdfString(BYTES* Out, const char* Name, const char* Value)
{
	BytesByte(Out, VDF_STRING);
	BytesText(Out, Name);
	BytesText(Out, Value);
}

static void VdfNumber(BYTES* Out, const char* Name, DWORD Value)
{
	BytesByte(Out, VDF_NUMBER);
	BytesText(Out, Name);
	BytesAdd(Out, &Value, sizeof(Value));
}

static const BYTE* VdfSkipName(const BYTE* Cursor, const BYTE* End)
{
	while (Cursor < End && *Cursor != 0) Cursor++;
	return(Cursor < End ? Cursor + 1 : NULL);
}

// Returns the byte after a value of the given type, or NULL when it does not fit the file
// or is of a kind not known here.
static const BYTE* VdfSkipValue(const BYTE* Cursor, const BYTE* End, BYTE Type)
{
	switch (Type)
	{
		case VDF_GROUP:
			for (;;)
			{
				if (Cursor >= End) return(NULL);
				BYTE Inner = *Cursor++;
				if (Inner == VDF_END) return(Cursor);
				Cursor = VdfSkipName(Cursor, End);
				if (Cursor == NULL) return(NULL);
				Cursor = VdfSkipValue(Cursor, End, Inner);
				if (Cursor == NULL) return(NULL);
			}
		case VDF_STRING:
			return(VdfSkipName(Cursor, End));
		case VDF_NUMBER:
		case 3:     // float
		case 4:     // pointer
		case 6:     // colour
			return(End - Cursor >= 4 ? Cursor + 4 : NULL);
		case 7:     // 64-bit numbers
		case 10:
			return(End - Cursor >= 8 ? Cursor + 8 : NULL);
		default:
			return(NULL);
	}
}

// One entry of the file as it was read.
typedef struct _SHORTCUT
{
	const BYTE* Body;       // From after the entry's name up to and including its end byte.
	size_t BodySize;
	DWORD AppId;
	DWORD LastPlayTime;
	char Exe[MAX_PATH * 3 + 4];
	char Options[4 * EPIC_ID_COUNT];
} SHORTCUT;

// Returns how many entries the file holds, or -1 when it is not laid out as expected. In
// that case the file is left alone.
static int ParseShortcuts(const BYTE* Data, size_t Size, SHORTCUT* Shortcuts, int Maximum)
{
	static const char Header[] = "shortcuts";
	const BYTE* Cursor = Data;
	const BYTE* End = Data + Size;
	int Count = 0;

	if (Size == 0) return(0);
	if (Size < sizeof(Header) + 2 || Cursor[0] != VDF_GROUP || _stricmp((const char*)Cursor + 1, Header) != 0)
	{
		return(-1);
	}
	Cursor += 1 + sizeof(Header);
	for (;;)
	{
		if (Cursor >= End) return(-1);
		BYTE Type = *Cursor++;
		if (Type == VDF_END) break;
		if (Type != VDF_GROUP || Count >= Maximum) return(-1);
		Cursor = VdfSkipName(Cursor, End);
		if (Cursor == NULL) return(-1);

		SHORTCUT* Shortcut = &Shortcuts[Count];
		ZeroMemory(Shortcut, sizeof(*Shortcut));
		Shortcut->Body = Cursor;
		for (;;)
		{
			if (Cursor >= End) return(-1);
			BYTE Inner = *Cursor++;
			if (Inner == VDF_END) break;
			const char* Name = (const char*)Cursor;
			Cursor = VdfSkipName(Cursor, End);
			if (Cursor == NULL) return(-1);
			const BYTE* Value = Cursor;
			Cursor = VdfSkipValue(Cursor, End, Inner);
			if (Cursor == NULL) return(-1);
			if (Inner == VDF_STRING)
			{
				if (_stricmp(Name, "Exe") == 0) strncpy_s(Shortcut->Exe, sizeof(Shortcut->Exe), (const char*)Value, _TRUNCATE);
				else if (_stricmp(Name, "LaunchOptions") == 0) strncpy_s(Shortcut->Options, sizeof(Shortcut->Options), (const char*)Value, _TRUNCATE);
			}
			else if (Inner == VDF_NUMBER)
			{
				DWORD Number;
				memcpy(&Number, Value, sizeof(Number));
				if (_stricmp(Name, "appid") == 0) Shortcut->AppId = Number;
				else if (_stricmp(Name, "LastPlayTime") == 0) Shortcut->LastPlayTime = Number;
			}
		}
		Shortcut->BodySize = (size_t)(Cursor - Shortcut->Body);
		Count++;
	}
	// The file is written back as this group alone, so nothing else may be in it.
	if (End - Cursor != 1 || *Cursor != VDF_END) return(-1);
	return(Count);
}

static BOOL IsOurShortcut(const SHORTCUT* Shortcut)
{
	return(strncmp(Shortcut->Options, LAUNCH_OPTION, strlen(LAUNCH_OPTION)) == 0);
}

// An entry this app wants in the file.
typedef struct _WANTED
{
	char Options[4 * EPIC_ID_COUNT];
	char Name[EPIC_TITLE_COUNT * 3];
	char Icon[MAX_PATH * 3];
	DWORD OwnAppId;         // The number this app gives the entry.
	DWORD AppId;            // The number it has in the account at hand: an entry that is there keeps its own.
	int Game;               // Index among the installed games.
	BOOL Matched;
} WANTED;

static void BuildShortcut(BYTES* Out, const WANTED* Wanted, const char* Exe, const char* StartDir, DWORD AppId, DWORD LastPlayTime)
{
	VdfNumber(Out, "appid", AppId);
	VdfString(Out, "AppName", Wanted->Name);
	VdfString(Out, "Exe", Exe);
	VdfString(Out, "StartDir", StartDir);
	VdfString(Out, "icon", Wanted->Icon);
	VdfString(Out, "ShortcutPath", "");
	VdfString(Out, "LaunchOptions", Wanted->Options);
	VdfNumber(Out, "IsHidden", 0);
	VdfNumber(Out, "AllowDesktopConfig", 1);
	VdfNumber(Out, "AllowOverlay", 1);
	VdfNumber(Out, "OpenVR", 0);
	VdfNumber(Out, "Devkit", 0);
	VdfString(Out, "DevkitGameID", "");
	VdfNumber(Out, "DevkitOverrideAppID", 0);
	VdfNumber(Out, "LastPlayTime", LastPlayTime);
	VdfString(Out, "FlatpakAppID", "");
	VdfString(Out, "sortas", "");
	BytesByte(Out, VDF_GROUP);
	BytesText(Out, "tags");
	BytesByte(Out, VDF_END);
	BytesByte(Out, VDF_END);
}

static void BeginShortcut(BYTES* Out, int Index)
{
	char Name[16];
	sprintf_s(Name, sizeof(Name), "%d", Index);
	BytesByte(Out, VDF_GROUP);
	BytesText(Out, Name);
}

// ParseShortcuts already checked all boundaries. When migrating from CouchSwitch,
// retain the user's title, artwork, tags, play time, flags and any future fields.
static void RepointShortcut(BYTES* Out, const SHORTCUT* Shortcut, const char* Exe, const char* StartDir)
{
	const BYTE* Cursor = Shortcut->Body;
	const BYTE* End = Cursor + Shortcut->BodySize;
	BOOL HasExe = FALSE, HasDir = FALSE;
	while (Cursor < End && *Cursor != VDF_END)
	{
		const BYTE* Field = Cursor;
		BYTE Type = *Cursor++;
		const char* Name = (const char*)Cursor;
		Cursor = VdfSkipValue(VdfSkipName(Cursor, End), End, Type);
		if (Type == VDF_STRING && _stricmp(Name, "Exe") == 0)
		{
			VdfString(Out, Name, Exe);
			HasExe = TRUE;
		}
		else if (Type == VDF_STRING && _stricmp(Name, "StartDir") == 0)
		{
			VdfString(Out, Name, StartDir);
			HasDir = TRUE;
		}
		else BytesAdd(Out, Field, (size_t)(Cursor - Field));
	}
	if (!HasExe) VdfString(Out, "Exe", Exe);
	if (!HasDir) VdfString(Out, "StartDir", StartDir);
	BytesByte(Out, VDF_END);
}

// ---- pictures for Steam -------------------------------------------------------

static const wchar_t* gPictureTypes[] = { L"jpg", L"png", L"jpeg" };

static BOOL PictureExists(const wchar_t* Grid, DWORD AppId, const wchar_t* Suffix, wchar_t* Path, size_t PathCount)
{
	for (size_t i = 0; i < _countof(gPictureTypes); i++)
	{
		if (swprintf_s(Path, PathCount, L"%s\\%lu%s.%s", Grid, AppId, Suffix, gPictureTypes[i]) >= 0 && FileExists(Path))
		{
			return(TRUE);
		}
	}
	return(FALSE);
}

// The launcher keeps PNG pictures under a .jpg name as well, so look at the file itself.
static const wchar_t* PictureType(const wchar_t* Path)
{
	BYTE Head[4] = { 0 };
	DWORD Read = 0;
	HANDLE File = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (File != INVALID_HANDLE_VALUE)
	{
		ReadFile(File, Head, sizeof(Head), &Read, NULL);
		CloseHandle(File);
	}
	if (Read == 4 && Head[0] == 0x89 && Head[1] == 'P' && Head[2] == 'N' && Head[3] == 'G') return(L"png");
	if (Read >= 2 && Head[0] == 0xFF && Head[1] == 0xD8) return(L"jpg");
	return(NULL);
}

// Fetches a picture from Epic's servers, the address being the one in the launcher's own
// catalog. Only https is followed.
static BOOL DownloadPicture(const char* Url, const wchar_t* Path)
{
	wchar_t WideUrl[EPIC_URL_COUNT], Host[128], Object[EPIC_URL_COUNT], Extra[EPIC_URL_COUNT];
	URL_COMPONENTS Parts = { sizeof(Parts) };
	HINTERNET Session = NULL, Connection = NULL, Request = NULL;
	HANDLE File = INVALID_HANDLE_VALUE;
	DWORD Status = 0, StatusSize = sizeof(Status), Total = 0;
	BOOL Ok = FALSE;

	if (MultiByteToWideChar(CP_UTF8, 0, Url, -1, WideUrl, _countof(WideUrl)) <= 0) return(FALSE);
	Parts.lpszHostName = Host;
	Parts.dwHostNameLength = _countof(Host);
	Parts.lpszUrlPath = Object;
	Parts.dwUrlPathLength = _countof(Object);
	Parts.lpszExtraInfo = Extra;
	Parts.dwExtraInfoLength = _countof(Extra);
	if (!WinHttpCrackUrl(WideUrl, 0, 0, &Parts) || Parts.nScheme != INTERNET_SCHEME_HTTPS ||
		wcscat_s(Object, _countof(Object), Extra) != 0)
	{
		return(FALSE);
	}
	Session = WinHttpOpen(L"CouchSwitch", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
	if (Session == NULL) goto Exit;
	WinHttpSetTimeouts(Session, 5000, 5000, 10000, 15000);
	Connection = WinHttpConnect(Session, Host, Parts.nPort, 0);
	if (Connection == NULL) goto Exit;
	Request = WinHttpOpenRequest(Connection, L"GET", Object, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
	if (Request == NULL ||
		!WinHttpSendRequest(Request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
		!WinHttpReceiveResponse(Request, NULL) ||
		!WinHttpQueryHeaders(Request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
			&Status, &StatusSize, WINHTTP_NO_HEADER_INDEX) ||
		Status != 200)
	{
		goto Exit;
	}
	File = CreateFileW(Path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (File == INVALID_HANDLE_VALUE) goto Exit;
	for (;;)
	{
		BYTE Buffer[16384];
		DWORD Read = 0, Written = 0;
		if (!WinHttpReadData(Request, Buffer, sizeof(Buffer), &Read)) break;
		if (Read == 0)
		{
			Ok = Total > 0;
			break;
		}
		Total += Read;
		if (Total > MAX_PICTURE_BYTES || !WriteFile(File, Buffer, Read, &Written, NULL) || Written != Read) break;
	}

Exit:
	if (File != INVALID_HANDLE_VALUE)
	{
		CloseHandle(File);
		if (!Ok) DeleteFileW(Path);
	}
	if (Request != NULL) WinHttpCloseHandle(Request);
	if (Connection != NULL) WinHttpCloseHandle(Connection);
	if (Session != NULL) WinHttpCloseHandle(Session);
	return(Ok);
}

// Puts one picture into Steam's folder under the name Steam looks for: from the launcher's
// own picture folder if it is there, otherwise from Epic's servers. A picture that is
// already there - Steam's "set custom artwork" writes the same names - is never replaced.
static void EnsurePicture(const wchar_t* Grid, DWORD AppId, const wchar_t* Suffix, const wchar_t* EpicData, const char* Md5, const char* Url)
{
	wchar_t Path[MAX_PATH], Temp[MAX_PATH], Cached[MAX_PATH];
	const wchar_t* Type;

	if (PictureExists(Grid, AppId, Suffix, Path, _countof(Path))) return;
	if (swprintf_s(Temp, _countof(Temp), L"%s\\%lu%s.couchswitch.tmp", Grid, AppId, Suffix) < 0) return;
	if (Md5[0] != '\0' && swprintf_s(Cached, _countof(Cached), L"%s\\images\\%S.jpg", EpicData, Md5) >= 0 && FileExists(Cached))
	{
		if (!CopyFileW(Cached, Temp, FALSE)) return;
	}
	else if (Url[0] == '\0' || !DownloadPicture(Url, Temp))
	{
		return;
	}
	Type = PictureType(Temp);
	if (Type == NULL || swprintf_s(Path, _countof(Path), L"%s\\%lu%s.%s", Grid, AppId, Suffix, Type) < 0 ||
		!MoveFileExW(Temp, Path, 0))
	{
		DeleteFileW(Temp);
	}
}

// The cover for the library grid, the wide picture for the lists, and the same wide picture
// as the banner on the game's own page.
static void EnsurePictures(const wchar_t* Config, DWORD AppId, const EPIC_LIBRARY* Library, const EPIC_GAME* Game)
{
	wchar_t Grid[MAX_PATH], Wide[MAX_PATH], Hero[MAX_PATH];

	if (swprintf_s(Grid, _countof(Grid), L"%s\\grid", Config) < 0) return;
	CreateDirectoryW(Grid, NULL);
	EnsurePicture(Grid, AppId, L"p", Library->Folder, Game->TallMd5, Game->TallUrl);
	EnsurePicture(Grid, AppId, L"", Library->Folder, Game->WideMd5, Game->WideUrl);
	if (PictureExists(Grid, AppId, L"", Wide, _countof(Wide)) && !PictureExists(Grid, AppId, L"_hero", Hero, _countof(Hero)))
	{
		const wchar_t* Dot = wcsrchr(Wide, L'.');
		if (Dot != NULL && swprintf_s(Hero, _countof(Hero), L"%s\\%lu_hero%s", Grid, AppId, Dot) >= 0)
		{
			CopyFileW(Wide, Hero, TRUE);
		}
	}
}

static void DeletePictures(const wchar_t* Config, DWORD AppId)
{
	static const wchar_t* Suffixes[] = { L"p", L"", L"_hero", L"_logo" };
	wchar_t Grid[MAX_PATH], Path[MAX_PATH];

	if (swprintf_s(Grid, _countof(Grid), L"%s\\grid", Config) < 0) return;
	for (size_t i = 0; i < _countof(Suffixes); i++)
	{
		while (PictureExists(Grid, AppId, Suffixes[i], Path, _countof(Path)) && DeleteFileW(Path))
		{
		}
	}
}

// ---- bringing Steam's file in line ---------------------------------------------

// One account's file. Wanted is this app's list of entries; AppId and Matched in it are
// working values, set afresh for each account.
static DWORD SyncUser(const wchar_t* Config, WANTED* Wanted, int WantedCount, const char* Exe, const char* StartDir,
	const EPIC_LIBRARY* Library, EPIC_SYNC_REPORT* Report)
{
	wchar_t Path[MAX_PATH], Backup[MAX_PATH];
	size_t Size = 0;
	DWORD Error = ERROR_SUCCESS;
	DWORD Result = ERROR_SUCCESS;
	BYTES Out = { 0 };
	int Index = 0;
	int Added = 0, Removed = 0, Updated = 0;

	if (swprintf_s(Path, _countof(Path), L"%s\\shortcuts.vdf", Config) < 0 ||
		swprintf_s(Backup, _countof(Backup), L"%s\\shortcuts.vdf.couchswitch.bak", Config) < 0)
	{
		return(ERROR_FILENAME_EXCED_RANGE);
	}
	BYTE* Data = ReadWholeFile(Path, &Size, &Error);
	if (Data == NULL && Error != ERROR_FILE_NOT_FOUND)
	{
		return(Error);
	}
	SHORTCUT* Shortcuts = (SHORTCUT*)HeapAlloc(GetProcessHeap(), 0, STEAM_MAX_SHORTCUTS * sizeof(SHORTCUT));
	if (Shortcuts == NULL)
	{
		FreeFile(Data);
		return(ERROR_NOT_ENOUGH_MEMORY);
	}
	int Count = Data == NULL ? 0 : ParseShortcuts(Data, Size, Shortcuts, STEAM_MAX_SHORTCUTS);
	if (Count < 0)
	{
		EpicLog(L"Epic games in Steam: %s is not laid out as expected, so it is left alone.", Path);
		Result = ERROR_INVALID_DATA;
		goto Exit;
	}

	for (int i = 0; i < WantedCount; i++)
	{
		Wanted[i].Matched = FALSE;
		Wanted[i].AppId = Wanted[i].OwnAppId;
	}
	BytesByte(&Out, VDF_GROUP);
	BytesText(&Out, "shortcuts");
	for (int i = 0; i < Count; i++)
	{
		const SHORTCUT* Shortcut = &Shortcuts[i];
		if (!IsOurShortcut(Shortcut))
		{
			BeginShortcut(&Out, Index++);
			BytesAdd(&Out, Shortcut->Body, Shortcut->BodySize);
			continue;
		}
		int Match = 0;
		while (Match < WantedCount && (Wanted[Match].Matched || strcmp(Wanted[Match].Options, Shortcut->Options) != 0)) Match++;
		if (Match == WantedCount)
		{
			// The game is no longer installed (or the feature was turned off).
			// Defer artwork cleanup until the file has been committed.
			Removed++;
			continue;
		}
		Wanted[Match].Matched = TRUE;
		if (Shortcut->AppId != 0) Wanted[Match].AppId = Shortcut->AppId;
		BeginShortcut(&Out, Index++);
		if (_stricmp(Shortcut->Exe, Exe) == 0)
		{
			// As it is, with whatever the user has changed about it in Steam.
			BytesAdd(&Out, Shortcut->Body, Shortcut->BodySize);
		}
		else
		{
			// It starts another copy of this program, one that has moved or is gone.
			RepointShortcut(&Out, Shortcut, Exe, StartDir);
			Updated++;
		}
	}
	for (int i = 0; i < WantedCount; i++)
	{
		if (!Wanted[i].Matched)
		{
			BeginShortcut(&Out, Index++);
			BuildShortcut(&Out, &Wanted[i], Exe, StartDir, Wanted[i].AppId, 0);
			Added++;
		}
	}
	BytesByte(&Out, VDF_END);
	BytesByte(&Out, VDF_END);
	if (Out.Failed)
	{
		Result = ERROR_NOT_ENOUGH_MEMORY;
		goto Exit;
	}

	if (Added + Removed + Updated > 0 && (Data == NULL || Out.Size != Size || memcmp(Out.Data, Data, Size) != 0))
	{
		if (Data != NULL && !CopyFileW(Path, Backup, FALSE))
		{
			Result = GetLastError();
			goto Exit;
		}
		Result = WriteWholeFile(Path, Out.Data, Out.Size);
		if (Result != ERROR_SUCCESS) goto Exit;
		if (Removed > 0)
		{
			for (int i = 0; i < Count; i++)
			{
				if (!IsOurShortcut(&Shortcuts[i])) continue;
				int j = 0;
				while (j < WantedCount && Wanted[j].AppId != Shortcuts[i].AppId) j++;
				if (j == WantedCount) DeletePictures(Config, Shortcuts[i].AppId);
			}
		}
		Report->Changed = TRUE;
		Report->Added += Added;
		Report->Removed += Removed;
		Report->Updated += Updated;
	}
	for (int i = 0; i < WantedCount; i++)
	{
		EnsurePictures(Config, Wanted[i].AppId, Library, &Library->Games[Wanted[i].Game]);
	}

Exit:
	BytesFree(&Out);
	HeapFree(GetProcessHeap(), 0, Shortcuts);
	FreeFile(Data);
	return(Result);
}

DWORD EpicSteamSync(BOOL Show, EPIC_SYNC_REPORT* Report)
{
	static wchar_t Users[STEAM_MAX_USERS][MAX_PATH];   // Only used under the lock below.
	EPIC_LIBRARY Library = { 0 };
	WANTED* Wanted = NULL;
	int WantedCount = 0;
	DWORD Result = ERROR_SUCCESS;
	wchar_t Module[MAX_PATH], Folder[MAX_PATH];
	char Exe[MAX_PATH * 3 + 4], StartDir[MAX_PATH * 3 + 4], Plain[MAX_PATH * 3];

	ZeroMemory(Report, sizeof(*Report));
	// The app in the background and a one-shot command may both want to do this.
	HANDLE Lock = CreateMutexW(NULL, FALSE, L"Local\\CouchSwitchEpicSteamSync");
	if (Lock != NULL && WaitForSingleObject(Lock, 30000) == WAIT_TIMEOUT)
	{
		CloseHandle(Lock);
		return(ERROR_BUSY);
	}

	Report->Users = SteamUserFolders(Users, STEAM_MAX_USERS);
	if (Report->Users == 0)
	{
		Result = ERROR_PATH_NOT_FOUND;
		goto Exit;
	}
	DWORD Length = GetModuleFileNameW(NULL, Module, _countof(Module));
	if (Length == 0 || Length >= _countof(Module))
	{
		Result = ERROR_FILENAME_EXCED_RANGE;
		goto Exit;
	}
	wcscpy_s(Folder, _countof(Folder), Module);
	wchar_t* Slash = wcsrchr(Folder, L'\\');
	if (Slash != NULL) *Slash = L'\0';
	ToUtf8(Module, Plain, sizeof(Plain));
	sprintf_s(Exe, sizeof(Exe), "\"%s\"", Plain);
	// As Steam writes them itself: the program in quotes, its folder without, ending in a slash.
	ToUtf8(Folder, Plain, sizeof(Plain));
	sprintf_s(StartDir, sizeof(StartDir), "%s\\", Plain);

	if (Show)
	{
		Result = LibraryLoad(&Library);
		if (Result != ERROR_SUCCESS) goto Exit;
		Report->Installed = Library.Count;
		Wanted = (WANTED*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, ((size_t)Library.Count + 1) * sizeof(WANTED));
		if (Wanted == NULL)
		{
			Result = ERROR_NOT_ENOUGH_MEMORY;
			goto Exit;
		}
		for (int i = 0; i < Library.Count; i++)
		{
			const EPIC_GAME* Game = &Library.Games[i];
			char Key[4 * EPIC_ID_COUNT], Seed[4 * EPIC_ID_COUNT + 32];
			WANTED* Entry = &Wanted[WantedCount++];
			GameKey(Game, Key, sizeof(Key));
			sprintf_s(Entry->Options, sizeof(Entry->Options), "%s%s", LAUNCH_OPTION, Key);
			sprintf_s(Seed, sizeof(Seed), "couchswitch-epic:%s", Key);
			// Steam's numbers for non-Steam games have the top bit set.
			Entry->OwnAppId = Crc32(Seed) | 0x80000000;
			Entry->Game = i;
			ToUtf8(Game->Title, Entry->Name, sizeof(Entry->Name));
			ToUtf8(Game->Executable, Entry->Icon, sizeof(Entry->Icon));
		}
	}

	for (int i = 0; i < Report->Users; i++)
	{
		DWORD UserResult = SyncUser(Users[i], Wanted, WantedCount, Exe, StartDir, &Library, Report);
		if (UserResult != ERROR_SUCCESS) Result = UserResult;
	}
	Report->SteamRunning = Report->Changed && IsProcessRunning(L"steam.exe");

Exit:
	if (Wanted != NULL) HeapFree(GetProcessHeap(), 0, Wanted);
	LibraryFree(&Library);
	if (Lock != NULL)
	{
		ReleaseMutex(Lock);
		CloseHandle(Lock);
	}
	return(Result);
}

void EpicSteamLogReport(DWORD Result, const EPIC_SYNC_REPORT* Report, BOOL Show, BOOL Always)
{
	if (Result == ERROR_PATH_NOT_FOUND)
	{
		if (Always)
		{
			EpicLog(L"Epic games in Steam: nothing done, %s was not found.",
				Report->Users == 0 ? L"Steam (or an account that has signed in to it)" : L"the Epic Games Launcher's data");
		}
		return;
	}
	if (Result != ERROR_SUCCESS)
	{
		EpicLog(L"Epic games in Steam: failed with error %lu.", Result);
		return;
	}
	if (!Report->Changed && !Always) return;
	if (Show)
	{
		EpicLog(L"Epic games in Steam: %d installed; %d entries added, %d removed, %d repointed in %d Steam account(s).%s",
			Report->Installed, Report->Added, Report->Removed, Report->Updated, Report->Users,
			Report->SteamRunning ? L" Steam shows the change after it restarts." : L"");
	}
	else
	{
		EpicLog(L"Epic games in Steam: turned off, %d entries removed.%s", Report->Removed,
			Report->SteamRunning ? L" Steam shows the change after it restarts." : L"");
	}
}

void EpicSteamDescribe(wchar_t* Text, size_t TextCount)
{
	static wchar_t Users[STEAM_MAX_USERS][MAX_PATH];
	EPIC_LIBRARY Library = { 0 };
	wchar_t Steam[MAX_PATH] = L"not found";
	wchar_t Installed[400] = L"";
	int Ours = 0;

	SteamFolder(Steam, _countof(Steam));
	int UserCount = SteamUserFolders(Users, STEAM_MAX_USERS);
	for (int i = 0; i < UserCount; i++)
	{
		wchar_t Path[MAX_PATH];
		size_t Size;
		if (swprintf_s(Path, _countof(Path), L"%s\\shortcuts.vdf", Users[i]) < 0) continue;
		BYTE* Data = ReadWholeFile(Path, &Size, NULL);
		SHORTCUT* Shortcuts = (SHORTCUT*)HeapAlloc(GetProcessHeap(), 0, STEAM_MAX_SHORTCUTS * sizeof(SHORTCUT));
		if (Data != NULL && Shortcuts != NULL)
		{
			int Count = ParseShortcuts(Data, Size, Shortcuts, STEAM_MAX_SHORTCUTS);
			for (int s = 0; s < Count; s++)
			{
				if (IsOurShortcut(&Shortcuts[s])) Ours++;
			}
		}
		if (Shortcuts != NULL) HeapFree(GetProcessHeap(), 0, Shortcuts);
		FreeFile(Data);
	}

	DWORD Result = LibraryLoad(&Library);
	if (Result != ERROR_SUCCESS)
	{
		swprintf_s(Text, TextCount, L"Epic Games Launcher data %s (error %lu). Steam: %s, %d account(s), %d entries of this app",
			Result == ERROR_PATH_NOT_FOUND ? L"not found" : L"could not be read", Result, Steam, UserCount, Ours);
		return;
	}
	for (int i = 0; i < Library.Count; i++)
	{
		if (Installed[0] != L'\0') wcsncat_s(Installed, _countof(Installed), L", ", _TRUNCATE);
		wcsncat_s(Installed, _countof(Installed), Library.Games[i].Title, _TRUNCATE);
	}
	swprintf_s(Text, TextCount, L"Epic data in %s: %d installed (%s). Steam: %s, %d account(s), %d entries of this app",
		Library.Folder, Library.Count, Installed[0] != L'\0' ? Installed : L"none", Steam, UserCount, Ours);
	LibraryFree(&Library);
}

// ---- a game that was started --------------------------------------------------

typedef enum _RUN_STATE
{
	RUN_WAITING,          // Asked the launcher; no program of the game is running yet.
	RUN_PLAYING,
	RUN_ENDED,
	RUN_NEVER_STARTED
} RUN_STATE;

typedef struct _EPIC_RUN
{
	wchar_t InstallDir[MAX_PATH];
	wchar_t Title[EPIC_TITLE_COUNT];
	ULONGLONG StartedAt;
	ULONGLONG SeenAt;     // When a program of the game was last seen.
	BOOL Seen;
	BOOL Fronted;         // The game's window has had its help to the front.
	HANDLE LiveProcess;   // One verified member of the game folder keeps Steam waiting.
	DWORD LiveId;
	ULONGLONG ScannedAt;
} EPIC_RUN;

static void RunBegin(EPIC_RUN* Run, const EPIC_GAME* Game)
{
	ZeroMemory(Run, sizeof(*Run));
	wcscpy_s(Run->InstallDir, _countof(Run->InstallDir), Game->InstallDir);
	wcscpy_s(Run->Title, _countof(Run->Title), Game->Title);
	Run->StartedAt = GetTickCount64();
}

// The programs running from the game's folder.
static int GameProcesses(EPIC_RUN* Run, DWORD* Ids, int Maximum)
{
	size_t FolderLength = wcslen(Run->InstallDir);
	DWORD Self = GetCurrentProcessId();
	int Count = 0;

	HANDLE Snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (Snapshot == INVALID_HANDLE_VALUE) return(0);
	PROCESSENTRY32W Entry = { sizeof(Entry) };
	if (Process32FirstW(Snapshot, &Entry))
	{
		do
		{
			wchar_t Path[MAX_PATH * 2];
			DWORD Length = _countof(Path);
			if (Entry.th32ProcessID <= 4 || Entry.th32ProcessID == Self) continue;
			HANDLE Process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, Entry.th32ProcessID);
			if (Process == NULL) continue;
			if (QueryFullProcessImageNameW(Process, 0, Path, &Length) && Length > FolderLength &&
				Path[FolderLength] == L'\\' && _wcsnicmp(Path, Run->InstallDir, FolderLength) == 0 && Count < Maximum)
			{
				Ids[Count++] = Entry.th32ProcessID;
				if (Run->LiveProcess == NULL)
				{
					// If wait access is denied, the query-only scan still works.
					Run->LiveProcess = OpenProcess(SYNCHRONIZE, FALSE, Entry.th32ProcessID);
					Run->LiveId = Entry.th32ProcessID;
				}
			}
			CloseHandle(Process);
		} while (Process32NextW(Snapshot, &Entry));
	}
	CloseHandle(Snapshot);
	return(Count);
}

typedef struct _FIND_GAME_WINDOW
{
	const DWORD* Ids;
	int Count;
	HWND Window;
} FIND_GAME_WINDOW;

static BOOL CALLBACK FindGameWindowProc(HWND Window, LPARAM Parameter)
{
	FIND_GAME_WINDOW* Find = (FIND_GAME_WINDOW*)Parameter;
	DWORD ProcessId = 0;
	RECT Rect;

	if (!IsWindowVisible(Window) || GetWindow(Window, GW_OWNER) != NULL || !GetWindowRect(Window, &Rect) ||
		Rect.right - Rect.left < 320 || Rect.bottom - Rect.top < 200)
	{
		return(TRUE);
	}
	GetWindowThreadProcessId(Window, &ProcessId);
	for (int i = 0; i < Find->Count; i++)
	{
		if (Find->Ids[i] == ProcessId)
		{
			Find->Window = Window;
			return(FALSE);
		}
	}
	return(TRUE);
}

// The launcher starts the game from the background, and Windows does not let a program
// started that way take the screen from Steam's Big Picture: the game would sit behind it.
// This program was started by Steam, in front, so it may hand the front on. It does so once,
// and only while Steam (or this program) is still what is in front.
static void BringGameToFront(EPIC_RUN* Run, const DWORD* Ids, int Count)
{
	FIND_GAME_WINDOW Find = { Ids, Count, NULL };
	EnumWindows(FindGameWindowProc, (LPARAM)&Find);
	if (Find.Window == NULL) return;

	HWND Front = GetForegroundWindow();
	DWORD FrontId = 0;
	if (Front != NULL) GetWindowThreadProcessId(Front, &FrontId);
	for (int i = 0; i < Count; i++)
	{
		if (Ids[i] == FrontId)
		{
			Run->Fronted = TRUE;   // It got there by itself.
			return;
		}
	}
	BOOL SteamInFront = FrontId == GetCurrentProcessId();
	HANDLE Process = FrontId != 0 ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, FrontId) : NULL;
	if (Process != NULL)
	{
		wchar_t Path[MAX_PATH];
		DWORD Length = _countof(Path);
		if (QueryFullProcessImageNameW(Process, 0, Path, &Length))
		{
			const wchar_t* Name = wcsrchr(Path, L'\\');
			Name = Name != NULL ? Name + 1 : Path;
			if (_wcsicmp(Name, L"steamwebhelper.exe") == 0 || _wcsicmp(Name, L"steam.exe") == 0) SteamInFront = TRUE;
		}
		CloseHandle(Process);
	}
	if (SteamInFront)
	{
		Run->Fronted = TRUE;
		if (SetForegroundWindow(Find.Window))
		{
			EpicLog(L"Epic games in Steam: brought %s in front of Steam.", Run->Title);
		}
	}
}

static RUN_STATE RunPoll(EPIC_RUN* Run)
{
	DWORD Ids[32];
	ULONGLONG Now = GetTickCount64();
	// While looking for a window, periodically check for a different process
	// taking over the UI. Once in front, only rescan on exit or a failed wait.
	if (Run->LiveProcess != NULL)
	{
		if (WaitForSingleObject(Run->LiveProcess, 0) == WAIT_TIMEOUT &&
			(Run->Fronted || Now - Run->ScannedAt < 3 * RUN_POLL_MS))
		{
			Run->SeenAt = Now;
			if (!Run->Fronted) BringGameToFront(Run, &Run->LiveId, 1);
			return(RUN_PLAYING);
		}
		CloseHandle(Run->LiveProcess);
		Run->LiveProcess = NULL;
	}
	Run->ScannedAt = Now;
	int Count = GameProcesses(Run, Ids, _countof(Ids));

	if (Count > 0)
	{
		Run->Seen = TRUE;
		Run->SeenAt = Now;
		if (!Run->Fronted) BringGameToFront(Run, Ids, Count);
		return(RUN_PLAYING);
	}
	BOOL Test = FakeLinks();
	if (!Run->Seen)
	{
		return(Now - Run->StartedAt > (ULONGLONG)(Test ? 8000 : RUN_START_TIMEOUT_MS) ? RUN_NEVER_STARTED : RUN_WAITING);
	}
	ULONGLONG Grace = Now - Run->StartedAt < RUN_SETTLE_MS ? RUN_HANDOFF_GRACE_MS : RUN_EXIT_GRACE_MS;
	return(Now - Run->SeenAt > (Test ? (ULONGLONG)2000 : Grace) ? RUN_ENDED : RUN_PLAYING);
}

int EpicSteamLaunch(const wchar_t* Key)
{
	EPIC_LIBRARY Library = { 0 };
	EPIC_RUN Run;
	char Wanted[4 * EPIC_ID_COUNT];
	int Found = -1;

	// Whatever the launcher starts may come to the front (see BringGameToFront).
	AllowSetForegroundWindow(ASFW_ANY);
	WideCharToMultiByte(CP_UTF8, 0, Key, -1, Wanted, sizeof(Wanted), NULL, NULL);
	Wanted[sizeof(Wanted) - 1] = '\0';
	for (size_t Length = strlen(Wanted); Length > 0 && (Wanted[Length - 1] == ' ' || Wanted[Length - 1] == '\t'); Length--)
	{
		Wanted[Length - 1] = '\0';
	}
	DWORD Result = LibraryLoad(&Library);
	for (int i = 0; Result == ERROR_SUCCESS && i < Library.Count; i++)
	{
		char This[4 * EPIC_ID_COUNT];
		GameKey(&Library.Games[i], This, sizeof(This));
		if (strcmp(This, Wanted) == 0) Found = i;
	}
	if (Found < 0)
	{
		// Steam still lists a game that has been uninstalled since it started.
		EpicLog(L"Epic games in Steam: %S is not installed (error %lu).", Wanted, Result);
		LibraryFree(&Library);
		return(1);
	}
	RunBegin(&Run, &Library.Games[Found]);
	BOOL Opened = OpenEpicLink(&Library.Games[Found]);
	LibraryFree(&Library);
	if (!Opened)
	{
		EpicLog(L"Epic games in Steam: could not ask the Epic Games Launcher to start %s.", Run.Title);
		return(1);
	}
	EpicLog(L"Epic games in Steam: asked the Epic Games Launcher to start %s.", Run.Title);
	for (;;)
	{
		Sleep(RUN_POLL_MS);
		RUN_STATE State = RunPoll(&Run);
		if (State == RUN_ENDED)
		{
			EpicLog(L"Epic games in Steam: %s has ended.", Run.Title);
			return(0);
		}
		if (State == RUN_NEVER_STARTED)
		{
			EpicLog(L"Epic games in Steam: %s did not start, giving up.", Run.Title);
			return(1);
		}
	}
}

// ---- keeping Steam up to date in the background --------------------------------

static volatile LONG gWatchWanted = 0;
static volatile LONG gWatchStarted = 0;
static HANDLE gWatchKick = NULL;

// The files a pass depends on, as they were when it ran.
typedef struct _WATCH_STAMP
{
	FILETIME Time[1 + STEAM_MAX_USERS];
	DWORD Size[1 + STEAM_MAX_USERS];
} WATCH_STAMP;

static void StampFile(WATCH_STAMP* Stamp, int Slot, const wchar_t* Path)
{
	WIN32_FILE_ATTRIBUTE_DATA Info;
	if (GetFileAttributesExW(Path, GetFileExInfoStandard, &Info))
	{
		Stamp->Time[Slot] = Info.ftLastWriteTime;
		Stamp->Size[Slot] = Info.nFileSizeLow;
	}
}

// Fills in the stamp and opens a change notification on each folder involved.
static DWORD WatchLook(WATCH_STAMP* Stamp, HANDLE* Handles, DWORD Maximum)
{
	static wchar_t Users[STEAM_MAX_USERS][MAX_PATH];   // Only the watch thread comes here.
	wchar_t Epic[MAX_PATH], Path[MAX_PATH];
	DWORD Count = 0;

	ZeroMemory(Stamp, sizeof(*Stamp));
	if (EpicFolder(Epic, _countof(Epic)))
	{
		HANDLE Handle = FindFirstChangeNotificationW(Epic, FALSE,
			FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE);
		if (Handle != INVALID_HANDLE_VALUE && Count < Maximum) Handles[Count++] = Handle;
		if (swprintf_s(Path, _countof(Path), L"%s\\installations.jsonl", Epic) >= 0) StampFile(Stamp, 0, Path);
	}
	int UserCount = SteamUserFolders(Users, STEAM_MAX_USERS);
	for (int i = 0; i < UserCount; i++)
	{
		HANDLE Handle = FindFirstChangeNotificationW(Users[i], FALSE,
			FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE);
		if (Handle != INVALID_HANDLE_VALUE && Count < Maximum) Handles[Count++] = Handle;
		if (swprintf_s(Path, _countof(Path), L"%s\\shortcuts.vdf", Users[i]) >= 0) StampFile(Stamp, 1 + i, Path);
	}
	return(Count);
}

static DWORD WINAPI WatchThread(LPVOID Parameter)
{
	WATCH_STAMP Synced;
	BOOL WasOn = FALSE;
	BOOL Force = TRUE;      // Make a pass whether or not the files have changed.
	BOOL Failed = FALSE;
	DWORD LastError = ERROR_SUCCESS;
	UNREFERENCED_PARAMETER(Parameter);

	for (;;)
	{
		HANDLE Handles[2 + STEAM_MAX_USERS];
		DWORD Count = 0;
		DWORD Timeout = INFINITE;
		EPIC_SYNC_REPORT Report;

		Handles[Count++] = gWatchKick;
		if (gWatchWanted)
		{
			// The notifications are opened before the files are looked at, so a change
			// that comes in between is not missed.
			WATCH_STAMP Now;
			Count += WatchLook(&Now, Handles + Count, _countof(Handles) - Count);
			if (Force || !WasOn || memcmp(&Now, &Synced, sizeof(Now)) != 0)
			{
				DWORD Result = EpicSteamSync(TRUE, &Report);
				if (Result != LastError || Report.Changed)
				{
					EpicSteamLogReport(Result, &Report, TRUE, !WasOn || Result != LastError);
				}
				LastError = Result;
				Failed = Result != ERROR_SUCCESS;
				// This pass may have written Steam's file itself: note how things are now.
				HANDLE Unused[1 + STEAM_MAX_USERS];
				DWORD UnusedCount = WatchLook(&Synced, Unused, _countof(Unused));
				for (DWORD i = 0; i < UnusedCount; i++) FindCloseChangeNotification(Unused[i]);
			}
			WasOn = TRUE;
			// Not there (yet), or it failed: try again later without being told. Until
			// then only a change to one of the files themselves leads to another pass;
			// Steam writes other files in its folder all the time.
			if (Failed || Count == 1) Timeout = 10 * 60 * 1000;
		}
		else if (WasOn)
		{
			DWORD Result = EpicSteamSync(FALSE, &Report);
			EpicSteamLogReport(Result, &Report, FALSE, TRUE);
			WasOn = FALSE;
			Failed = FALSE;
		}

		DWORD Wait = WaitForMultipleObjects(Count, Handles, FALSE, Timeout);
		for (DWORD i = 1; i < Count; i++)
		{
			FindCloseChangeNotification(Handles[i]);
		}
		Force = Wait == WAIT_OBJECT_0 || Wait == WAIT_TIMEOUT;
		if (Wait == WAIT_FAILED)
		{
			Sleep(5000);
		}
		else if (!Force)
		{
			Sleep(2500);   // A file changed: let whoever is writing it finish.
		}
	}
}

void EpicSteamWatchEnable(BOOL Enabled)
{
	LONG Was = InterlockedExchange(&gWatchWanted, Enabled ? 1 : 0);
	if (!Enabled && !Was && !gWatchStarted)
	{
		return;   // Off and never on: leave Steam's files alone.
	}
	if (InterlockedCompareExchange(&gWatchStarted, 1, 0) == 0)
	{
		gWatchKick = CreateEventW(NULL, FALSE, FALSE, NULL);
		HANDLE Thread = gWatchKick != NULL ? CreateThread(NULL, 0, WatchThread, NULL, 0, NULL) : NULL;
		if (Thread == NULL)
		{
			InterlockedExchange(&gWatchStarted, 0);
			return;
		}
		CloseHandle(Thread);
	}
	if (gWatchKick != NULL) SetEvent(gWatchKick);
}
