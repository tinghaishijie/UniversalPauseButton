#pragma once
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif
void SteamWarningOpen(HWND owner);
BOOL SteamWarningDialogMessage(MSG* msg);
void SteamWarningFinished(void);
#ifdef __cplusplus
}
#endif
