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

#include "deck_proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *skip_ws(const char *p)
{
	while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
		p++;
	return p;
}

/* Reads a JSON string starting at the opening quote into out (truncated,
 * escapes decoded except \u, which becomes '?'). Returns the position after
 * the closing quote, NULL if the string does not end. */
static const char *read_string(const char *p, char *out, size_t size)
{
	size_t n = 0;
	p++; /* opening quote */
	while (*p && *p != '"') {
		char c = *p++;
		if (c == '\\') {
			if (!*p)
				return NULL;
			char e = *p++;
			switch (e) {
			case 'n':
				c = '\n';
				break;
			case 't':
				c = '\t';
				break;
			case 'r':
				c = '\r';
				break;
			case 'b':
				c = '\b';
				break;
			case 'f':
				c = '\f';
				break;
			case 'u':
				for (int k = 0; k < 4 && *p; k++)
					p++;
				c = '?';
				break;
			default:
				c = e; /* \" \\ \/ */
				break;
			}
		}
		if (out && n + 1 < size)
			out[n++] = c;
	}
	if (out && size)
		out[n] = 0;
	return *p == '"' ? p + 1 : NULL;
}

/* Finds the first object key named "key" anywhere in the document (string
 * contents are skipped properly) and returns the position of its value. */
static const char *find_key(const char *json, const char *key)
{
	char name[64];
	const char *p = json;
	while (*p) {
		if (*p == '"') {
			const char *after = read_string(p, name, sizeof(name));
			if (!after)
				return NULL;
			const char *q = skip_ws(after);
			if (*q == ':' && strcmp(name, key) == 0)
				return skip_ws(q + 1);
			p = after;
		} else {
			p++;
		}
	}
	return NULL;
}

static void get_string(const char *json, const char *key, char *out, size_t size)
{
	out[0] = 0;
	const char *v = find_key(json, key);
	if (v && *v == '"' && !read_string(v, out, size))
		out[0] = 0;
}

bool deck_parse_event(const char *json, struct deck_event *ev)
{
	memset(ev, 0, sizeof(*ev));
	ev->state = -1;
	if (!json)
		return false;
	get_string(json, "event", ev->event, sizeof(ev->event));
	get_string(json, "action", ev->action, sizeof(ev->action));
	get_string(json, "context", ev->context, sizeof(ev->context));
	const char *payload = find_key(json, "payload");
	if (payload && *payload == '{') {
		const char *v = find_key(payload, "state");
		if (v && *v >= '0' && *v <= '9')
			ev->state = (int)strtol(v, NULL, 10);
	}
	return ev->event[0] != 0;
}

/* Writes s as a JSON string (with quotes). */
static bool put_string(char *buf, size_t size, size_t *n, const char *s)
{
	if (*n + 1 >= size)
		return false;
	buf[(*n)++] = '"';
	for (; *s; s++) {
		unsigned char c = (unsigned char)*s;
		char esc[8];
		const char *piece = NULL;
		if (c == '"')
			piece = "\\\"";
		else if (c == '\\')
			piece = "\\\\";
		else if (c < 0x20) {
			snprintf(esc, sizeof(esc), "\\u%04x", c);
			piece = esc;
		}
		if (piece) {
			size_t l = strlen(piece);
			if (*n + l + 1 >= size)
				return false;
			memcpy(buf + *n, piece, l);
			*n += l;
		} else {
			if (*n + 2 >= size)
				return false;
			buf[(*n)++] = (char)c;
		}
	}
	if (*n + 2 >= size)
		return false;
	buf[(*n)++] = '"';
	buf[*n] = 0;
	return true;
}

static bool put_raw(char *buf, size_t size, size_t *n, const char *s)
{
	size_t l = strlen(s);
	if (*n + l + 1 >= size)
		return false;
	memcpy(buf + *n, s, l + 1);
	*n += l;
	return true;
}

size_t deck_make_register(char *buf, size_t size, const char *event, const char *uuid)
{
	size_t n = 0;
	if (put_raw(buf, size, &n, "{\"event\":") && put_string(buf, size, &n, event) &&
	    put_raw(buf, size, &n, ",\"uuid\":") && put_string(buf, size, &n, uuid) && put_raw(buf, size, &n, "}"))
		return n;
	return 0;
}

size_t deck_make_set_state(char *buf, size_t size, const char *context, int state)
{
	size_t n = 0;
	char tail[48];
	snprintf(tail, sizeof(tail), ",\"payload\":{\"state\":%d}}", state);
	if (put_raw(buf, size, &n, "{\"event\":\"setState\",\"context\":") && put_string(buf, size, &n, context) &&
	    put_raw(buf, size, &n, tail))
		return n;
	return 0;
}

size_t deck_make_context_event(char *buf, size_t size, const char *event, const char *context)
{
	size_t n = 0;
	if (put_raw(buf, size, &n, "{\"event\":") && put_string(buf, size, &n, event) &&
	    put_raw(buf, size, &n, ",\"context\":") && put_string(buf, size, &n, context) && put_raw(buf, size, &n, "}"))
		return n;
	return 0;
}

size_t deck_make_set_title(char *buf, size_t size, const char *context, const char *title)
{
	size_t n = 0;
	if (put_raw(buf, size, &n, "{\"event\":\"setTitle\",\"context\":") && put_string(buf, size, &n, context) &&
	    put_raw(buf, size, &n, ",\"payload\":{\"title\":") && put_string(buf, size, &n, title) &&
	    put_raw(buf, size, &n, ",\"target\":0}}"))
		return n;
	return 0;
}
