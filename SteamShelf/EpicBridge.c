#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdarg.h>
#include "EpicSteam.h"

void EpicLog(const wchar_t* Format, ...)
{
    wchar_t folder[MAX_PATH], file[MAX_PATH], line[2048];
    DWORD n = GetEnvironmentVariableW(L"COUCHSWITCH_DATA_DIR", folder, MAX_PATH);
    if (n >= MAX_PATH) return;
    if (!n)
    {
        if (FAILED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, folder))) return;
        if (wcslen(folder) + 12 >= MAX_PATH) return;
        wcscat_s(folder, MAX_PATH, L"\\SteamShelf");
        CreateDirectoryW(folder, NULL);
    }
    if (wcslen(folder) + 20 >= MAX_PATH) return;
    swprintf_s(file, MAX_PATH, L"%s\\%s.log", folder, n ? L"CouchSwitch" : L"EpicBridge");
    va_list args;
    va_start(args, Format);
    _vsnwprintf_s(line, _countof(line), _TRUNCATE, Format, args);
    va_end(args);
    FILE* stream;
    if (!_wfopen_s(&stream, file, L"a, ccs=UTF-8"))
    {
        fwprintf(stream, L"%s\n", line);
        fclose(stream);
    }
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, PWSTR args, int show)
{
    (void)instance; (void)previous; (void)args; (void)show;
    int count = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!argv || count < 2) return 2;
    if (count == 3 && !wcscmp(argv[1], L"--epic-launch"))
        return EpicSteamLaunch(argv[2]);
    if (!wcscmp(argv[1], L"--epic-check"))
    {
        wchar_t state[1200];
        EpicSteamDescribe(state, _countof(state));
        EpicLog(L"Epic check: %s.", state);
        return 0;
    }
    if (!wcscmp(argv[1], L"--epic-watch"))
    {
        HANDLE parent = NULL;
        if (count == 3)
        {
            parent = OpenProcess(SYNCHRONIZE, FALSE, wcstoul(argv[2], NULL, 10));
            if (!parent) return 1;
        }
        EpicSteamWatchEnable(TRUE);
        if (!parent) Sleep(INFINITE);
        else WaitForSingleObject(parent, INFINITE);
        return 0;
    }
    BOOL sync = !wcscmp(argv[1], L"--epic-sync");
    if (!sync && wcscmp(argv[1], L"--epic-remove")) return 2;
    EPIC_SYNC_REPORT report;
    DWORD result = EpicSteamSync(sync, &report);
    EpicSteamLogReport(result, &report, sync, TRUE);
    return result == ERROR_SUCCESS ? 0 : 1;
}
