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

/* Reads the answer of GitHub's "latest release" API call. Portable (no
 * Windows calls) so it can be tested anywhere. */

#pragma once

#include <stdbool.h>

struct en_release_info {
	char tag[64];
	char exe_url[512];
	char checksum_url[512];
	char *notes; /* UTF-8, technical trailer lines removed; free() it */
};

/* false if the answer is not usable. */
bool en_parse_release_json(const char *json, struct en_release_info *info);
