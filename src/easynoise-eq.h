/*
EasyNoise - AI noise suppression filter for OBS Studio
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

/* Small voice equalizer: an optional low cut plus four bands, each a second
 * order (biquad) filter. Independent of OBS so it can be tested on its own. */

#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EN_EQ_MAX_CHANNELS 8
#define EN_EQ_BANDS 5

/* Largest boost or cut per band in dB. */
#define EN_EQ_MAX_GAIN_DB 12.0

/* Fixed centre / corner frequencies in Hz. */
#define EN_EQ_LOW_CUT_HZ 80.0
#define EN_EQ_BASS_HZ 180.0
#define EN_EQ_LOW_MID_HZ 400.0
#define EN_EQ_PRESENCE_HZ 3500.0
#define EN_EQ_TREBLE_HZ 8000.0

struct en_eq_settings {
	bool enabled;       /* master switch */
	bool low_cut;       /* high-pass at EN_EQ_LOW_CUT_HZ */
	double bass_db;     /* low shelf at EN_EQ_BASS_HZ */
	double low_mid_db;  /* bell at EN_EQ_LOW_MID_HZ */
	double presence_db; /* bell at EN_EQ_PRESENCE_HZ */
	double treble_db;   /* high shelf at EN_EQ_TREBLE_HZ */
};

struct en_eq_band {
	bool active;
	double b0, b1, b2, a1, a2;
};

struct en_eq {
	bool active; /* true if at least one band does something */
	struct en_eq_band bands[EN_EQ_BANDS];
	double state[EN_EQ_MAX_CHANNELS][EN_EQ_BANDS][2];
};

/* Calculates the filters for the given settings. Keeps the running state, so
 * settings can be changed while audio is playing. */
void en_eq_configure(struct en_eq *eq, const struct en_eq_settings *settings, double sample_rate);

/* Forgets the running state (start of a new stream). */
void en_eq_reset(struct en_eq *eq);

/* Filters "frames" samples of one channel in place. */
void en_eq_process(struct en_eq *eq, size_t channel, float *samples, size_t frames);

#ifdef __cplusplus
}
#endif
