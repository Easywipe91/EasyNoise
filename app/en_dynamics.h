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

/* Level control after the noise filter and the EQ:
 *
 *   noise gate  -->  compressor (+ make-up gain)  -->  limiter
 *                    or automatic level (AGC)
 *
 * The gate silences the pauses between words, the compressor evens out loud
 * and quiet speech, the limiter catches peaks before they clip. Mono, one
 * instance per stream; independent of Windows so it can be tested anywhere.
 * The limiter looks ahead EN_DYN_LOOKAHEAD_MS, so everything is delayed by
 * en_dyn_latency() samples (always, so switching parts on and off never
 * shifts the timing). */

#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EN_DYN_LOOKAHEAD_MS 1.5
#define EN_DYN_LIMIT_DB -1.0 /* limiter ceiling in dBFS */
#define EN_DYN_MAX_LOOKAHEAD 256

struct en_dyn_settings {
	bool gate;              /* noise gate on */
	float gate_threshold_db; /* opens above this level, -80..-10 dBFS */
	bool comp;              /* compressor on */
	float comp_threshold_db; /* -50..0 dBFS */
	float comp_ratio;       /* 1..20 */
	float comp_makeup_db;   /* 0..24 dB, applied when the compressor is on */
	bool limiter;           /* peak limiter at EN_DYN_LIMIT_DB */
	bool agc;               /* automatic level instead of the compressor */
	float agc_target_db;    /* speech level it aims for, -30..-10 dBFS */
};

struct en_dyn {
	struct en_dyn_settings s;
	double rate;

	/* gate */
	float gate_env;
	float gate_gain;
	size_t gate_hold_left;
	bool gate_open;
	float gate_env_att, gate_env_rel, gate_open_coef, gate_close_coef;
	size_t gate_hold;

	/* compressor */
	float comp_env; /* mean square */
	float comp_att, comp_rel;
	float comp_mix; /* 0 = off, 1 = on; glides, so switching does not click */

	/* automatic level: speech level estimate (dB) and applied gain */
	float agc_ms;       /* short-term mean square */
	float agc_level_db; /* slow estimate of the speech level */
	float agc_gain;     /* linear, smoothed; glides back to 1 when off */
	float agc_floor_db; /* background noise: follows the quietest moments */
	size_t agc_count;
	int agc_warmup; /* ms until the measurement has settled after a start */
	float agc_ms_coef, agc_up, agc_down, agc_fast, agc_gain_coef;

	/* limiter */
	float delay[EN_DYN_MAX_LOOKAHEAD];
	size_t lookahead;
	size_t pos;
	float lim_gain;
	float lim_att, lim_rel;
};

void en_dyn_default_settings(struct en_dyn_settings *s);

/* Sets everything up for a sample rate (clears the state). */
void en_dyn_init(struct en_dyn *d, double sample_rate);

/* Takes new settings; keeps the running state. */
void en_dyn_configure(struct en_dyn *d, const struct en_dyn_settings *s);

void en_dyn_reset(struct en_dyn *d);

size_t en_dyn_latency(const struct en_dyn *d);

/* Processes samples in place. */
void en_dyn_process(struct en_dyn *d, float *samples, size_t frames);

/* Compressor curve (soft knee), exposed for tests: gain change in dB for an
 * input level in dB. */
float en_dyn_comp_gain_db(float level_db, float threshold_db, float ratio);

/* Gain the automatic level applies right now, in dB (for the display). */
float en_dyn_agc_gain_db(const struct en_dyn *d);

#define EN_DYN_AGC_MAX_BOOST_DB 20.0f
#define EN_DYN_AGC_MAX_CUT_DB 15.0f
#define EN_DYN_AGC_FLOOR_DB -55.0f /* quieter than this is a pause, not speech */
#define EN_DYN_AGC_ABOVE_NOISE_DB 9.0f /* speech stands out this much from the background */
#define EN_DYN_AGC_WARMUP_MS 150
#define EN_DYN_AGC_FLOOR_RISE_DB 0.01f /* per ms: how fast the noise estimate creeps up */

#ifdef __cplusplus
}
#endif
