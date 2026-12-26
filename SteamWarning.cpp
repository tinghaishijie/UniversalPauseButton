// Keep Windows in charge of Guide. Change only Steam's Controller Guide notification.
#include "SteamWarning.h"
#include "Settings.h"
#include <tlhelp32.h>
#include <algorithm>
#include <set>
#include <string>

namespace {
using std::string;
using std::wstring;
enum Action { Check, Mute, Restore };
enum State { Unknown, Original, Muted, Running = 4 };
struct Result { int state; const wchar_t* text; };
const wchar_t unsupported[] = L"Unrecognized Steam UI. No changes made.";
const wchar_t mismatch[] = L"Backup missing or mismatched. No changes made.";
const wchar_t active[] = L"Exit Steam from its menu, then refresh. No changes made.";
const char marker[] = ".TestReadControllerGuide()";

struct File {
	HANDLE h;
	explicit File(HANDLE handle) : h(handle) {}
	~File() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
	File(const File&) = delete;
	File& operator=(const File&) = delete;
};

bool steamRunning()
{
	File list(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
	PROCESSENTRY32W proc = {};
	proc.dwSize = sizeof(proc);
	if (!Process32FirstW(list.h, &proc)) return true;
	do {
		if (!_wcsicmp(proc.szExeFile, L"steam.exe") || !_wcsicmp(proc.szExeFile, L"steamwebhelper.exe"))
			return true;
	} while (Process32NextW(list.h, &proc));
	return GetLastError() != ERROR_NO_MORE_FILES;
}

string readFile(const wstring& path)
{
	File file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
		FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
	LARGE_INTEGER size;
	if (!GetFileSizeEx(file.h, &size) || size.QuadPart <= 0 || size.QuadPart > 64 * 1024 * 1024)
		throw L"Cannot read the Steam UI files. Check installation or try again after the update.";
	DWORD count = static_cast<DWORD>(size.QuadPart);
	string data(count, '\0');
	DWORD got = 0;
	if (!ReadFile(file.h, &data[0], count, &got, nullptr) || got != count)
		throw L"Could not read the complete Steam UI file.";
	return data;
}

// Use the active dependency list. Leftover chunks from an older build must be ignored.
wstring locate(const wstring& dir, const string& entry, string& data)
{
	std::set<string> names;
	const char allowed[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-";
	for (size_t pos = 0; (pos = entry.find("chunk~", pos)) != string::npos; pos += 6) {
		size_t end = entry.find_first_not_of(allowed, pos + 6);
		if (end != string::npos && end - pos <= 86 && entry.compare(end, 3, ".js") == 0)
			names.insert(entry.substr(pos, end + 3 - pos));
	}
	wstring target;
	for (const auto& name : names) {
		wstring path = dir + wstring(name.begin(), name.end());
		string chunk = readFile(path);
		if (chunk.find(marker) == string::npos) continue;
		if (!target.empty()) throw unsupported;
		target = path;
		data.swap(chunk);
	}
	if (target.empty()) throw unsupported;
	return target;
}

// Compare the entire definition. Only minifier-generated identifiers can vary.
// Keep the exact byte length and backup convention used by steam-guide-warning.ps1.
State inspect(string& data, bool patch)
{
	const size_t call = data.find(marker);
	if (call == string::npos || data.find(marker, call + 1) != string::npos) throw unsupported;
	size_t pos = data.rfind("26:{proto:", call);
	if (pos == string::npos || call - pos > 640 || (pos && data[pos-1] != ',' && data[pos-1] != '{'))
		throw unsupported;
	auto literal = [&](const string& part) {
		if (data.compare(pos, part.size(), part)) throw unsupported;
		pos += part.size();
	};
	auto variable = [&]() {
		size_t start = pos;
		while (pos < data.size()) {
			char c = data[pos];
			if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$' ||
				(pos != start && c >= '0' && c <= '9')) ++pos;
			else break;
		}
		if (pos == start || pos - start > 64) throw unsupported;
	};
	literal("26:{proto:"); variable();
	literal(",fnTray:"); variable();
	literal(",bCritical:!0,");
	const size_t first = pos;
	const string muted = "showToast:!1,playSound:!1";
	bool quiet = !data.compare(pos, muted.size(), muted);
	if (quiet) {
		literal(muted);
		size_t start = pos;
		while (pos < data.size() && data[pos] == ' ') ++pos;
		if (pos - start < 5 || pos - start > 68) throw unsupported;
	} else {
		literal("showToast:!0,sound:"); variable(); literal(".ToastMisc");
	}
	const size_t length = pos - first;
	literal(",eFeature:0,toastDurationMS:"); variable();
	literal(",strTest:`Controller Guide`,fnTest:()=>"); variable();
	literal("()");
	if (pos != call) throw unsupported;
	literal(".TestReadControllerGuide()}");
	if (patch && !quiet) data.replace(first, length, muted + string(length - muted.size(), ' '));
	return quiet ? Muted : Original;
}

void replaceFile(const wstring& path, const string& before, const string& after,
	const wstring& dir, const string& entry, const string& version, bool (*busy)())
{
	wstring temp = path + L"." + std::to_wstring(GetCurrentProcessId()) + L".guide.tmp";
	{
		File out(CreateFileW(temp.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
		if (out.h == INVALID_HANDLE_VALUE) throw L"Cannot create a temporary file in Steam's UI folder.";
		DWORD written = 0;
		if (!WriteFile(out.h, after.data(), static_cast<DWORD>(after.size()), &written, nullptr) ||
			written != after.size() || !FlushFileBuffers(out.h)) {
			FILE_DISPOSITION_INFO remove = { TRUE };
			SetFileInformationByHandle(out.h, FileDispositionInfo, &remove, sizeof(remove));
			throw L"Cannot save the temporary file. No changes made.";
		}
	}
	try {
		if (readFile(temp) != after || readFile(path) != before ||
			readFile(dir + L"library.js") != entry || readFile(dir + L"changelist.txt") != version)
			throw L"Steam files changed during the check. Try again after the update.";
		if (busy()) throw active;
		if (!ReplaceFileW(path.c_str(), temp.c_str(), nullptr, 0, nullptr, nullptr))
			throw L"Cannot replace the Steam UI file. Check folder permissions and try again.";
	} catch (...) {
		DeleteFileW(temp.c_str());
		throw;
	}
}

Result update(const wstring& dir, Action action, bool (*busy)())
{
	if (action != Check && busy()) throw active;
	string entry = readFile(dir + L"library.js");
	string version = readFile(dir + L"changelist.txt");
	string build = version.substr(0, version.find_first_of("\r\n"));
	if (build.empty() || build.size() > 15 || build.find_first_not_of("0123456789") != string::npos ||
		version.find_first_not_of("\r\n", build.size()) != string::npos) throw unsupported;
	string data;
	wstring path = locate(dir, entry, data);
	wstring backup = path + L"." + wstring(build.begin(), build.end()) + L".guide-warning.bak";
	State state = inspect(data, false);
	if (action == Check || (action == Mute && state == Muted) || (action == Restore && state == Original)) {
		const bool running = busy();
		return {state | (running ? Running : 0), state == Muted ?
			(running ? L"Muted. To restore, exit Steam and click Refresh." : L"Muted. The warning and sound are hidden.") :
			(running ? L"Warning enabled. To mute it, exit Steam and click Refresh." :
			L"Warning enabled. Steam is closed. Click Mute warning to hide it.")};
	}
	string next;
	if (action == Mute) {
		next = data;
		inspect(next, true);
		if (busy()) throw active;
		if (!CopyFileW(path.c_str(), backup.c_str(), TRUE) && GetLastError() != ERROR_FILE_EXISTS)
			throw L"Could not save a Steam UI backup. No changes made.";
		if (readFile(backup) != data) throw mismatch;
	} else {
		if (GetFileAttributesW(backup.c_str()) == INVALID_FILE_ATTRIBUTES)
			backup = path + L".guide-warning.bak";
		if (GetFileAttributesW(backup.c_str()) == INVALID_FILE_ATTRIBUTES) throw mismatch;
		next = readFile(backup);
		string expected = next;
		if (inspect(expected, true) != Original || expected != data) throw mismatch;
	}
	replaceFile(path, data, next, dir, entry, version, busy);
	return action == Mute ? Result{Muted, L"Muted. Backup saved. You can start Steam now."} :
		Result{Original, L"Original warning restored. You can start Steam now."};
}

HWND mainWindow;
HWND dialog;
bool working;
Result last = {Unknown, L"Checking..."};
Result completed;
volatile LONG ready;

void display()
{
	if (!dialog) return;
	EnableWindow(GetDlgItem(dialog, IDC_WARNING_MUTE), !working && last.state == Original);
	EnableWindow(GetDlgItem(dialog, IDC_WARNING_RESTORE), !working && last.state == Muted);
	EnableWindow(GetDlgItem(dialog, IDC_WARNING_CHECK), !working);
	const wchar_t* status = working ? L"Checking Steam..." : last.text;
	SetDlgItemTextW(dialog, IDC_WARNING_STATUS, status);
}

DWORD WINAPI run(void* context)
{
	Action action = static_cast<Action>(reinterpret_cast<ULONG_PTR>(context));
	Result result = {};
	try {
		wchar_t root[MAX_PATH] = {};
		DWORD bytes = sizeof(root);
		if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ,
			nullptr, root, &bytes) != ERROR_SUCCESS || !root[0])
			throw L"Steam installation not found for this Windows account.";
		result = update(wstring(root) + L"\\steamui\\", action, steamRunning);
	} catch (const wchar_t* message) {
		result = {message == active ? Running : Unknown, message};
	} catch (...) {
		result = {Unknown, L"Steam UI check failed. Refresh to try again."};
	}
	completed = result;
	InterlockedExchange(&ready, 1);
	PostMessageW(mainWindow, WM_APP_STEAM_WARNING, 0, 0);
	return 0;
}

void start(Action action)
{
	if (working) return;
	working = true;
	if (!QueueUserWorkItem(run, reinterpret_cast<void*>(static_cast<ULONG_PTR>(action)), WT_EXECUTEDEFAULT)) {
		working = false;
		last = {Unknown, L"Could not start the Steam check."};
	}
	display();
}

INT_PTR CALLBACK onDialog(HWND window, UINT msg, WPARAM wp, LPARAM)
{
	switch (msg) {
	case WM_INITDIALOG:
		dialog = window;
		display();
		start(Check);
		return TRUE;
	case WM_COMMAND:
		switch (LOWORD(wp)) {
		case IDC_WARNING_CHECK: start(Check); return TRUE;
		case IDC_WARNING_MUTE: start(Mute); return TRUE;
		case IDC_WARNING_RESTORE: start(Restore); return TRUE;
		case IDCANCEL: DestroyWindow(window); return TRUE;
		}
		break;
	case WM_CLOSE: DestroyWindow(window); return TRUE;
	case WM_DESTROY: dialog = nullptr; return TRUE;
	}
	return FALSE;
}
} // namespace

void SteamWarningOpen(HWND owner)
{
	mainWindow = owner;
	if (!dialog && !CreateDialogW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_STEAM_WARNING),
		nullptr, onDialog)) {
		MessageBoxW(mainWindow, L"Could not open Steam warning settings.", L"CouchSwitch", MB_ICONERROR);
		return;
	}
	ShowWindow(dialog, SW_SHOWNORMAL);
	SetForegroundWindow(dialog);
}

BOOL SteamWarningDialogMessage(MSG* msg)
{
	return dialog && IsDialogMessageW(dialog, msg);
}

void SteamWarningFinished(void)
{
	if (!InterlockedExchange(&ready, 0)) return;
	working = false;
	last = completed;
	display();
}
