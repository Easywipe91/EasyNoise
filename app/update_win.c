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
#include <bcrypt.h>
#include <winhttp.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "log.h"
#include "release_parse.h"
#include "update_win.h"
#include "version.h"

#define LATEST_URL L"https://api.github.com/repos/Easywipe91/EasyNoise/releases/latest"
#define EXE_NAME L"EasyNoise.exe"
#define MAX_JSON_BYTES (4 * 1024 * 1024)
#define MIN_EXE_BYTES (1024 * 1024)

/* ------------------------------------------------------------------------- */
/* Versions                                                                  */
/* ------------------------------------------------------------------------- */

void en_update_current(int *major, int *minor, int *patch)
{
	*major = EN_VERSION_MAJOR;
	*minor = EN_VERSION_MINOR;
	*patch = EN_VERSION_PATCH;
}

int en_version_compare(int a_major, int a_minor, int a_patch, int b_major, int b_minor, int b_patch)
{
	if (a_major != b_major)
		return a_major > b_major ? 1 : -1;
	if (a_minor != b_minor)
		return a_minor > b_minor ? 1 : -1;
	if (a_patch != b_patch)
		return a_patch > b_patch ? 1 : -1;
	return 0;
}

static BOOL parse_version(const WCHAR *text, int *major, int *minor, int *patch)
{
	while (*text == L'v' || *text == L'V')
		text++;
	*major = *minor = *patch = 0;
	return swscanf_s(text, L"%d.%d.%d", major, minor, patch) >= 2;
}

void en_release_clear(struct en_release *release)
{
	if (release) {
		free(release->notes);
		memset(release, 0, sizeof(*release));
	}
}

static void set_error(WCHAR *error, size_t chars, const WCHAR *format, ...)
{
	if (!error || chars == 0)
		return;
	va_list args;
	va_start(args, format);
	_vsnwprintf_s(error, chars, _TRUNCATE, format, args);
	va_end(args);
}

/* ------------------------------------------------------------------------- */
/* HTTP (WinHTTP, part of Windows)                                           */
/* ------------------------------------------------------------------------- */

typedef BOOL (*http_sink)(void *context, const BYTE *data, DWORD length);

/* GET with redirects. Returns the HTTP status (0 if the request failed) and
 * the Windows error in *win_error. progress (may be NULL) hears each new
 * percentage, if the server says how much is coming. */
static DWORD http_get(const WCHAR *url, const WCHAR *accept, http_sink sink, void *context, DWORD *win_error,
		      en_progress_fn progress, void *progress_context)
{
	DWORD status = 0;
	HINTERNET session = NULL, connection = NULL, request = NULL;
	WCHAR host[256], path[1024];
	URL_COMPONENTS parts;

	*win_error = 0;

	memset(&parts, 0, sizeof(parts));
	parts.dwStructSize = sizeof(parts);
	parts.lpszHostName = host;
	parts.dwHostNameLength = 256;
	parts.lpszUrlPath = path;
	parts.dwUrlPathLength = 1024;
	if (!WinHttpCrackUrl(url, 0, 0, &parts)) {
		*win_error = GetLastError();
		return 0;
	}

	session = WinHttpOpen(L"EasyNoise-Updater/" EN_VERSION_WSTRING, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
			      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
	if (!session)
		session = WinHttpOpen(L"EasyNoise-Updater/" EN_VERSION_WSTRING, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
				      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
	if (!session) {
		*win_error = GetLastError();
		return 0;
	}
	WinHttpSetTimeouts(session, 15000, 15000, 30000, 60000);

	connection = WinHttpConnect(session, host, parts.nPort, 0);
	if (!connection) {
		*win_error = GetLastError();
		goto done;
	}

	request = WinHttpOpenRequest(connection, L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
				     parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
	if (!request) {
		*win_error = GetLastError();
		goto done;
	}

	if (accept) {
		WCHAR header[128];
		swprintf_s(header, 128, L"Accept: %ls", accept);
		WinHttpAddRequestHeaders(request, header, (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);
	}

	if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
	    !WinHttpReceiveResponse(request, NULL)) {
		*win_error = GetLastError();
		goto done;
	}

	DWORD size = sizeof(status);
	if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
				 WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX)) {
		*win_error = GetLastError();
		status = 0;
		goto done;
	}
	if (status != 200)
		goto done;

	DWORD total = 0;
	unsigned long long received = 0;
	int last_percent = -1;
	size = sizeof(total);
	if (!progress || !WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
					      WINHTTP_HEADER_NAME_BY_INDEX, &total, &size, WINHTTP_NO_HEADER_INDEX))
		total = 0;

	for (;;) {
		DWORD available = 0;
		if (!WinHttpQueryDataAvailable(request, &available)) {
			*win_error = GetLastError();
			status = 0;
			break;
		}
		if (available == 0)
			break;

		BYTE chunk[16384];
		if (available > sizeof(chunk))
			available = sizeof(chunk);
		DWORD got = 0;
		if (!WinHttpReadData(request, chunk, available, &got)) {
			*win_error = GetLastError();
			status = 0;
			break;
		}
		if (got == 0)
			break;
		if (!sink(context, chunk, got)) {
			*win_error = ERROR_WRITE_FAULT;
			status = 0;
			break;
		}
		received += got;
		if (total) {
			const int percent = received >= total ? 100 : (int)(received * 100 / total);
			if (percent != last_percent) {
				last_percent = percent;
				progress(percent, progress_context);
			}
		}
	}

done:
	if (request)
		WinHttpCloseHandle(request);
	if (connection)
		WinHttpCloseHandle(connection);
	if (session)
		WinHttpCloseHandle(session);
	return status;
}

struct buffer {
	BYTE *data;
	size_t size;
	size_t capacity;
};

static BOOL buffer_sink(void *context, const BYTE *data, DWORD length)
{
	struct buffer *b = context;
	if (b->size + length + 1 > MAX_JSON_BYTES)
		return FALSE;
	if (b->size + length + 1 > b->capacity) {
		size_t capacity = b->capacity ? b->capacity * 2 : 16384;
		while (capacity < b->size + length + 1)
			capacity *= 2;
		BYTE *grown = realloc(b->data, capacity);
		if (!grown)
			return FALSE;
		b->data = grown;
		b->capacity = capacity;
	}
	memcpy(b->data + b->size, data, length);
	b->size += length;
	b->data[b->size] = 0;
	return TRUE;
}

struct file_sink {
	HANDLE file;
	unsigned long long written;
};

static BOOL file_sink_write(void *context, const BYTE *data, DWORD length)
{
	struct file_sink *f = context;
	DWORD written = 0;
	if (!WriteFile(f->file, data, length, &written, NULL) || written != length)
		return FALSE;
	f->written += length;
	return TRUE;
}

/* ------------------------------------------------------------------------- */
/* Strings                                                                   */
/* ------------------------------------------------------------------------- */

static WCHAR *utf8_to_wide(const char *text)
{
	int n = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
	if (n <= 0)
		return NULL;
	WCHAR *w = malloc((size_t)n * sizeof(WCHAR));
	if (!w)
		return NULL;
	if (MultiByteToWideChar(CP_UTF8, 0, text, -1, w, n) <= 0) {
		free(w);
		return NULL;
	}
	return w;
}

/* ------------------------------------------------------------------------- */
/* Check                                                                     */
/* ------------------------------------------------------------------------- */

BOOL en_update_check(struct en_release *release, WCHAR *error, size_t error_chars)
{
	struct buffer body = {0};
	DWORD win_error = 0;
	BOOL ok = FALSE;

	memset(release, 0, sizeof(*release));

	DWORD status = http_get(LATEST_URL, L"application/vnd.github+json", buffer_sink, &body, &win_error, NULL, NULL);
	if (status != 200) {
		if (status == 404)
			set_error(error, error_chars, L"Kein Release gefunden (HTTP 404)");
		else if (status == 403 || status == 429)
			set_error(error, error_chars, L"GitHub antwortet mit HTTP %lu (zu viele Anfragen?)", status);
		else if (status != 0)
			set_error(error, error_chars, L"GitHub antwortet mit HTTP %lu", status);
		else
			set_error(error, error_chars, L"Keine Verbindung zu GitHub (Fehler %lu)", win_error);
		en_log(L"update check failed: status %lu, error %lu", status, win_error);
		free(body.data);
		return FALSE;
	}
	if (!body.data) {
		set_error(error, error_chars, L"Leere Antwort von GitHub");
		return FALSE;
	}

	struct en_release_info info;
	if (!en_parse_release_json((const char *)body.data, &info)) {
		set_error(error, error_chars, L"Antwort von GitHub nicht lesbar");
		goto done;
	}

	WCHAR *wide_tag = utf8_to_wide(info.tag);
	if (wide_tag) {
		wcsncpy_s(release->tag, 32, wide_tag, _TRUNCATE);
		free(wide_tag);
	}
	if (!parse_version(release->tag, &release->major, &release->minor, &release->patch)) {
		set_error(error, error_chars, L"Release-Name \"%ls\" ist keine Versionsnummer", release->tag);
		free(info.notes);
		goto done;
	}

	WCHAR *wide_exe = utf8_to_wide(info.exe_url);
	WCHAR *wide_sum = utf8_to_wide(info.checksum_url);
	if (wide_exe)
		wcsncpy_s(release->exe_url, 512, wide_exe, _TRUNCATE);
	if (wide_sum)
		wcsncpy_s(release->checksum_url, 512, wide_sum, _TRUNCATE);
	free(wide_exe);
	free(wide_sum);
	if (!release->exe_url[0] || !release->checksum_url[0]) {
		set_error(error, error_chars, L"Das Release %ls enthält keine EasyNoise.exe mit Prüfsumme", release->tag);
		free(info.notes);
		goto done;
	}

	if (info.notes) {
		release->notes = utf8_to_wide(info.notes);
		free(info.notes);
	}
	ok = TRUE;

done:
	free(body.data);
	if (!ok)
		en_release_clear(release);
	return ok;
}

/* ------------------------------------------------------------------------- */
/* Paths and settings of the updater                                         */
/* ------------------------------------------------------------------------- */

static BOOL exe_path(WCHAR *path, size_t chars)
{
	DWORD n = GetModuleFileNameW(NULL, path, (DWORD)chars);
	return n > 0 && n < chars;
}

static void pending_path(WCHAR *path, size_t chars)
{
	swprintf_s(path, chars, L"%ls\\update.ini", en_data_dir());
}

static void settings_ini_path(WCHAR *path, size_t chars)
{
	swprintf_s(path, chars, L"%ls\\settings.ini", en_data_dir());
}

void en_update_skipped_version(WCHAR *text, size_t chars)
{
	WCHAR path[MAX_PATH];
	settings_ini_path(path, MAX_PATH);
	GetPrivateProfileStringW(L"app", L"skipped_version", L"", text, (DWORD)chars, path);
}

/* ------------------------------------------------------------------------- */
/* Download                                                                  */
/* ------------------------------------------------------------------------- */

BOOL en_sha256_of_file(const WCHAR *path, WCHAR *hex, size_t hex_chars)
{
	BCRYPT_ALG_HANDLE alg = NULL;
	BCRYPT_HASH_HANDLE hash = NULL;
	BYTE digest[32];
	BOOL ok = FALSE;
	HANDLE file = INVALID_HANDLE_VALUE;
	BYTE *chunk = NULL;

	if (hex_chars < 65)
		return FALSE;

	file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (file == INVALID_HANDLE_VALUE)
		return FALSE;
	chunk = malloc(65536);
	if (!chunk)
		goto done;

	if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) != 0)
		goto done;
	if (BCryptCreateHash(alg, &hash, NULL, 0, NULL, 0, 0) != 0)
		goto done;

	for (;;) {
		DWORD got = 0;
		if (!ReadFile(file, chunk, 65536, &got, NULL))
			goto done;
		if (got == 0)
			break;
		if (BCryptHashData(hash, chunk, got, 0) != 0)
			goto done;
	}
	if (BCryptFinishHash(hash, digest, sizeof(digest), 0) != 0)
		goto done;

	for (int i = 0; i < 32; i++)
		swprintf_s(hex + i * 2, 3, L"%02x", digest[i]);
	hex[64] = 0;
	ok = TRUE;

done:
	if (hash)
		BCryptDestroyHash(hash);
	if (alg)
		BCryptCloseAlgorithmProvider(alg, 0);
	free(chunk);
	if (file != INVALID_HANDLE_VALUE)
		CloseHandle(file);
	return ok;
}

BOOL en_download_verified(const WCHAR *url, const WCHAR *path, const WCHAR *sha256, WCHAR *error, size_t error_chars)
{
	WCHAR part[MAX_PATH + 8], actual[65];
	struct file_sink sink = {INVALID_HANDLE_VALUE, 0};
	DWORD win_error = 0;

	swprintf_s(part, MAX_PATH + 8, L"%ls.part", path);
	sink.file = CreateFileW(part, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (sink.file == INVALID_HANDLE_VALUE) {
		set_error(error, error_chars, L"Kein Schreibzugriff (Fehler %lu)", GetLastError());
		return FALSE;
	}
	DWORD status = http_get(url, L"application/octet-stream", file_sink_write, &sink, &win_error, NULL, NULL);
	CloseHandle(sink.file);
	if (status != 200) {
		DeleteFileW(part);
		set_error(error, error_chars, L"Download fehlgeschlagen (HTTP %lu, Fehler %lu)", status, win_error);
		return FALSE;
	}
	if (!en_sha256_of_file(part, actual, 65) || _wcsicmp(actual, sha256) != 0) {
		DeleteFileW(part);
		set_error(error, error_chars, L"Prüfsumme stimmt nicht - Download beschädigt");
		return FALSE;
	}
	if (!MoveFileExW(part, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		DWORD code = GetLastError();
		DeleteFileW(part);
		set_error(error, error_chars, L"Datei kann nicht gespeichert werden (Fehler %lu)", code);
		return FALSE;
	}
	return TRUE;
}

BOOL en_update_download(const struct en_release *release, WCHAR *path, size_t path_chars, WCHAR *error,
			size_t error_chars, en_progress_fn progress, void *progress_context)
{
	WCHAR exe[MAX_PATH];
	struct file_sink sink = {INVALID_HANDLE_VALUE, 0};
	struct buffer sum = {0};
	DWORD win_error = 0;
	BOOL ok = FALSE;

	path[0] = 0;
	if (!exe_path(exe, MAX_PATH)) {
		set_error(error, error_chars, L"Pfad des Programms unbekannt");
		return FALSE;
	}
	WCHAR *slash = wcsrchr(exe, L'\\');
	if (!slash) {
		set_error(error, error_chars, L"Pfad des Programms unbekannt");
		return FALSE;
	}
	*slash = 0;
	swprintf_s(path, path_chars, L"%ls\\EasyNoise.new.exe", exe);

	sink.file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (sink.file == INVALID_HANDLE_VALUE) {
		set_error(error, error_chars, L"Kein Schreibzugriff auf %ls (Fehler %lu)", exe, GetLastError());
		path[0] = 0;
		return FALSE;
	}

	DWORD status = http_get(release->exe_url, L"application/octet-stream", file_sink_write, &sink, &win_error, progress,
				progress_context);
	CloseHandle(sink.file);
	if (status != 200) {
		set_error(error, error_chars, L"Download fehlgeschlagen (HTTP %lu, Fehler %lu)", status, win_error);
		goto done;
	}

	/* Plausible Windows program? */
	if (sink.written < MIN_EXE_BYTES) {
		set_error(error, error_chars, L"Download ist zu klein (%llu Byte)", sink.written);
		goto done;
	}
	{
		HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
		BYTE head[2] = {0, 0};
		DWORD got = 0;
		BOOL mz = FALSE;
		if (f != INVALID_HANDLE_VALUE) {
			mz = ReadFile(f, head, 2, &got, NULL) && got == 2 && head[0] == 'M' && head[1] == 'Z';
			CloseHandle(f);
		}
		if (!mz) {
			set_error(error, error_chars, L"Download ist keine gültige .exe");
			goto done;
		}
	}

	/* Checksum from the release. */
	status = http_get(release->checksum_url, L"application/octet-stream", buffer_sink, &sum, &win_error, NULL, NULL);
	if (status != 200 || !sum.data || sum.size < 64) {
		set_error(error, error_chars, L"Prüfsumme nicht abrufbar (HTTP %lu)", status);
		goto done;
	}
	{
		WCHAR expected[65], actual[65];
		for (int i = 0; i < 64; i++) {
			char c = (char)sum.data[i];
			if (c >= 'A' && c <= 'F')
				c = (char)(c - 'A' + 'a');
			expected[i] = (WCHAR)c;
		}
		expected[64] = 0;
		if (!en_sha256_of_file(path, actual, 65) || wcscmp(expected, actual) != 0) {
			set_error(error, error_chars, L"Prüfsumme stimmt nicht - Download beschädigt");
			goto done;
		}
	}
	ok = TRUE;

done:
	free(sum.data);
	if (!ok) {
		DeleteFileW(path);
		path[0] = 0;
	}
	return ok;
}

/* ------------------------------------------------------------------------- */
/* Install, roll back                                                        */
/* ------------------------------------------------------------------------- */

static void write_pending(const WCHAR *from, const WCHAR *to, int starts)
{
	WCHAR path[MAX_PATH], text[16];
	pending_path(path, MAX_PATH);
	WritePrivateProfileStringW(L"pending", L"from", from, path);
	WritePrivateProfileStringW(L"pending", L"to", to, path);
	swprintf_s(text, 16, L"%d", starts);
	WritePrivateProfileStringW(L"pending", L"starts", text, path);
}

static void delete_pending(void)
{
	WCHAR path[MAX_PATH];
	pending_path(path, MAX_PATH);
	DeleteFileW(path);
}

static BOOL start_process(const WCHAR *exe, const WCHAR *arguments)
{
	WCHAR command[2 * MAX_PATH];
	STARTUPINFOW si;
	PROCESS_INFORMATION pi;

	swprintf_s(command, 2 * MAX_PATH, L"\"%ls\" %ls", exe, arguments);
	memset(&si, 0, sizeof(si));
	si.cb = sizeof(si);
	memset(&pi, 0, sizeof(pi));
	if (!CreateProcessW(exe, command, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
		return FALSE;
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return TRUE;
}

BOOL en_update_install(const WCHAR *new_exe, const struct en_release *release, WCHAR *error, size_t error_chars)
{
	WCHAR cur[MAX_PATH], old[MAX_PATH + 8];

	if (!exe_path(cur, MAX_PATH)) {
		set_error(error, error_chars, L"Pfad des Programms unbekannt");
		return FALSE;
	}
	swprintf_s(old, MAX_PATH + 8, L"%ls.old", cur);

	DeleteFileW(old);
	if (!MoveFileExW(cur, old, 0)) { /* a running exe can be renamed */
		set_error(error, error_chars, L"Programm kann nicht ersetzt werden (Fehler %lu)", GetLastError());
		return FALSE;
	}
	if (!MoveFileExW(new_exe, cur, 0)) {
		DWORD code = GetLastError();
		MoveFileExW(old, cur, 0); /* put it back */
		set_error(error, error_chars, L"Neue Version kann nicht eingesetzt werden (Fehler %lu)", code);
		return FALSE;
	}

	/* Not yet confirmed: if the new version does not run, go back. */
	WCHAR from[32], to[32];
	swprintf_s(from, 32, L"%d.%d.%d", EN_VERSION_MAJOR, EN_VERSION_MINOR, EN_VERSION_PATCH);
	swprintf_s(to, 32, L"%d.%d.%d", release->major, release->minor, release->patch);
	write_pending(from, to, 0);

	if (!start_process(cur, L"--tray --updated")) {
		DWORD code = GetLastError();
		/* Roll back right away. */
		WCHAR failed[MAX_PATH + 8];
		swprintf_s(failed, MAX_PATH + 8, L"%ls.failed", cur);
		DeleteFileW(failed);
		MoveFileExW(cur, failed, 0);
		MoveFileExW(old, cur, 0);
		delete_pending();
		set_error(error, error_chars, L"Neue Version lässt sich nicht starten (Fehler %lu)", code);
		return FALSE;
	}
	en_log(L"update installed: %ls -> %ls", from, to);
	return TRUE;
}

static BOOL rollback(const WCHAR *from, const WCHAR *to)
{
	WCHAR cur[MAX_PATH], old[MAX_PATH + 8], failed[MAX_PATH + 8], settings[MAX_PATH], arguments[96];

	if (!exe_path(cur, MAX_PATH))
		return FALSE;
	swprintf_s(old, MAX_PATH + 8, L"%ls.old", cur);
	swprintf_s(failed, MAX_PATH + 8, L"%ls.failed", cur);

	if (GetFileAttributesW(old) == INVALID_FILE_ATTRIBUTES) {
		delete_pending();
		return FALSE;
	}
	DeleteFileW(failed);
	if (!MoveFileExW(cur, failed, 0))
		return FALSE;
	if (!MoveFileExW(old, cur, 0)) {
		MoveFileExW(failed, cur, 0);
		return FALSE;
	}
	delete_pending();

	/* The faulty version is skipped by automatic checks. */
	settings_ini_path(settings, MAX_PATH);
	WritePrivateProfileStringW(L"app", L"skipped_version", to, settings);

	en_log(L"update to %ls did not run stably - back to %ls", to, from);
	swprintf_s(arguments, 96, L"--tray --rolledback=%ls", to);
	return start_process(cur, arguments);
}

BOOL en_update_check_pending(void)
{
	WCHAR path[MAX_PATH], from[32], to[32], current[32];

	pending_path(path, MAX_PATH);
	if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES)
		return FALSE;

	GetPrivateProfileStringW(L"pending", L"from", L"", from, 32, path);
	GetPrivateProfileStringW(L"pending", L"to", L"", to, 32, path);
	int starts = (int)GetPrivateProfileIntW(L"pending", L"starts", 0, path);

	swprintf_s(current, 32, L"%d.%d.%d", EN_VERSION_MAJOR, EN_VERSION_MINOR, EN_VERSION_PATCH);
	if (wcscmp(to, current) != 0) {
		/* Left over from something else. */
		delete_pending();
		return FALSE;
	}

	starts++;
	write_pending(from, to, starts);
	if (starts >= 3)
		return rollback(from, to);
	return FALSE;
}

void en_update_confirm_healthy(void)
{
	WCHAR path[MAX_PATH], to[32], current[32], cur[MAX_PATH], other[MAX_PATH + 16];

	pending_path(path, MAX_PATH);
	if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) {
		GetPrivateProfileStringW(L"pending", L"to", L"", to, 32, path);
		swprintf_s(current, 32, L"%d.%d.%d", EN_VERSION_MAJOR, EN_VERSION_MINOR, EN_VERSION_PATCH);
		if (wcscmp(to, current) == 0) {
			delete_pending();
			en_log(L"update to %ls runs stably", to);
		}
	}

	/* Leftovers of the update. */
	if (exe_path(cur, MAX_PATH)) {
		swprintf_s(other, MAX_PATH + 16, L"%ls.old", cur);
		DeleteFileW(other);
		swprintf_s(other, MAX_PATH + 16, L"%ls.failed", cur);
		DeleteFileW(other);
		WCHAR dir[MAX_PATH];
		wcscpy_s(dir, MAX_PATH, cur);
		WCHAR *slash = wcsrchr(dir, L'\\');
		if (slash) {
			*slash = 0;
			swprintf_s(other, MAX_PATH + 16, L"%ls\\EasyNoise.new.exe", dir);
			DeleteFileW(other);
		}
	}
}
