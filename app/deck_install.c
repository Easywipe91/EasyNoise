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

#include <tlhelp32.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "deck_files.h"
#include "deck_hash.h"
#include "log.h"
#include "update_win.h"
#include "version.h"

#define PLUGIN_FOLDER L"com.easywipe91.easynoise.sdPlugin"
#define DECK_EXE L"EasyNoiseDeck.exe"

static BOOL g_restart_hint;

BOOL en_deck_restart_hint(void)
{
	return g_restart_hint;
}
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

/* TRUE if a process with this exe name runs (only looks, touches nothing). */
static BOOL process_running(const WCHAR *exe_name)
{
	BOOL found = FALSE;
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snap == INVALID_HANDLE_VALUE)
		return FALSE;
	PROCESSENTRY32W pe;
	pe.dwSize = sizeof(pe);
	for (BOOL more = Process32FirstW(snap, &pe); more && !found; more = Process32NextW(snap, &pe))
		found = _wcsicmp(pe.szExeFile, exe_name) == 0;
	CloseHandle(snap);
	return found;
}

static BOOL file_has_hash(const WCHAR *path, const WCHAR *sha256)
{
	WCHAR actual[65];
	return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES && en_sha256_of_file(path, actual, 65) &&
	       _wcsicmp(actual, sha256) == 0;
}

/* Finds EasyNoiseDeck.exe of exactly this version: next to EasyNoise.exe
 * (installer), or downloaded before; else it is downloaded from this
 * version's GitHub release and checked against the checksum built into
 * EasyNoise.exe. */
static BOOL find_deck_exe(WCHAR *path, size_t chars, WCHAR *error, size_t error_chars)
{
	WCHAR exe[MAX_PATH];
	DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
	if (n > 0 && n < MAX_PATH) {
		WCHAR *slash = wcsrchr(exe, L'\\');
		if (slash) {
			*slash = 0;
			swprintf_s(path, chars, L"%ls\\" DECK_EXE, exe);
			if (file_has_hash(path, EN_DECK_EXE_SHA256))
				return TRUE;
		}
	}
	swprintf_s(path, chars, L"%ls\\" DECK_EXE, en_data_dir());
	if (file_has_hash(path, EN_DECK_EXE_SHA256))
		return TRUE;

	WCHAR url[256];
	swprintf_s(url, 256, L"https://github.com/Easywipe91/EasyNoise/releases/download/v%ls/" DECK_EXE, EN_VERSION_WSTRING);
	WCHAR why[200] = L"";
	if (en_download_verified(url, path, EN_DECK_EXE_SHA256, why, 200)) {
		en_log(L"Stream Deck plugin exe downloaded: %ls", url);
		return TRUE;
	}
	set_error(error, error_chars, L"%ls fehlt (%ls)", DECK_EXE, why);
	return FALSE;
}

/* Puts the plugin exe in place without closing anything: a running exe can
 * be renamed, so the old one moves aside and the new one is copied in. The
 * running plugin notices that and ends itself; Stream Deck starts the new
 * one. */
static BOOL place_deck_exe(const WCHAR *source, const WCHAR *target)
{
	if (file_has_hash(target, EN_DECK_EXE_SHA256))
		return TRUE;
	WCHAR old[MAX_PATH + 8];
	swprintf_s(old, MAX_PATH + 8, L"%ls.old", target);
	DeleteFileW(old); /* fails while an even older one still runs; fine */
	const BOOL had = GetFileAttributesW(target) != INVALID_FILE_ATTRIBUTES;
	if (had && !MoveFileExW(target, old, MOVEFILE_REPLACE_EXISTING))
		return FALSE;
	if (!CopyFileW(source, target, FALSE)) {
		const DWORD code = GetLastError();
		if (had)
			MoveFileExW(old, target, 0);
		SetLastError(code);
		return FALSE;
	}
	/* New time stamp: that is what the running plugin watches. */
	HANDLE f = CreateFileW(target, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
	if (f != INVALID_HANDLE_VALUE) {
		FILETIME now;
		GetSystemTimeAsFileTime(&now);
		SetFileTime(f, NULL, NULL, &now);
		CloseHandle(f);
	}
	return TRUE;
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
	g_restart_hint = FALSE;
	if (!en_deck_streamdeck_present())
		return EN_DECK_NO_STREAMDECK;

	WCHAR dir[MAX_PATH], images[MAX_PATH], target_exe[MAX_PATH];
	if (!appdata_path(dir, MAX_PATH, L"\\Plugins\\" PLUGIN_FOLDER)) {
		set_error(error, error_chars, L"APPDATA nicht gefunden");
		return EN_DECK_FAILED;
	}
	swprintf_s(target_exe, MAX_PATH, L"%ls\\" DECK_EXE, dir);

	WCHAR installed[32] = L"";
	const BOOL same_version = en_deck_installed_version(installed, 32) && wcscmp(installed, DECK_VERSION) == 0;
	if (!force && same_version && file_has_hash(target_exe, EN_DECK_EXE_SHA256))
		return EN_DECK_UP_TO_DATE;

	WCHAR source_exe[MAX_PATH];
	if (!find_deck_exe(source_exe, MAX_PATH, error, error_chars)) {
		en_log(L"Stream Deck plugin: %ls", error ? error : L"exe missing");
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

	/* Nothing is closed: the files are replaced while Stream Deck runs. */
	BOOL ok = TRUE;
	/* The manifest comes first in the table; write it last, so Stream Deck
	 * never sees a new manifest with old files. */
	const size_t count = sizeof(en_deck_files) / sizeof(en_deck_files[0]);
	for (size_t k = 0; k < count && ok; k++) {
		const size_t i = (k + 1) % count;
		if (wcsncmp(en_deck_files[i].name, L"app\\", 4) == 0)
			continue; /* the app's own pictures */
		if (i == 0) {
			/* Before the manifest: the plugin program. */
			BOOL placed = FALSE;
			for (int attempt = 0; attempt < 10 && !placed; attempt++) {
				placed = place_deck_exe(source_exe, target_exe);
				if (!placed)
					Sleep(300);
			}
			if (!placed) {
				set_error(error, error_chars, DECK_EXE L" konnte nicht geschrieben werden (Fehler %lu)", GetLastError());
				ok = FALSE;
				break;
			}
		}
		WCHAR path[MAX_PATH];
		swprintf_s(path, MAX_PATH, L"%ls\\%ls", dir, en_deck_files[i].name);
		BOOL written = FALSE;
		for (int attempt = 0; attempt < 10 && !written; attempt++) {
			written = write_resource(en_deck_files[i].id, path);
			if (!written)
				Sleep(300); /* Stream Deck may be reading it right now */
		}
		if (!written) {
			set_error(error, error_chars, L"%ls konnte nicht geschrieben werden (Fehler %lu)", en_deck_files[i].name,
				  GetLastError());
			ok = FALSE;
		}
	}

	/* Stream Deck reads the list of keys only when it starts. */
	if (ok && !same_version && process_running(L"StreamDeck.exe"))
		g_restart_hint = TRUE;

	en_log(L"Stream Deck plugin %ls -> %ls: %ls%ls", installed[0] ? installed : L"(none)", DECK_VERSION,
	       ok ? L"installed" : (error ? error : L"failed"), g_restart_hint ? L" (Stream Deck restart needed for new keys)" : L"");
	return ok ? EN_DECK_INSTALLED : EN_DECK_FAILED;
}
