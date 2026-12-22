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

/* Updates from GitHub releases (Easywipe91/EasyNoise).
 *
 * The running EasyNoise.exe is renamed (Windows allows that), the new one takes
 * its place and is started. If the new version does not start properly three
 * times in a row, the previous one is put back. */

#pragma once

#include <windows.h>

struct en_release {
	int major, minor, patch;
	WCHAR tag[32];
	WCHAR exe_url[512];
	WCHAR checksum_url[512];
	WCHAR *notes; /* free with en_release_clear */
};

void en_release_clear(struct en_release *release);

/* Version of this program. */
void en_update_current(int *major, int *minor, int *patch);

/* 1 if a is newer than b, -1 if older, 0 if equal. */
int en_version_compare(int a_major, int a_minor, int a_patch, int b_major, int b_minor, int b_patch);

/* Asks GitHub for the newest release. Blocks (network): call from a worker
 * thread. Returns FALSE and fills error if that does not work. */
BOOL en_update_check(struct en_release *release, WCHAR *error, size_t error_chars);

/* Told how far a download is, 0..100 (from the thread that downloads). */
typedef void (*en_progress_fn)(int percent, void *context);

/* Downloads the new exe next to the running one and checks it against the
 * checksum of the release. Returns the path in path. progress may be NULL. */
BOOL en_update_download(const struct en_release *release, WCHAR *path, size_t path_chars, WCHAR *error,
			size_t error_chars, en_progress_fn progress, void *progress_context);

/* Puts the downloaded exe in place and starts it. The caller must exit
 * right after. */
BOOL en_update_install(const WCHAR *new_exe, const struct en_release *release, WCHAR *error, size_t error_chars);

/* At program start: a freshly installed version that did not run stably for
 * three starts is replaced by the previous one. TRUE = the previous version
 * was started, exit immediately. */
BOOL en_update_check_pending(void);

/* The new version has been running fine: forget the old one. */
void en_update_confirm_healthy(void);

/* SHA-256 of a file as 64 lower case hex digits. */
BOOL en_sha256_of_file(const WCHAR *path, WCHAR *hex, size_t hex_chars);

/* Downloads url to path, but only keeps it if its SHA-256 is sha256 (hex).
 * Blocks (network). */
BOOL en_download_verified(const WCHAR *url, const WCHAR *path, const WCHAR *sha256, WCHAR *error, size_t error_chars);

/* Version that was rolled back and is skipped by automatic checks ("" if none). */
void en_update_skipped_version(WCHAR *text, size_t chars);
