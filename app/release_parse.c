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

#include "release_parse.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* JSON (just enough for the GitHub release answer)                          */
/* ------------------------------------------------------------------------- */

static int hex_value(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

static void put_utf8(char **out, unsigned code)
{
	char *p = *out;
	if (code < 0x80) {
		*p++ = (char)code;
	} else if (code < 0x800) {
		*p++ = (char)(0xC0 | (code >> 6));
		*p++ = (char)(0x80 | (code & 0x3F));
	} else if (code < 0x10000) {
		*p++ = (char)(0xE0 | (code >> 12));
		*p++ = (char)(0x80 | ((code >> 6) & 0x3F));
		*p++ = (char)(0x80 | (code & 0x3F));
	} else {
		*p++ = (char)(0xF0 | (code >> 18));
		*p++ = (char)(0x80 | ((code >> 12) & 0x3F));
		*p++ = (char)(0x80 | ((code >> 6) & 0x3F));
		*p++ = (char)(0x80 | (code & 0x3F));
	}
	*out = p;
}

/* Finds the next "key": "value" at or after *cursor and returns the value as
 * UTF-8 (malloc'd, escapes resolved). Moves *cursor behind it. NULL if there is
 * no such key (or the value is not a string). */
static char *json_next_string(const char **cursor, const char *key)
{
	char pattern[96];
	snprintf(pattern, sizeof(pattern), "\"%s\"", key);
	const char *p = *cursor;

	for (;;) {
		p = strstr(p, pattern);
		if (!p)
			return NULL;
		p += strlen(pattern);
		const char *q = p;
		while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')
			q++;
		if (*q != ':') {
			p = q;
			continue;
		}
		q++;
		while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')
			q++;
		if (*q != '"') {
			p = q;
			continue;
		}
		q++;

		/* The value is at most as long as its escaped form. */
		size_t max = 0;
		for (const char *s = q; *s && !(*s == '"'); s++) {
			if (*s == '\\' && s[1])
				s++;
			max++;
		}
		char *value = malloc(max * 4 + 8);
		if (!value)
			return NULL;
		char *out = value;
		const char *s = q;
		while (*s && *s != '"') {
			if (*s != '\\') {
				*out++ = *s++;
				continue;
			}
			s++;
			switch (*s) {
			case 'n':
				*out++ = '\n';
				s++;
				break;
			case 'r':
				s++;
				break;
			case 't':
				*out++ = '\t';
				s++;
				break;
			case 'b':
			case 'f':
				s++;
				break;
			case 'u': {
				unsigned code = 0;
				int ok = 1;
				for (int i = 1; i <= 4; i++) {
					int h = hex_value(s[i]);
					if (h < 0) {
						ok = 0;
						break;
					}
					code = code * 16 + (unsigned)h;
				}
				if (!ok) {
					s++;
					break;
				}
				s += 5;
				if (code >= 0xD800 && code < 0xDC00 && s[0] == '\\' && s[1] == 'u') {
					unsigned low = 0;
					int low_ok = 1;
					for (int i = 2; i <= 5; i++) {
						int h = hex_value(s[i]);
						if (h < 0) {
							low_ok = 0;
							break;
						}
						low = low * 16 + (unsigned)h;
					}
					if (low_ok && low >= 0xDC00 && low < 0xE000) {
						code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
						s += 6;
					}
				}
				put_utf8(&out, code);
				break;
			}
			case 0:
				break;
			default: /* \" \\ \/ */
				*out++ = *s++;
				break;
			}
		}
		*out = 0;
		*cursor = *s ? s + 1 : s;
		return value;
	}
}

static bool ends_with(const char *text, const char *suffix)
{
	size_t n = strlen(text), m = strlen(suffix);
	return n >= m && strcmp(text + n - m, suffix) == 0;
}


bool en_parse_release_json(const char *json, struct en_release_info *info)
{
	memset(info, 0, sizeof(*info));
	if (!json)
		return false;

	const char *cursor = json;
	char *tag = json_next_string(&cursor, "tag_name");
	if (!tag)
		return false;
	snprintf(info->tag, sizeof(info->tag), "%s", tag);
	free(tag);

	/* Files of the release. */
	cursor = json;
	for (;;) {
		char *url = json_next_string(&cursor, "browser_download_url");
		if (!url)
			break;
		if (ends_with(url, "/EasyNoise.exe"))
			snprintf(info->exe_url, sizeof(info->exe_url), "%s", url);
		else if (ends_with(url, "/EasyNoise.exe.sha256"))
			snprintf(info->checksum_url, sizeof(info->checksum_url), "%s", url);
		free(url);
	}

	/* Release notes (written by the build from the commit message). */
	cursor = json;
	char *notes = json_next_string(&cursor, "body");
	if (notes) {
		/* Drop technical trailer lines. */
		char *out = notes;
		const char *line = notes;
		while (*line) {
			const char *end = strchr(line, '\n');
			size_t len = end ? (size_t)(end - line) : strlen(line);
			if (strncmp(line, "Co-Authored-By:", 15) != 0 && strncmp(line, "Claude-Session:", 15) != 0) {
				memmove(out, line, len);
				out += len;
				if (end)
					*out++ = '\n';
			}
			line = end ? end + 1 : line + len;
		}
		*out = 0;
		/* Trim. */
		while (out > notes && (out[-1] == '\n' || out[-1] == ' '))
			*--out = 0;
		info->notes = notes;
	}
	return info->tag[0] != 0;
}
