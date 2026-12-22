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

#include "en_voicefx.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PI 3.14159265358979323846
#define PITCH_WINDOW_MS 40.0
#define ROBOT_HZ 55.0
#define ECHO_MS 280.0
#define FADE_MS 30.0
#define VOCODER_HZ 98.0 /* carrier note at pitch 0 (G2) */
#define MOD_MS 60.0

static float coef_ms(double rate, double ms)
{
	return (float)(1.0 - exp(-1.0 / (rate * ms * 0.001)));
}

static float clampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

void en_vfx_default_settings(struct en_vfx_settings *s)
{
	s->enabled = false;
	s->pitch = -4;
	s->effect = EN_VFX_NONE;
}

/* RBJ biquad, direct form 1 states in st[0..1] = x history, kept simple as
 * transposed direct form II: st[0], st[1]. */
static float biquad(float x, const float *b, const float *a, float *st)
{
	const float y = b[0] * x + st[0];
	st[0] = b[1] * x - a[0] * y + st[1];
	st[1] = b[2] * x - a[1] * y;
	return y;
}

static void design(double rate, double hz, bool high, float *b, float *a)
{
	const double w = 2.0 * PI * hz / rate;
	const double alpha = sin(w) / (2.0 * 0.7071);
	const double c = cos(w);
	const double a0 = 1.0 + alpha;
	if (high) {
		b[0] = (float)((1.0 + c) / 2.0 / a0);
		b[1] = (float)(-(1.0 + c) / a0);
		b[2] = b[0];
	} else {
		b[0] = (float)((1.0 - c) / 2.0 / a0);
		b[1] = (float)((1.0 - c) / a0);
		b[2] = b[0];
	}
	a[0] = (float)(-2.0 * c / a0);
	a[1] = (float)((1.0 - alpha) / a0);
}

static void design_bandpass(double rate, double hz, double q, float *b, float *a)
{
	const double w = 2.0 * PI * hz / rate;
	const double alpha = sin(w) / (2.0 * q);
	const double a0 = 1.0 + alpha;
	b[0] = (float)(alpha / a0);
	b[1] = 0.0f;
	b[2] = (float)(-alpha / a0);
	a[0] = (float)(-2.0 * cos(w) / a0);
	a[1] = (float)((1.0 - alpha) / a0);
}

void en_vfx_free(struct en_vfx *v)
{
	free(v->mod);
	free(v->pbuf);
	free(v->comb);
	free(v->echo);
	for (int i = 0; i < EN_VFX_COMBS; i++)
		free(v->rev_comb[i]);
	for (int i = 0; i < EN_VFX_ALLPASSES; i++)
		free(v->rev_ap[i]);
	memset(v, 0, sizeof(*v));
}

bool en_vfx_init(struct en_vfx *v, double sample_rate)
{
	memset(v, 0, sizeof(*v));
	v->rate = sample_rate > 1000.0 ? sample_rate : 48000.0;
	en_vfx_default_settings(&v->s);

	v->window = v->rate * PITCH_WINDOW_MS * 0.001;
	v->plen = 1;
	while (v->plen < (size_t)(v->window * 3.0) + 4)
		v->plen <<= 1;
	v->pbuf = calloc(v->plen, sizeof(float));

	v->comb_len = (size_t)(v->rate * 0.0045) + 1;
	v->comb = calloc(v->comb_len, sizeof(float));

	design(v->rate, 450.0, true, v->hp_b, v->hp_a);
	design(v->rate, 3000.0, false, v->lp_b, v->lp_a);

	/* Freeverb-like tunings (in ms, scaled to the rate). */
	static const double comb_ms[EN_VFX_COMBS] = {29.7, 37.1, 41.1, 43.7};
	static const double ap_ms[EN_VFX_ALLPASSES] = {5.0, 1.7};
	bool ok = v->pbuf && v->comb;
	for (int i = 0; i < EN_VFX_COMBS; i++) {
		v->rev_comb_len[i] = (size_t)(v->rate * comb_ms[i] * 0.001) + 1;
		v->rev_comb[i] = calloc(v->rev_comb_len[i], sizeof(float));
		ok = ok && v->rev_comb[i];
	}
	for (int i = 0; i < EN_VFX_ALLPASSES; i++) {
		v->rev_ap_len[i] = (size_t)(v->rate * ap_ms[i] * 0.001) + 1;
		v->rev_ap[i] = calloc(v->rev_ap_len[i], sizeof(float));
		ok = ok && v->rev_ap[i];
	}
	v->echo_len = (size_t)(v->rate * ECHO_MS * 0.001) + 1;
	v->echo = calloc(v->echo_len, sizeof(float));
	ok = ok && v->echo;
	v->mod_len = (size_t)(v->rate * MOD_MS * 0.001) + 4;
	v->mod = calloc(v->mod_len, sizeof(float));
	ok = ok && v->mod;

	/* Vocoder bands, logarithmically spaced 120 Hz .. 7 kHz. */
	for (int i = 0; i < EN_VFX_BANDS; i++) {
		double hz = 120.0 * pow(7000.0 / 120.0, (double)i / (EN_VFX_BANDS - 1));
		if (hz > v->rate * 0.45)
			hz = v->rate * 0.45;
		design_bandpass(v->rate, hz, 5.0, v->voc_b[i], v->voc_a[i]);
	}
	v->voc_env_att = coef_ms(v->rate, 4.0);
	v->voc_env_rel = coef_ms(v->rate, 30.0);
	design(v->rate, 5000.0, true, v->voc_hp_b, v->voc_hp_a);
	design(v->rate, 250.0, true, v->ghost_hp_b, v->ghost_hp_a);
	design_bandpass(v->rate, 2500.0, 0.7, v->ghost_bp_b, v->ghost_bp_a);
	if (!ok) {
		en_vfx_free(v);
		return false;
	}
	en_vfx_reset(v);
	return true;
}

/* Clears what the effects remember (echo, hall, chorus, filters). */
static void reset_effects(struct en_vfx *v)
{
	v->ring_phase = 0.0;
	memset(v->comb, 0, v->comb_len * sizeof(float));
	v->comb_pos = 0;
	memset(v->hp1, 0, sizeof(v->hp1));
	memset(v->hp2, 0, sizeof(v->hp2));
	memset(v->lp1, 0, sizeof(v->lp1));
	memset(v->lp2, 0, sizeof(v->lp2));
	for (int i = 0; i < EN_VFX_COMBS; i++) {
		memset(v->rev_comb[i], 0, v->rev_comb_len[i] * sizeof(float));
		v->rev_comb_pos[i] = 0;
		v->rev_comb_lp[i] = 0.0f;
	}
	for (int i = 0; i < EN_VFX_ALLPASSES; i++) {
		memset(v->rev_ap[i], 0, v->rev_ap_len[i] * sizeof(float));
		v->rev_ap_pos[i] = 0;
	}
	memset(v->echo, 0, v->echo_len * sizeof(float));
	v->echo_pos = 0;
	memset(v->voc_mod, 0, sizeof(v->voc_mod));
	memset(v->voc_car, 0, sizeof(v->voc_car));
	memset(v->voc_env, 0, sizeof(v->voc_env));
	memset(v->voc_hp, 0, sizeof(v->voc_hp));
	v->saw1 = v->saw2 = 0.0;
	memset(v->mod, 0, v->mod_len * sizeof(float));
	v->mod_pos = 0;
	for (int i = 0; i <= EN_VFX_CHORUS_TAPS; i++)
		v->lfo[i] = 0.29 * i;
	v->noise = 22222u;
	v->ghost_env = 0.0f;
	memset(v->ghost_hp, 0, sizeof(v->ghost_hp));
	memset(v->ghost_bp, 0, sizeof(v->ghost_bp));
}

void en_vfx_reset(struct en_vfx *v)
{
	if (!v->pbuf)
		return;
	memset(v->pbuf, 0, v->plen * sizeof(float));
	v->pwrite = 0;
	v->phase = 0.0;
	v->pitch_ratio = powf(2.0f, (float)v->s.pitch / 12.0f);
	reset_effects(v);
	v->mix = v->s.enabled ? 1.0f : 0.0f;
}

void en_vfx_configure(struct en_vfx *v, const struct en_vfx_settings *s)
{
	struct en_vfx_settings n = *s;
	if (n.pitch < -EN_VFX_PITCH_RANGE)
		n.pitch = -EN_VFX_PITCH_RANGE;
	if (n.pitch > EN_VFX_PITCH_RANGE)
		n.pitch = EN_VFX_PITCH_RANGE;
	if (n.effect < 0 || n.effect >= EN_VFX_EFFECT_COUNT)
		n.effect = EN_VFX_NONE;
	/* Another effect starts fresh, without the tail of its last use. */
	if (v->pbuf && n.effect != v->s.effect)
		reset_effects(v);
	v->s = n;
}

/* Linear interpolation from the pitch delay line, "delay" samples back. */
static float tap(const struct en_vfx *v, double delay)
{
	const double pos = (double)v->pwrite - delay;
	const double fl = floor(pos);
	const float frac = (float)(pos - fl);
	const size_t mask = v->plen - 1;
	const size_t i0 = (size_t)((long long)fl & (long long)mask);
	const size_t i1 = (i0 + 1) & mask;
	return v->pbuf[i0] + (v->pbuf[i1] - v->pbuf[i0]) * frac;
}

/* Two read taps sweep through a window at a speed set by the ratio; each is
 * faded with a sine-squared curve, the two curves add up to one. */
static float pitch_shift(struct en_vfx *v, float x)
{
	v->pbuf[v->pwrite] = x;
	const float target = powf(2.0f, (float)v->s.pitch / 12.0f);
	v->pitch_ratio += (target - v->pitch_ratio) * 0.001f;
	const double ratio = v->pitch_ratio;
	float out;
	if (fabs(ratio - 1.0) < 1e-4) {
		out = x;
	} else {
		/* delay grows (ratio < 1) or shrinks (ratio > 1) over a window */
		v->phase += (1.0 - ratio) / v->window;
		v->phase -= floor(v->phase);
		const double p1 = v->phase;
		const double p2 = p1 + 0.5 - floor(p1 + 0.5);
		const double d1 = 1.0 + p1 * v->window;
		const double d2 = 1.0 + p2 * v->window;
		const float g1 = (float)sin(PI * p1);
		const float g2 = (float)sin(PI * p2);
		out = tap(v, d1) * g1 * g1 + tap(v, d2) * g2 * g2;
	}
	v->pwrite = (v->pwrite + 1) & (v->plen - 1);
	return out;
}

static float robot(struct en_vfx *v, float x)
{
	/* ring modulation plus a short metallic comb */
	const float ring = x * (float)sin(2.0 * PI * v->ring_phase);
	v->ring_phase += ROBOT_HZ / v->rate;
	v->ring_phase -= floor(v->ring_phase);
	const float delayed = v->comb[v->comb_pos];
	const float y = ring * 1.4f + delayed * 0.55f;
	v->comb[v->comb_pos] = y;
	v->comb_pos = (v->comb_pos + 1) % v->comb_len;
	return y * 0.7f;
}

static float radio(struct en_vfx *v, float x)
{
	float y = biquad(x, v->hp_b, v->hp_a, v->hp1);
	y = biquad(y, v->hp_b, v->hp_a, v->hp2);
	y = biquad(y, v->lp_b, v->lp_a, v->lp1);
	y = biquad(y, v->lp_b, v->lp_a, v->lp2);
	/* a bit of overdrive */
	return tanhf(y * 5.0f) * 0.35f;
}

static float hall(struct en_vfx *v, float x)
{
	float sum = 0.0f;
	for (int i = 0; i < EN_VFX_COMBS; i++) {
		float *buf = v->rev_comb[i];
		const size_t p = v->rev_comb_pos[i];
		const float out = buf[p];
		v->rev_comb_lp[i] = out * 0.6f + v->rev_comb_lp[i] * 0.4f; /* damping */
		buf[p] = x + v->rev_comb_lp[i] * 0.82f;
		v->rev_comb_pos[i] = (p + 1) % v->rev_comb_len[i];
		sum += out;
	}
	float y = sum * 0.25f;
	for (int i = 0; i < EN_VFX_ALLPASSES; i++) {
		float *buf = v->rev_ap[i];
		const size_t p = v->rev_ap_pos[i];
		const float b = buf[p];
		const float o = -y + b;
		buf[p] = y + b * 0.5f;
		v->rev_ap_pos[i] = (p + 1) % v->rev_ap_len[i];
		y = o;
	}
	return x * 0.75f + y * 0.6f;
}

/* Channel vocoder: the voice's band levels shape a buzzing carrier chord. */
static float vocoder(struct en_vfx *v, float x)
{
	const double f1 = VOCODER_HZ * pow(2.0, (double)v->s.pitch / 12.0);
	const double f2 = f1 * 1.4983; /* a fifth above */
	v->saw1 += f1 / v->rate;
	v->saw1 -= floor(v->saw1);
	v->saw2 += f2 / v->rate;
	v->saw2 -= floor(v->saw2);
	const float carrier = (float)(2.0 * v->saw1 - 1.0) * 0.6f + (float)(2.0 * v->saw2 - 1.0) * 0.4f;

	float out = 0.0f;
	for (int i = 0; i < EN_VFX_BANDS; i++) {
		float m = biquad(x, v->voc_b[i], v->voc_a[i], v->voc_mod[i][0]);
		m = biquad(m, v->voc_b[i], v->voc_a[i], v->voc_mod[i][1]);
		const float level = fabsf(m);
		v->voc_env[i] += (level - v->voc_env[i]) * (level > v->voc_env[i] ? v->voc_env_att : v->voc_env_rel);
		float c = biquad(carrier, v->voc_b[i], v->voc_a[i], v->voc_car[i][0]);
		c = biquad(c, v->voc_b[i], v->voc_a[i], v->voc_car[i][1]);
		out += c * v->voc_env[i];
	}
	/* hiss sounds (s, f, t) straight from the voice keep it understandable */
	const float hiss = biquad(x, v->voc_hp_b, v->voc_hp_a, v->voc_hp);
	return out * 9.0f + hiss * 0.5f;
}

static float mod_read(const struct en_vfx *v, double delay)
{
	double pos = (double)v->mod_pos - delay;
	while (pos < 0.0)
		pos += (double)v->mod_len;
	const size_t i0 = (size_t)pos % v->mod_len;
	const size_t i1 = (i0 + 1) % v->mod_len;
	const float frac = (float)(pos - floor(pos));
	return v->mod[i0] + (v->mod[i1] - v->mod[i0]) * frac;
}

/* Chorus with three voices, each with its own slow drift in time and pitch. */
static float choir(struct en_vfx *v, float x)
{
	static const double base_ms[EN_VFX_CHORUS_TAPS] = {14.0, 23.0, 33.0};
	static const double depth_ms[EN_VFX_CHORUS_TAPS] = {5.0, 7.0, 6.0};
	static const double rate_hz[EN_VFX_CHORUS_TAPS] = {0.43, 0.31, 0.57};
	v->mod[v->mod_pos] = x;
	float sum = x * 0.6f;
	for (int t = 0; t < EN_VFX_CHORUS_TAPS; t++) {
		v->lfo[t] += rate_hz[t] / v->rate;
		v->lfo[t] -= floor(v->lfo[t]);
		const double ms = base_ms[t] + depth_ms[t] * sin(2.0 * PI * v->lfo[t]);
		sum += mod_read(v, ms * 0.001 * v->rate) * 0.5f;
	}
	v->mod_pos = (v->mod_pos + 1) % v->mod_len;
	return sum * 0.75f;
}

/* Thin, wobbling voice with breath noise that follows the speech, far away
 * in a hall. */
static float ghost(struct en_vfx *v, float x)
{
	const float thin = biquad(x, v->ghost_hp_b, v->ghost_hp_a, v->ghost_hp);
	v->mod[v->mod_pos] = thin;
	v->lfo[EN_VFX_CHORUS_TAPS] += 0.7 / v->rate;
	v->lfo[EN_VFX_CHORUS_TAPS] -= floor(v->lfo[EN_VFX_CHORUS_TAPS]);
	const double ms = 12.0 + 6.0 * sin(2.0 * PI * v->lfo[EN_VFX_CHORUS_TAPS]);
	const float wobble = mod_read(v, ms * 0.001 * v->rate);
	v->mod_pos = (v->mod_pos + 1) % v->mod_len;

	const float a = fabsf(x);
	v->ghost_env += (a - v->ghost_env) * (a > v->ghost_env ? 0.01f : 0.0005f);
	v->noise = v->noise * 1664525u + 1013904223u;
	const float white = (float)((v->noise >> 9) & 0xffff) / 32768.0f - 1.0f;
	const float breath = biquad(white, v->ghost_bp_b, v->ghost_bp_a, v->ghost_bp) * v->ghost_env * 2.5f;

	const float dry = wobble * 0.7f + breath;
	const float wet = hall(v, dry);
	return wet * 0.9f;
}

static float echo(struct en_vfx *v, float x)
{
	const float delayed = v->echo[v->echo_pos];
	v->echo[v->echo_pos] = x + delayed * 0.38f;
	v->echo_pos = (v->echo_pos + 1) % v->echo_len;
	return x * 0.85f + delayed * 0.5f;
}

void en_vfx_process(struct en_vfx *v, float *samples, size_t frames)
{
	if (!v->pbuf)
		return;
	const float target = v->s.enabled ? 1.0f : 0.0f;
	const float step = 1.0f / (float)(v->rate * FADE_MS * 0.001);
	if (target == 0.0f && v->mix == 0.0f)
		return; /* off: untouched */

	for (size_t i = 0; i < frames; i++) {
		float x = samples[i];
		if (!(x == x))
			x = 0.0f;
		x = clampf(x, -4.0f, 4.0f);

		/* The vocoder makes its own note from the pitch setting. */
		float y = v->s.effect == EN_VFX_VOCODER ? x : pitch_shift(v, x);
		switch (v->s.effect) {
		case EN_VFX_VOCODER:
			y = vocoder(v, y);
			break;
		case EN_VFX_CHOIR:
			y = choir(v, y);
			break;
		case EN_VFX_GHOST:
			y = ghost(v, y);
			break;
		case EN_VFX_ROBOT:
			y = robot(v, y);
			break;
		case EN_VFX_RADIO:
			y = radio(v, y);
			break;
		case EN_VFX_HALL:
			y = hall(v, y);
			break;
		case EN_VFX_ECHO:
			y = echo(v, y);
			break;
		default:
			break;
		}
		if (!(y == y) || y > 8.0f || y < -8.0f) {
			en_vfx_reset(v); /* never let a state run away */
			y = 0.0f;
		}

		if (v->mix != target)
			v->mix = target > v->mix ? fminf(target, v->mix + step) : fmaxf(target, v->mix - step);
		samples[i] = x + (y - x) * v->mix;
	}
	if (target == 0.0f && v->mix == 0.0f)
		en_vfx_reset(v); /* fresh start next time */
}
