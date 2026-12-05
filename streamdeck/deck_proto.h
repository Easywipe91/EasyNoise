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

/* The few JSON messages between Stream Deck and the EasyNoise plugin.
 * Portable, so it can be tested anywhere. */

#pragma once

#include <stdbool.h>
#include <stddef.h>

struct deck_event {
	char event[48];
	char action[128];
	char context[160];
	int state; /* payload.state, -1 if absent */
};

/* Reads an event sent by Stream Deck. false if it has no "event". */
bool deck_parse_event(const char *json, struct deck_event *ev);

/* Messages to Stream Deck. Return the length, or 0 if buf is too small. */
size_t deck_make_register(char *buf, size_t size, const char *event, const char *uuid);
size_t deck_make_set_state(char *buf, size_t size, const char *context, int state);
size_t deck_make_set_title(char *buf, size_t size, const char *context, const char *title);
/* showAlert / showOk */
size_t deck_make_context_event(char *buf, size_t size, const char *event, const char *context);
