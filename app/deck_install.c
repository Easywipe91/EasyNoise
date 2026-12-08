/*
EasyNoise - AI noise suppression for microphones
Copyright (C) 2026 Easywipe91

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

#include "deck_install.h"

#include <shellapi.h>
#include <tlhelp32.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "deck_files.h"
#include "log.h"
#include "version.h"

#define PLUGIN_FOLDER L"com.easywipe91.easynoise.sdPlugin"
#define DECK_VERSION EN_VERSION_WSTRING L".0"

static void set_error(WCHAR *error, size_t chars, const WCHAR *fmt, ...)
{
	if (!error || !chars)
		return;
	va_list ap;
	va_start(ap, fmt);
	vswprintf_s(error, chars, fmt, ap);
	va_end(ap);
}

static BOOL appdata_path(WCHAR *path, size_t chars, const WCHAR *rest)
{
	WCHAR dir[MAX_PATH];
	DWORD n = GetEnvironmentVariableW(L"APPDATA", dir, MAX_PATH);
	if (n == 0 || n >= MAX_PATH)
		return FALSE;
	return swprintf_s(path, chars, L"%ls\\Elgato\\StreamDeck%ls", dir, rest) > 0;
}

static BOOL dir_exists(const WCHAR *path)
{
	DWORD a = GetFileAttributesW(path);
	return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

BOOL en_deck_streamdeck_present(void)
{
	WCHAR path[MAX_PATH];
	return appdata_path(path, MAX_PATH, L"") && dir_exists(path);
}

BOOL en_deck_installed_version(WCHAR *version, size_t chars)
{
	WCHAR path[MAX_PATH];
	if (!appdata_path(path, MAX_PATH, L"\\Plugins\\" PLUGIN_FOLDER L"\\manifest.json"))
		return FALSE;
	HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	if (f == INVALID_HANDLE_VALUE)
		return FALSE;
	char buf[8192];
	DWORD got = 0;
	BOOL ok = ReadFile(f, buf, sizeof(buf) - 1, &got, NULL);
	CloseHandle(f);
	if (!ok)
		return FALSE;
	buf[got] = 0;
	const char *v = strstr(buf, "\"Version\"");
	if (!v)
		return FALSE;
	v = strchr(v + 9, '"');
	if (!v)
		return FALSE;
	v++;
	const char *end = strchr(v, '"');
	if (!end || end - v > 30)
		return FALSE;
	char ascii[32];
	memcpy(ascii, v, (size_t)(end - v));
	ascii[end - v] = 0;
	if (version && chars)
		swprintf_s(version, chars, L"%hs", ascii);
	return TRUE;
}

/* Ends all processes with this exe name; returns the full path of the
 * first one (to start it again) if wanted. */
static int kill_processes(const WCHAR *exe_name, WCHAR *first_path, size_t chars)
{
	int killed = 0;
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snap == INVALID_HANDLE_VALUE)
		return 0;
	PROCESSENTRY32W pe;
	pe.dwSize = sizeof(pe);
	for (BOOL more = Process32FirstW(snap, &pe); more; more = Process32NextW(snap, &pe)) {
		if (_wcsicmp(pe.szExeFile, exe_name) != 0)
			continue;
		HANDLE p = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE,
				       pe.th32ProcessID);
		if (!p)
			continue;
		if (first_path && chars && killed == 0) {
			DWORD n = (DWORD)chars;
			if (!QueryFullProcessImageNameW(p, 0, first_path, &n))
				first_path[0] = 0;
		}
		if (TerminateProcess(p, 0)) {
			WaitForSingleObject(p, 5000);
			killed++;
		}
		CloseHandle(p);
	}
	CloseHandle(snap);
	return killed;
}

static BOOL write_resource(int id, const WCHAR *path)
{
	HRSRC r = FindResourceW(NULL, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
	if (!r)
		return FALSE;
	HGLOBAL g = LoadResource(NULL, r);
	const void *data = g ? LockResource(g) : NULL;
	DWORD size = SizeofResource(NULL, r);
	if (!data || !size)
		return FALSE;

	/* Write next to it, then swap, so a broken write leaves no half file. */
	WCHAR tmp[MAX_PATH + 8];
	swprintf_s(tmp, MAX_PATH + 8, L"%ls.new", path);
	HANDLE f = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (f == INVALID_HANDLE_VALUE)
		return FALSE;
	DWORD written = 0;
	BOOL ok = WriteFile(f, data, size, &written, NULL) && written == size;
	CloseHandle(f);
	if (!ok || !MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		DeleteFileW(tmp);
		return FALSE;
	}
	return TRUE;
}

enum en_deck_result en_deck_install(BOOL force, WCHAR *error, size_t error_chars)
{
	if (error && error_chars)
		error[0] = 0;
	if (!en_deck_streamdeck_present())
		return EN_DECK_NO_STREAMDECK;

	WCHAR installed[32] = L"";
	if (!force && en_deck_installed_version(installed, 32) && wcscmp(installed, DECK_VERSION) == 0)
		return EN_DECK_UP_TO_DATE;

	WCHAR dir[MAX_PATH], images[MAX_PATH];
	if (!appdata_path(dir, MAX_PATH, L"\\Plugins\\" PLUGIN_FOLDER)) {
		set_error(error, error_chars, L"APPDATA nicht gefunden");
		return EN_DECK_FAILED;
	}
	WCHAR plugins[MAX_PATH];
	appdata_path(plugins, MAX_PATH, L"\\Plugins");
	CreateDirectoryW(plugins, NULL);
	CreateDirectoryW(dir, NULL);
	swprintf_s(images, MAX_PATH, L"%ls\\images", dir);
	CreateDirectoryW(images, NULL);
	if (!dir_exists(images)) {
		set_error(error, error_chars, L"Ordner %ls konnte nicht angelegt werden", dir);
		return EN_DECK_FAILED;
	}

	/* Stream Deck keeps the plugin running and reads it only at start. */
	WCHAR streamdeck_exe[MAX_PATH] = L"";
	const BOOL was_running = kill_processes(L"StreamDeck.exe", streamdeck_exe, MAX_PATH) > 0;
	kill_processes(L"EasyNoiseDeck.exe", NULL, 0);
	if (was_running)
		Sleep(500);

	BOOL ok = TRUE;
	/* The manifest comes first in the table; write it last, so Stream Deck
	 * never sees a new manifest with old files. */
	const size_t count = sizeof(en_deck_files) / sizeof(en_deck_files[0]);
	for (size_t k = 0; k < count && ok; k++) {
		const size_t i = (k + 1) % count;
		if (wcsncmp(en_deck_files[i].name, L"app\\", 4) == 0)
			continue; /* the app's own pictures */
		WCHAR path[MAX_PATH];
		swprintf_s(path, MAX_PATH, L"%ls\\%ls", dir, en_deck_files[i].name);
		BOOL written = FALSE;
		for (int attempt = 0; attempt < 10 && !written; attempt++) {
			written = write_resource(en_deck_files[i].id, path);
			if (!written)
				Sleep(300); /* the old plugin exe may still be closing */
		}
		if (!written) {
			set_error(error, error_chars, L"%ls konnte nicht geschrieben werden (Fehler %lu)", en_deck_files[i].name,
				  GetLastError());
			ok = FALSE;
		}
	}

	if (was_running) {
		if (!streamdeck_exe[0]) {
			WCHAR pf[MAX_PATH];
			if (GetEnvironmentVariableW(L"ProgramW6432", pf, MAX_PATH) ||
			    GetEnvironmentVariableW(L"ProgramFiles", pf, MAX_PATH))
				swprintf_s(streamdeck_exe, MAX_PATH, L"%ls\\Elgato\\StreamDeck\\StreamDeck.exe", pf);
		}
		/* --runinbk: start in the background, like Stream Deck's own autostart. */
		if (streamdeck_exe[0])
			ShellExecuteW(NULL, L"open", streamdeck_exe, L"--runinbk", NULL, SW_SHOWMINNOACTIVE);
	}

	en_log(L"Stream Deck plugin %ls -> %ls: %ls", installed[0] ? installed : L"(none)", DECK_VERSION,
	       ok ? L"installed" : (error ? error : L"failed"));
	return ok ? EN_DECK_INSTALLED : EN_DECK_FAILED;
}
