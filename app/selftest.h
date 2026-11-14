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

/* Built-in self test (EasyNoise.exe --selftest <report file>): runs synthetic
 * noise and a voice-like tone through the whole pipeline with the real model
 * and checks the result. Needs no audio devices. */

#pragma once

#include <stdio.h>

/* Writes a report to "report". Returns 0 if everything passed. With
 * check_quality == 0 the noise reduction is only reported, not required
 * (for runs with a stand-in engine). */
int en_selftest_run(FILE *report, int check_quality);
