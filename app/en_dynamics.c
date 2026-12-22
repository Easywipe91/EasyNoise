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

#include "en_dynamics.h"

#include <math.h>
#include <string.h>

#define KNEE_DB 6.0f

static float clampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

/* One pole smoothing coefficient for a time constant in milliseconds. */
static float coef(double rate, double ms)
{
	return (float)(1.0 - exp(-1.0 / (rate * ms * 0.001)));
}

void en_dyn_default_settings(struct en_dyn_settings *s)
{
	memset(s, 0, sizeof(*s));
	s->gate = false;
	s->gate_threshold_db = -50.0f;
	s->comp = false;
	s->comp_threshold_db = -24.0f;
	s->comp_ratio = 3.0f;
	s->comp_makeup_db = 6.0f;
	s->limiter = true;
	s->agc = false;
	s->agc_target_db = -18.0f;
}

void en_dyn_reset(struct en_dyn *d)
{
	d->gate_env = 0.0f;
	d->gate_gain = d->s.gate ? 0.0f : 1.0f;
	d->gate_hold_left = 0;
	d->gate_open = false;
	d->comp_env = 0.0f;
	d->comp_mix = d->s.comp && !d->s.agc ? 1.0f : 0.0f;
	d->agc_ms = 0.0f;
	d->agc_level_db = d->s.agc_target_db;
	d->agc_gain = 1.0f;
	d->agc_floor_db = 0.0f;
	d->agc_warmup = EN_DYN_AGC_WARMUP_MS;
	d->agc_count = 0;
	memset(d->delay, 0, sizeof(d->delay));
	d->pos = 0;
	d->lim_gain = 1.0f;
}

void en_dyn_init(struct en_dyn *d, double sample_rate)
{
	memset(d, 0, sizeof(*d));
	d->rate = sample_rate > 1000.0 ? sample_rate : 48000.0;
	en_dyn_default_settings(&d->s);

	d->gate_env_att = coef(d->rate, 0.5);
	d->gate_env_rel = coef(d->rate, 40.0);
	d->gate_open_coef = coef(d->rate, 2.0);
	d->gate_close_coef = coef(d->rate, 60.0);
	d->gate_hold = (size_t)(d->rate * 0.2);

	d->comp_att = coef(d->rate, 8.0);
	d->comp_rel = coef(d->rate, 150.0);

	/* Automatic level: the speech level is followed slowly (quieter: ~3 s,
	 * louder: ~0.6 s, much louder: ~60 ms), only while someone talks. */
	d->agc_ms_coef = coef(d->rate, 20.0);
	d->agc_up = coef(1000.0, 600.0);
	d->agc_down = coef(1000.0, 3000.0);
	d->agc_fast = coef(1000.0, 60.0);
	d->agc_gain_coef = coef(d->rate, 30.0);

	size_t la = (size_t)(d->rate * EN_DYN_LOOKAHEAD_MS * 0.001 + 0.5);
	if (la < 1)
		la = 1;
	if (la > EN_DYN_MAX_LOOKAHEAD)
		la = EN_DYN_MAX_LOOKAHEAD;
	d->lookahead = la;
	/* Reach the needed gain within the look-ahead time. */
	d->lim_att = coef(d->rate, EN_DYN_LOOKAHEAD_MS / 4.0);
	d->lim_rel = coef(d->rate, 80.0);

	en_dyn_reset(d);
}

void en_dyn_configure(struct en_dyn *d, const struct en_dyn_settings *s)
{
	struct en_dyn_settings n = *s;
	n.gate_threshold_db = clampf(n.gate_threshold_db == n.gate_threshold_db ? n.gate_threshold_db : -50.0f, -80.0f, -10.0f);
	n.comp_threshold_db = clampf(n.comp_threshold_db == n.comp_threshold_db ? n.comp_threshold_db : -24.0f, -50.0f, 0.0f);
	n.comp_ratio = clampf(n.comp_ratio == n.comp_ratio ? n.comp_ratio : 3.0f, 1.0f, 20.0f);
	n.comp_makeup_db = clampf(n.comp_makeup_db == n.comp_makeup_db ? n.comp_makeup_db : 0.0f, 0.0f, 24.0f);
	n.agc_target_db = clampf(n.agc_target_db == n.agc_target_db ? n.agc_target_db : -18.0f, -30.0f, -10.0f);
	if (!d->s.agc && n.agc) {
		/* Starts neutral and finds the level from the first words. */
		d->agc_level_db = n.agc_target_db;
		d->agc_ms = 0.0f;
		d->agc_floor_db = 0.0f;
		d->agc_warmup = EN_DYN_AGC_WARMUP_MS;
		d->agc_count = 0;
	}
	if (!d->s.gate && n.gate) {
		/* Starts closed; opens within milliseconds when someone talks. */
		d->gate_open = false;
		d->gate_hold_left = 0;
	}
	d->s = n;
}

size_t en_dyn_latency(const struct en_dyn *d)
{
	return d->lookahead;
}

float en_dyn_comp_gain_db(float level_db, float threshold_db, float ratio)
{
	const float slope = 1.0f / ratio - 1.0f; /* <= 0 */
	const float over = level_db - threshold_db;
	if (over <= -KNEE_DB * 0.5f)
		return 0.0f;
	if (over < KNEE_DB * 0.5f) {
		const float x = over + KNEE_DB * 0.5f;
		return slope * x * x / (2.0f * KNEE_DB);
	}
	return slope * over;
}

float en_dyn_agc_gain_db(const struct en_dyn *d)
{
	return d->s.agc ? 20.0f * log10f(d->agc_gain + 1e-12f) : 0.0f;
}

void en_dyn_process(struct en_dyn *d, float *samples, size_t frames)
{
	const struct en_dyn_settings *s = &d->s;
	const float gate_open_level = powf(10.0f, s->gate_threshold_db / 20.0f);
	const float gate_close_level = gate_open_level * 0.5f; /* 6 dB hysteresis */
	const float makeup = powf(10.0f, s->comp_makeup_db / 20.0f);
	const float ceiling = powf(10.0f, (float)EN_DYN_LIMIT_DB / 20.0f);
	const size_t la = d->lookahead;

	for (size_t i = 0; i < frames; i++) {
		float x = samples[i];
		if (!(x == x))
			x = 0.0f;
		x = clampf(x, -8.0f, 8.0f);
		const float ax = fabsf(x);

		/* Noise gate */
		if (s->gate) {
			d->gate_env += (ax - d->gate_env) * (ax > d->gate_env ? d->gate_env_att : d->gate_env_rel);
			if (d->gate_env >= gate_open_level) {
				d->gate_open = true;
				d->gate_hold_left = d->gate_hold;
			} else if (d->gate_env < gate_close_level) {
				if (d->gate_hold_left > 0)
					d->gate_hold_left--;
				else
					d->gate_open = false;
			}
			const float target = d->gate_open ? 1.0f : 0.0f;
			d->gate_gain += (target - d->gate_gain) * (d->gate_open ? d->gate_open_coef : d->gate_close_coef);
		} else {
			d->gate_gain += (1.0f - d->gate_gain) * d->gate_open_coef;
		}
		x *= d->gate_gain;

		/* Automatic level: measures every 1 ms, adjusts the gain smoothly. */
		if (s->agc) {
			d->agc_ms += (x * x - d->agc_ms) * d->agc_ms_coef;
			if (++d->agc_count >= (size_t)(d->rate / 1000.0)) {
				d->agc_count = 0;
				const float now_db = 10.0f * log10f(d->agc_ms + 1e-12f);
				/* The background noise is what is left between the
				 * syllables: down at once, up only slowly. Steady
				 * noise therefore never counts as speech. */
				if (d->agc_warmup > 0)
					d->agc_warmup--;
				else if (now_db < d->agc_floor_db)
					d->agc_floor_db = fmaxf(now_db, EN_DYN_AGC_FLOOR_DB - EN_DYN_AGC_ABOVE_NOISE_DB);
				else
					d->agc_floor_db += EN_DYN_AGC_FLOOR_RISE_DB;
				if (now_db > EN_DYN_AGC_FLOOR_DB && now_db > d->agc_floor_db + EN_DYN_AGC_ABOVE_NOISE_DB) {
					const float diff = now_db - d->agc_level_db;
					const float c = diff > 10.0f ? d->agc_fast : (diff > 0.0f ? d->agc_up : d->agc_down);
					d->agc_level_db += diff * c;
				}
				/* In pauses the gain stays where it is, so noise is
				 * not pulled up. */
			}
			const float gain_db = clampf(s->agc_target_db - d->agc_level_db, -EN_DYN_AGC_MAX_CUT_DB,
						     EN_DYN_AGC_MAX_BOOST_DB);
			const float target = powf(10.0f, gain_db / 20.0f);
			d->agc_gain += (target - d->agc_gain) * d->agc_gain_coef;
		} else if (d->agc_gain != 1.0f) {
			/* Just switched off: glide back instead of jumping. */
			d->agc_gain += (1.0f - d->agc_gain) * d->agc_gain_coef;
			if (fabsf(d->agc_gain - 1.0f) < 1e-4f)
				d->agc_gain = 1.0f;
		}
		x *= d->agc_gain;

		/* Compressor (never together with the automatic level) */
		const float comp_target = s->comp && !s->agc ? 1.0f : 0.0f;
		if (d->comp_mix != comp_target) {
			d->comp_mix += (comp_target - d->comp_mix) * d->agc_gain_coef;
			if (fabsf(comp_target - d->comp_mix) < 1e-4f)
				d->comp_mix = comp_target;
		}
		if (d->comp_mix > 0.0f) {
			const float sq = x * x;
			d->comp_env += (sq - d->comp_env) * (sq > d->comp_env ? d->comp_att : d->comp_rel);
			const float level_db = 10.0f * log10f(d->comp_env + 1e-12f);
			const float gain_db = en_dyn_comp_gain_db(level_db, s->comp_threshold_db, s->comp_ratio);
			const float gain = powf(10.0f, gain_db / 20.0f) * makeup;
			x *= 1.0f + (gain - 1.0f) * d->comp_mix;
		} else {
			d->comp_env = 0.0f;
		}

		/* Limiter with look-ahead: the gain is lowered before the peak
		 * leaves the delay line. */
		const float delayed = d->delay[d->pos];
		d->delay[d->pos] = x;
		d->pos = (d->pos + 1) % la;

		float out = delayed;
		if (s->limiter) {
			float peak = 0.0f;
			for (size_t k = 0; k < la; k++) {
				const float a = fabsf(d->delay[k]);
				if (a > peak)
					peak = a;
			}
			const float target = peak > ceiling ? ceiling / peak : 1.0f;
			d->lim_gain += (target - d->lim_gain) * (target < d->lim_gain ? d->lim_att : d->lim_rel);
			out = delayed * d->lim_gain;
			/* Whatever is left over is clipped hard at the ceiling. */
			out = clampf(out, -ceiling, ceiling);
		} else {
			d->lim_gain = 1.0f;
		}
		samples[i] = out;
	}
}
