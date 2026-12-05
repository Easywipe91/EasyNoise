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

/* Voice changer: pitch shift plus one effect (robot, radio, hall, echo).
 * Mono, one instance per stream, independent of Windows (testable). */

#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum en_vfx_effect {
	EN_VFX_NONE,
	EN_VFX_ROBOT,
	EN_VFX_RADIO,
	EN_VFX_HALL,
	EN_VFX_ECHO,
	EN_VFX_VOCODER, /* robot singing voice; the pitch sets the carrier note */
	EN_VFX_CHOIR,   /* several slightly different copies, like a group */
	EN_VFX_GHOST,   /* breathy, wobbling, far away */
	EN_VFX_EFFECT_COUNT,
};

#define EN_VFX_PITCH_RANGE 12 /* semitones up and down */

struct en_vfx_settings {
	bool enabled;
	int pitch;  /* semitones, -12..+12 */
	int effect; /* enum en_vfx_effect */
};

#define EN_VFX_COMBS 4
#define EN_VFX_BANDS 16
#define EN_VFX_CHORUS_TAPS 3
#define EN_VFX_ALLPASSES 2

struct en_vfx {
	struct en_vfx_settings s;
	double rate;
	float mix; /* 0 = untouched, 1 = changed voice; fades on switching */

	/* pitch shifter: delay line read by two moving taps with crossfade */
	float *pbuf;
	size_t plen;  /* power of two */
	size_t pwrite;
	double phase; /* 0..1 position within the window */
	double window; /* samples */
	float pitch_ratio; /* smoothed */

	/* robot */
	double ring_phase;
	float *comb;
	size_t comb_len, comb_pos;

	/* radio */
	float hp1[2], hp2[2], lp1[2], lp2[2]; /* biquad states */
	float hp_b[3], hp_a[2], lp_b[3], lp_a[2];

	/* hall */
	float *rev_comb[EN_VFX_COMBS];
	size_t rev_comb_len[EN_VFX_COMBS], rev_comb_pos[EN_VFX_COMBS];
	float rev_comb_lp[EN_VFX_COMBS];
	float *rev_ap[EN_VFX_ALLPASSES];
	size_t rev_ap_len[EN_VFX_ALLPASSES], rev_ap_pos[EN_VFX_ALLPASSES];

	/* echo */
	float *echo;
	size_t echo_len, echo_pos;

	/* vocoder: band filters for voice and carrier, band envelopes */
	float voc_b[EN_VFX_BANDS][3], voc_a[EN_VFX_BANDS][2];
	float voc_mod[EN_VFX_BANDS][2][2]; /* two cascaded filters per band */
	float voc_car[EN_VFX_BANDS][2][2];
	float voc_env[EN_VFX_BANDS];
	float voc_env_att, voc_env_rel;
	double saw1, saw2; /* carrier phases */
	float voc_hp_b[3], voc_hp_a[2], voc_hp[2]; /* hiss from the voice (s, t, f) */

	/* choir and ghost: modulated delay line */
	float *mod;
	size_t mod_len, mod_pos;
	double lfo[EN_VFX_CHORUS_TAPS + 1];

	/* ghost */
	unsigned noise;
	float ghost_env;
	float ghost_hp[2], ghost_hp_b[3], ghost_hp_a[2];
	float ghost_bp[2], ghost_bp_b[3], ghost_bp_a[2];
};

void en_vfx_default_settings(struct en_vfx_settings *s);

/* Allocates the buffers for a sample rate. false on failure. */
bool en_vfx_init(struct en_vfx *v, double sample_rate);
void en_vfx_free(struct en_vfx *v);

void en_vfx_configure(struct en_vfx *v, const struct en_vfx_settings *s);
void en_vfx_reset(struct en_vfx *v);

/* In place. */
void en_vfx_process(struct en_vfx *v, float *samples, size_t frames);

#ifdef __cplusplus
}
#endif
