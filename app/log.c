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

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdarg.h>
#include <stdio.h>
#include <wchar.h>

#include "log.h"

#define EN_LOG_MAX_BYTES (512 * 1024)

static SRWLOCK g_lock = SRWLOCK_INIT;
static HANDLE g_file = INVALID_HANDLE_VALUE;
static wchar_t g_dir[MAX_PATH] = L"";

const wchar_t *en_data_dir(void)
{
	if (g_dir[0])
		return g_dir;

	wchar_t base[MAX_PATH];
	DWORD n = GetEnvironmentVariableW(L"APPDATA", base, MAX_PATH);
	if (n == 0 || n >= MAX_PATH) {
		n = GetTempPathW(MAX_PATH, base);
		if (n == 0 || n >= MAX_PATH)
			return L".";
	}
	/* Strip a trailing backslash. */
	size_t len = wcslen(base);
	while (len > 0 && base[len - 1] == L'\\')
		base[--len] = 0;

	swprintf_s(g_dir, MAX_PATH, L"%ls\\EasyNoise", base);
	CreateDirectoryW(g_dir, NULL);
	return g_dir;
}

void en_log_open(void)
{
	AcquireSRWLockExclusive(&g_lock);
	if (g_file == INVALID_HANDLE_VALUE) {
		wchar_t path[MAX_PATH];
		swprintf_s(path, MAX_PATH, L"%ls\\easynoise.log", en_data_dir());

		DWORD disposition = OPEN_ALWAYS;
		WIN32_FILE_ATTRIBUTE_DATA info;
		if (GetFileAttributesExW(path, GetFileExInfoStandard, &info) && info.nFileSizeHigh == 0 &&
		    info.nFileSizeLow > EN_LOG_MAX_BYTES)
			disposition = CREATE_ALWAYS;

		g_file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, disposition,
				     FILE_ATTRIBUTE_NORMAL, NULL);
	}
	ReleaseSRWLockExclusive(&g_lock);
}

void en_log(const wchar_t *format, ...)
{
	if (g_file == INVALID_HANDLE_VALUE)
		return;

	wchar_t text[768];
	SYSTEMTIME t;
	GetLocalTime(&t);
	int prefix = swprintf_s(text, 768, L"%04u-%02u-%02u %02u:%02u:%02u.%03u  ", t.wYear, t.wMonth, t.wDay, t.wHour,
				t.wMinute, t.wSecond, t.wMilliseconds);
	if (prefix < 0)
		return;

	va_list args;
	va_start(args, format);
	int body = _vsnwprintf_s(text + prefix, 768 - (size_t)prefix - 2, _TRUNCATE, format, args);
	va_end(args);
	if (body < 0)
		body = (int)wcslen(text + prefix);
	size_t length = (size_t)prefix + (size_t)body;
	text[length++] = L'\r';
	text[length++] = L'\n';

	char utf8[3200];
	int bytes = WideCharToMultiByte(CP_UTF8, 0, text, (int)length, utf8, (int)sizeof(utf8), NULL, NULL);
	if (bytes <= 0)
		return;

	AcquireSRWLockExclusive(&g_lock);
	if (g_file != INVALID_HANDLE_VALUE) {
		DWORD written = 0;
		WriteFile(g_file, utf8, (DWORD)bytes, &written, NULL);
	}
	ReleaseSRWLockExclusive(&g_lock);
}
