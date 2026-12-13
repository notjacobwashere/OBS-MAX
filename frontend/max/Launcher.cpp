// SPDX-License-Identifier: GPL-2.0-or-later
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string>

static int reportError(const wchar_t *message)
{
	MessageBoxW(nullptr, message, L"OBS MAX", MB_OK | MB_ICONERROR);
	return 1;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR arguments, int)
{
	std::wstring path(32768, L'\0');
	const auto length = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
	if (!length || length >= path.size())
		return reportError(L"Move the OBS MAX folder to a shorter path and try again.");
	path.resize(length);
	const auto folder = path.substr(0, path.find_last_of(L"\\/")) + L"\\bin\\64bit";
	const auto exe = folder + L"\\obs-max.exe";
	if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES)
		return reportError(L"Extract the entire OBS MAX folder, then open OBS MAX.exe beside bin, core and data.");
	std::wstring command = L"\"" + exe + L"\"";
	if (arguments && *arguments)
		command += std::wstring(L" ") + arguments;
	STARTUPINFOW startup{};
	startup.cb = sizeof(startup);
	PROCESS_INFORMATION app{};
	if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, folder.c_str(), &startup, &app))
		return reportError(L"Windows could not open OBS MAX. Check that all files were extracted to a writable folder.");
	CloseHandle(app.hThread);
	CloseHandle(app.hProcess);
	return 0;
}
