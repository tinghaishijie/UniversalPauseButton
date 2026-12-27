// Build with MSVC /EHsc and link Settings.res, user32.lib and advapi32.lib.
// Reads the installed Steam UI. All patch/restore operations target a fresh scratch folder.
#include "../SteamWarning.cpp"
#include <cassert>
#include <cstdio>
#include <fstream>

static void writeFixture(const wstring& path, const string& bytes)
{
	std::ofstream stream(path.c_str(), std::ios::binary);
	stream << bytes;
	assert(stream.good());
}

static bool idle() { return false; }
static bool busy() { return true; }

int wmain()
{
	try {
		wchar_t steam[MAX_PATH], temp[MAX_PATH];
		DWORD count = sizeof(steam);
		assert(RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath",
			RRF_RT_REG_SZ, nullptr, steam, &count) == ERROR_SUCCESS);
		const wstring real = wstring(steam) + L"\\steamui\\";
		string data;
		wstring source = locate(real, readFile(real + L"library.js"), data);
		assert(inspect(data, false) == Original);
		const string initial = data;
		assert(GetTempPathW(MAX_PATH, temp));
		const wstring dir = wstring(temp) + L"GuideTest-" + std::to_wstring(GetCurrentProcessId()) + L"\\";
		assert(CreateDirectoryW(dir.c_str(), nullptr));
		const wstring file = dir + L"chunk~renamed.js";
		const wstring entry = dir + L"library.js", version = dir + L"changelist.txt";
		writeFixture(entry, "import './chunk~renamed.js?contenthash=new';");
		writeFixture(version, "100");
		writeFixture(file, data);
		assert(update(dir, Check, busy).state == (Original | Running));
		try { update(dir, Mute, busy); assert(false); } catch (const wchar_t* err) { assert(err == active); }
		assert(readFile(file) == data);
		assert(update(dir, Mute, idle).state == Muted);
		string muted = readFile(file);
		assert(muted.size() == data.size() && muted != data);
		assert(update(dir, Mute, idle).state == Muted && readFile(file) == muted);
		const wstring backup = file + L".100.guide-warning.bak";
		assert(readFile(backup) == data);
		writeFixture(backup, data + " ");
		try { update(dir, Restore, idle); assert(false); } catch (const wchar_t* err) { assert(err == mismatch); }
		assert(readFile(file) == muted);
		writeFixture(backup, data);
		assert(update(dir, Restore, idle).state == Original && readFile(file) == data);
		assert(update(dir, Restore, idle).state == Original);
		writeFixture(version, "101\r\n");
		auto index = data.find("26:{proto:");
		assert(index != string::npos);
		data.replace(index + 10, data.find(',', index) - index - 10, "newID");
		writeFixture(file, data);
		assert(update(dir, Mute, idle).state == Muted);
		assert(update(dir, Restore, idle).state == Original && readFile(file) == data);
		writeFixture(file, data + marker);
		try { update(dir, Mute, idle); assert(false); } catch (const wchar_t* err) { assert(err == unsupported); }
		assert(readFile(file) == data + marker);
		data.replace(index, 2, "27");
		writeFixture(file, data);
		try { update(dir, Mute, idle); assert(false); } catch (const wchar_t* err) { assert(err == unsupported); }
		assert(readFile(file) == data);
		for (const auto& f : {file, backup, file + L".101.guide-warning.bak", entry, version})
			assert(DeleteFileW(f.c_str()));
		assert(RemoveDirectoryW(dir.c_str()));
		puts("PASS: versioned mute, restore, duplicate, mismatched backup, unknown version, Steam running.");
		// Create the actual resource offscreen and wait for the read-only status worker.
		mainWindow = CreateWindowW(L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
		assert(mainWindow);
		HWND dlg = CreateDialogW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_STEAM_WARNING), nullptr, onDialog);
		assert(dlg);
		MSG msg;
		for (int n = 0; n < 500 && working; n++) {
			if (PeekMessageW(&msg, mainWindow, WM_APP_STEAM_WARNING, WM_APP_STEAM_WARNING, PM_REMOVE))
				SteamWarningFinished();
			else Sleep(10);
		}
		assert(!working && last.state == (Original | (steamRunning() ? Running : 0)));
		assert(!GetDlgItem(dlg, 281)); // No automatic maintenance checkbox.
		assert(IsWindowEnabled(GetDlgItem(dlg, IDC_WARNING_CHECK)));
		assert(!IsWindowEnabled(GetDlgItem(dlg, IDC_WARNING_RESTORE)));
		assert(!!IsWindowEnabled(GetDlgItem(dlg, IDC_WARNING_MUTE)) == !steamRunning());
		SendMessageW(dlg, WM_COMMAND, IDC_WARNING_CHECK, 0);
		assert(working);
		for (int n = 0; n < 500 && working; n++) {
			if (PeekMessageW(&msg, mainWindow, WM_APP_STEAM_WARNING, WM_APP_STEAM_WARNING, PM_REMOVE))
				SteamWarningFinished();
			else Sleep(10);
		}
		assert(!working && (last.state & Original));
		assert(readFile(source) == initial);
		DestroyWindow(dlg);
		DestroyWindow(mainWindow);
		puts("PASS: hidden dialog, asynchronous status and button states.");
	} catch (const wchar_t* error) {
		fwprintf(stderr, L"%s\n", error);
		return 1;
	}
}
