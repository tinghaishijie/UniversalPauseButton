#pragma once
#include "Tv.h"

#define GAME_FIT_TIMER 0x5716
void GameFitSchedule(HWND Receiver, UINT Delay);
// Zero is the default (game's native settings, no window edits).
enum { ASPECT_DEFAULT, ASPECT_LEGACY_WIDE, ASPECT_OFF, ASPECT_NATIVE };
enum { GAME_NONE, GAME_DETECTED, GAME_CANDIDATE, GAME_MARKED };
enum { GAME_MARK = ASPECT_NATIVE + 1, GAME_UNMARK };
typedef struct {
	DWORD Pid, Mode, Sequence, Result, Kind;
	wchar_t Name[MAX_PATH];
} ASPECT_REPORT;
BOOL GameFitTick(HWND Receiver, const TV_CONFIG* Tv, HWND Candidate);
void GameFitSelect(HWND Receiver, HWND Candidate, DWORD Mode);
void GameFitReport(ASPECT_REPORT* Report);
void GameFitEnd(void);
