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

/* Installs the Stream Deck plugin (manifest and pictures built into
 * EasyNoise.exe, EasyNoiseDeck.exe next to it) and keeps it at the same
 * version as the app. */

#pragma once

#include <windows.h>

enum en_deck_result {
	EN_DECK_NO_STREAMDECK, /* Stream Deck software not installed */
	EN_DECK_UP_TO_DATE,
	EN_DECK_INSTALLED,
	EN_DECK_FAILED,
};

/* TRUE if the Stream Deck software is installed for this user. */
BOOL en_deck_streamdeck_present(void);

/* Version of the installed plugin ("1.4.0.0"); FALSE if not installed. */
BOOL en_deck_installed_version(WCHAR *version, size_t chars);

/* Copies the plugin into Stream Deck's plugin folder unless the same version
 * is there already (force: always). Nothing is closed: the running plugin
 * replaces itself; new keys appear after Stream Deck's next start. Blocks
 * (may download EasyNoiseDeck.exe): call it off the window thread. */
enum en_deck_result en_deck_install(BOOL force, WCHAR *error, size_t error_chars);

/* After en_deck_install: TRUE if Stream Deck is running and has to be
 * restarted to show new or changed keys. */
BOOL en_deck_restart_hint(void);
