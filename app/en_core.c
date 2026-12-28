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

#include "en_core.h"

#include "../src/easynoise-df.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
typedef SRWLOCK en_lock_t;
#define en_lock_init(l) InitializeSRWLock(l)
#define en_lock_destroy(l) ((void)(l))
#define en_lock_acquire(l) AcquireSRWLockExclusive(l)
#define en_lock_release(l) ReleaseSRWLockExclusive(l)
#else
#include <pthread.h>
typedef pthread_mutex_t en_lock_t;
#define en_lock_init(l) pthread_mutex_init(l, NULL)
#define en_lock_destroy(l) pthread_mutex_destroy(l)
#define en_lock_acquire(l) pthread_mutex_lock(l)
#define en_lock_release(l) pthread_mutex_unlock(l)
#endif

/* Ring buffer capacity in seconds. Only needs to absorb hiccups. */
#define EN_RING_SECONDS 1

/* The buffer must hold at least this many model frames before playback
 * starts; that fill level (kept between the two limits) is what it then tries
 * to hold. Together with the model's own 30 ms this is the delay the user
 * hears. */
#define EN_MIN_HOPS 3
#define EN_MAX_HOPS 5
/* The same in the low latency mode: less safety against hiccups. */
#define EN_LOW_MIN_HOPS 2
#define EN_LOW_MAX_HOPS 3
/* Fill level error (in samples) that is tolerated without any speed
 * correction, so equal clocks give bit-exact audio. */
#define EN_DEADBAND 100.0
/* Speed change per sample of fill level error, and its upper limit (0.5 % is
 * far below what is audible as a pitch change). */
#define EN_DRIFT_GAIN 4e-6
#define EN_DRIFT_MAX 0.005
/* Time constant of the fill level measurement in seconds: ignores the
 * ripple caused by the frame size. */
#define EN_FILL_SMOOTHING_SECONDS 1.0
/* After playback starts, the buffer first reads at the plain speed for this
 * long and takes its average fill level as the level to hold. */
#define EN_SETTLE_SECONDS 1.0

/* One reader of the output buffer: the output device, or the monitor
 * (headphones). Each follows its own device clock. */
struct en_reader {
	bool active;
	size_t rd;
	size_t count;
	double frac;          /* fractional read position, 0 <= frac < 1 */
	float prev;           /* the sample read before rd, for interpolation */
	double fill_setpoint; /* fill level to hold, in samples; 0 while settling */
	double settle_sum;
	size_t settle_left;   /* samples still to play before the level is fixed */
	size_t settle_n;
	double fill_avg;      /* smoothed fill level */
	bool primed;
	uint64_t underruns;
};

#define EN_READERS 2 /* 0: output device, 1: monitor */

struct en_core {
	/* Engine and processing state: only touched by the push() thread
	 * (and by create/reset/free when nothing else runs). */
	en_df_t *df;
	size_t hop;
	size_t rate;
	size_t delay;
	float *in_frame;  /* hop samples collected from the microphone */
	size_t in_fill;
	float *out_frame; /* hop samples from the engine */
	float *dry_delay; /* the dry signal delayed like the engine does it */
	size_t dry_pos;
	float *dry_frame;
	float mix;        /* 1 = filtered, 0 = dry; crossfaded once per frame */
	struct en_eq eq;
	struct en_vfx vfx;
	struct en_dyn dyn;
	float mute_gain;  /* 1 = audible, 0 = muted; ramps per sample */
	float *bleep_env; /* hop samples: 0 = voice, 1 = censor tone */
	float bleep_gain;
	size_t bleep_tail; /* samples the tone goes on after its release */
	double bleep_phase;
	struct en_core_params applied;
	bool applied_valid;
	float in_peak_local;
	float out_peak_local;
	uint64_t engine_errors_local;

	/* Parameters and statistics shared with other threads. */
	en_lock_t params_lock;
	struct en_core_params params;
	bool params_changed;
	float in_peak;
	float out_peak;
	uint64_t engine_errors;

	/* Recording of the raw microphone (guarded by params_lock). */
	float *rec_buf;
	size_t rec_cap;
	size_t rec_len;
	bool rec_active;

	/* Ring buffer between push() and the pull()s. */
	en_lock_t ring_lock;
	float *ring;
	size_t ring_cap;
	size_t ring_wr;
	struct en_reader readers[EN_READERS];
	bool low_latency;
	uint64_t overruns;
};

static void en_reader_reset(en_core_t *core, struct en_reader *r)
{
	const bool active = r->active;
	const uint64_t underruns = r->underruns;
	memset(r, 0, sizeof(*r));
	r->active = active;
	r->underruns = underruns;
	r->rd = core->ring_wr;
}

static float en_clampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

/* Four point cubic (Catmull-Rom) interpolation between p1 and p2. */
static float en_cubic(float p0, float p1, float p2, float p3, float t)
{
	return p1 + 0.5f * t * (p2 - p0 + t * (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 + t * (3.0f * (p1 - p2) + p3 - p0)));
}

void en_core_default_params(struct en_core_params *params)
{
	memset(params, 0, sizeof(*params));
	params->enabled = true;
	params->atten_db = 100.0f;
	params->post_filter = 0.02f;
	params->eq.enabled = false;
	params->eq.low_cut = true;
	params->eq.bass_db = 3.0;
	params->eq.low_mid_db = -2.0;
	params->eq.presence_db = 2.0;
	params->eq.treble_db = 1.0;
	en_dyn_default_settings(&params->dyn);
	en_vfx_default_settings(&params->vfx);
	params->muted = false;
	params->bleep = false;
}

static void en_core_reset_locked(en_core_t *core)
{
	core->in_fill = 0;
	core->dry_pos = 0;
	if (core->dry_delay && core->delay)
		memset(core->dry_delay, 0, core->delay * sizeof(float));
	core->mix = core->params.enabled ? 1.0f : 0.0f;
	en_eq_reset(&core->eq);
	en_dyn_reset(&core->dyn);
	en_vfx_reset(&core->vfx);
	core->mute_gain = core->params.muted ? 0.0f : 1.0f;
	core->bleep_gain = 0.0f;
	core->bleep_tail = 0;
	core->bleep_phase = 0.0;
	core->ring_wr = 0;
	core->readers[0].active = true;
	for (int i = 0; i < EN_READERS; i++)
		en_reader_reset(core, &core->readers[i]);
}

en_core_t *en_core_create(void)
{
	en_core_t *core = calloc(1, sizeof(*core));
	if (!core)
		return NULL;

	core->df = en_df_create();
	if (!core->df)
		goto fail;

	core->hop = en_df_hop_size(core->df);
	core->rate = en_df_sample_rate(core->df);
	core->delay = en_df_delay_samples(core->df);
	if (core->hop == 0 || core->rate == 0)
		goto fail;

	core->in_frame = calloc(core->hop, sizeof(float));
	core->out_frame = calloc(core->hop, sizeof(float));
	core->dry_frame = calloc(core->hop, sizeof(float));
	core->bleep_env = calloc(core->hop, sizeof(float));
	core->dry_delay = core->delay ? calloc(core->delay, sizeof(float)) : NULL;
	core->ring_cap = core->rate * EN_RING_SECONDS;
	if (core->ring_cap < core->hop * 16)
		core->ring_cap = core->hop * 16;
	core->ring = calloc(core->ring_cap, sizeof(float));
	en_dyn_init(&core->dyn, (double)core->rate);
	en_vfx_init(&core->vfx, (double)core->rate); /* without it the voice stays as it is */
	if (!core->in_frame || !core->out_frame || !core->dry_frame || !core->bleep_env || !core->ring || (core->delay && !core->dry_delay))
		goto fail;

	en_lock_init(&core->params_lock);
	en_lock_init(&core->ring_lock);

	en_core_default_params(&core->params);
	core->params_changed = true;
	en_core_reset_locked(core);
	return core;

fail:
	if (core->df)
		en_df_free(core->df);
	free(core->in_frame);
	free(core->out_frame);
	free(core->dry_frame);
	free(core->bleep_env);
	free(core->dry_delay);
	free(core->ring);
	free(core);
	return NULL;
}

void en_core_free(en_core_t *core)
{
	if (!core)
		return;
	en_lock_destroy(&core->params_lock);
	en_lock_destroy(&core->ring_lock);
	en_df_free(core->df);
	free(core->in_frame);
	free(core->out_frame);
	free(core->dry_frame);
	free(core->bleep_env);
	free(core->dry_delay);
	free(core->ring);
	free(core->rec_buf);
	en_vfx_free(&core->vfx);
	free(core);
}

size_t en_core_sample_rate(const en_core_t *core)
{
	return core ? core->rate : 0;
}

void en_core_set_params(en_core_t *core, const struct en_core_params *params)
{
	if (!core || !params)
		return;
	en_lock_acquire(&core->params_lock);
	core->params = *params;
	core->params_changed = true;
	en_lock_release(&core->params_lock);
}

void en_core_get_stats(en_core_t *core, struct en_core_stats *stats)
{
	if (!stats)
		return;
	memset(stats, 0, sizeof(*stats));
	if (!core)
		return;

	en_lock_acquire(&core->params_lock);
	stats->in_peak = core->in_peak;
	stats->out_peak = core->out_peak;
	stats->engine_errors = core->engine_errors;
	core->in_peak = 0.0f;
	core->out_peak = 0.0f;
	en_lock_release(&core->params_lock);

	en_lock_acquire(&core->ring_lock);
	stats->underruns = core->readers[0].underruns;
	stats->overruns = core->overruns;
	stats->buffered = core->readers[0].count;
	stats->monitor_underruns = core->readers[1].underruns;
	{
		const struct en_reader *r = &core->readers[0];
		const double fill = r->primed ? (r->fill_setpoint > 0.0 ? r->fill_avg : (double)r->count) : (double)r->count;
		stats->latency = core->delay + en_dyn_latency(&core->dyn) + (size_t)(fill + 0.5);
	}
	en_lock_release(&core->ring_lock);
}

void en_core_reset(en_core_t *core)
{
	if (!core)
		return;
	en_lock_acquire(&core->params_lock);
	en_lock_acquire(&core->ring_lock);
	en_core_reset_locked(core);
	en_lock_release(&core->ring_lock);
	en_lock_release(&core->params_lock);
}

/* Takes over changed parameters (called by the push() thread only). */
static void en_core_apply_params(en_core_t *core)
{
	struct en_core_params p;
	bool changed;

	en_lock_acquire(&core->params_lock);
	changed = core->params_changed;
	p = core->params;
	core->params_changed = false;
	en_lock_release(&core->params_lock);

	if (!changed)
		return;

	float atten = p.atten_db;
	if (!(atten == atten))
		atten = 100.0f;
	float beta = p.post_filter;
	if (!(beta == beta))
		beta = 0.0f;

	if (!core->applied_valid || core->applied.atten_db != atten)
		en_df_set_atten_lim(core->df, en_clampf(atten, 0.0f, 100.0f));
	if (!core->applied_valid || core->applied.post_filter != beta)
		en_df_set_post_filter(core->df, en_clampf(beta, 0.0f, 1.0f));

	en_eq_configure(&core->eq, &p.eq, (double)core->rate);
	en_vfx_configure(&core->vfx, &p.vfx);
	en_dyn_configure(&core->dyn, &p.dyn);

	p.atten_db = atten;
	p.post_filter = beta;
	core->applied = p;
	core->applied_valid = true;
}

/* Appends one finished frame to the ring (called by the push() thread). A
 * reader too far behind loses its oldest samples. */
static void en_core_ring_write(en_core_t *core, const float *samples, size_t count)
{
	en_lock_acquire(&core->ring_lock);
	if (count > core->ring_cap) {
		samples += count - core->ring_cap;
		count = core->ring_cap;
	}
	for (int i = 0; i < EN_READERS; i++) {
		struct en_reader *r = &core->readers[i];
		if (!r->active)
			continue;
		if (r->count + count > core->ring_cap) {
			size_t drop = r->count + count - core->ring_cap;
			if (drop > r->count)
				drop = r->count;
			r->rd = (r->rd + drop) % core->ring_cap;
			r->count -= drop;
			if (i == 0)
				core->overruns++;
		}
	}
	size_t wr = core->ring_wr;
	size_t first = core->ring_cap - wr;
	if (first > count)
		first = count;
	memcpy(core->ring + wr, samples, first * sizeof(float));
	if (count > first)
		memcpy(core->ring, samples + first, (count - first) * sizeof(float));
	core->ring_wr = (wr + count) % core->ring_cap;
	for (int i = 0; i < EN_READERS; i++)
		if (core->readers[i].active)
			core->readers[i].count += count;
	en_lock_release(&core->ring_lock);
}

#define EN_BLEEP_HZ 1000.0
#define EN_BLEEP_LEVEL 0.2f /* about as loud as normal speech */

/* Fills bleep_env for this frame. What was said just before the key was let
 * go is still on its way through the filter: the tone goes on until that is
 * through (plus a little for the microphone's own buffer). false = no tone. */
static bool en_core_bleep_envelope(en_core_t *core, bool on)
{
	if (on)
		core->bleep_tail = core->delay + en_dyn_latency(&core->dyn) + core->rate * 30 / 1000;
	if (!on && core->bleep_tail == 0 && core->bleep_gain == 0.0f)
		return false;
	if (core->bleep_gain == 0.0f)
		core->bleep_phase = 0.0;
	const float step = 1.0f / (0.005f * (float)core->rate);
	for (size_t i = 0; i < core->hop; i++) {
		const bool sound = on || core->bleep_tail > 0;
		if (!on && core->bleep_tail > 0)
			core->bleep_tail--;
		core->bleep_gain = en_clampf(core->bleep_gain + (sound ? step : -step), 0.0f, 1.0f);
		core->bleep_env[i] = core->bleep_gain;
	}
	return true;
}

/* Processes one full frame sitting in in_frame; the result is in out_frame. */
static void en_core_process_hop(en_core_t *core)
{
	const size_t hop = core->hop;
	const struct en_core_params *p = &core->applied;

	/* The engine always runs, so its state is warm when the filter is
	 * switched on. */
	if (en_df_process(core->df, core->in_frame, core->out_frame) != 0) {
		/* Failed: pass the microphone through rather than make noise. */
		memcpy(core->out_frame, core->in_frame, hop * sizeof(float));
		core->engine_errors_local++;
	}

	/* The same delay for the unfiltered signal, so switching the filter on
	 * and off does not shift the timing. */
	if (core->delay) {
		for (size_t i = 0; i < hop; i++) {
			core->dry_frame[i] = core->dry_delay[core->dry_pos];
			core->dry_delay[core->dry_pos] = core->in_frame[i];
			core->dry_pos = (core->dry_pos + 1) % core->delay;
		}
	} else {
		memcpy(core->dry_frame, core->in_frame, hop * sizeof(float));
	}

	/* Crossfade over this frame from the previous to the wanted state. */
	const float target = p->enabled ? 1.0f : 0.0f;
	const float from = core->mix;
	for (size_t i = 0; i < hop; i++) {
		const float w = from + (target - from) * ((float)(i + 1) / (float)hop);
		core->out_frame[i] = core->dry_frame[i] + (core->out_frame[i] - core->dry_frame[i]) * w;
	}
	core->mix = target;

	if (core->eq.active)
		en_eq_process(&core->eq, 0, core->out_frame, hop);

	/* Censor tone: the voice is taken out before the effects, so that no
	 * echo or hall repeats the word later. */
	const bool bleep = en_core_bleep_envelope(core, p->bleep);
	if (bleep)
		for (size_t i = 0; i < hop; i++)
			core->out_frame[i] *= 1.0f - core->bleep_env[i];

	en_vfx_process(&core->vfx, core->out_frame, hop);
	en_dyn_process(&core->dyn, core->out_frame, hop);

	if (bleep) {
		const double step = 2.0 * 3.14159265358979 * EN_BLEEP_HZ / (double)core->rate;
		for (size_t i = 0; i < hop; i++) {
			const float w = core->bleep_env[i];
			core->out_frame[i] = core->out_frame[i] * (1.0f - w) + EN_BLEEP_LEVEL * w * (float)sin(core->bleep_phase);
			core->bleep_phase += step;
			if (core->bleep_phase > 2.0 * 3.14159265358979)
				core->bleep_phase -= 2.0 * 3.14159265358979;
		}
	}

	/* Mute: a short fade (10 ms) instead of a click. */
	{
		const float target = p->muted ? 0.0f : 1.0f;
		const float step = 1.0f / (0.01f * (float)core->rate);
		float g = core->mute_gain;
		if (g != target || target == 0.0f) {
			for (size_t i = 0; i < hop; i++) {
				if (g < target)
					g = g + step > target ? target : g + step;
				else if (g > target)
					g = g - step < target ? target : g - step;
				core->out_frame[i] *= g;
			}
			core->mute_gain = g;
		}
	}

	float peak = core->out_peak_local;
	for (size_t i = 0; i < hop; i++) {
		float v = core->out_frame[i];
		if (!(v == v))
			v = 0.0f;
		/* Never let a boost push the signal beyond full scale. */
		v = en_clampf(v, -1.0f, 1.0f);
		core->out_frame[i] = v;
		const float a = fabsf(v);
		if (a > peak)
			peak = a;
	}
	core->out_peak_local = peak;
}

void en_core_push(en_core_t *core, const float *mono, size_t frames)
{
	if (!core || !mono)
		return;

	en_core_apply_params(core);

	float peak = core->in_peak_local;
	size_t done = 0;
	while (done < frames) {
		size_t n = core->hop - core->in_fill;
		if (n > frames - done)
			n = frames - done;
		for (size_t i = 0; i < n; i++) {
			float v = mono[done + i];
			if (!(v == v))
				v = 0.0f;
			v = en_clampf(v, -4.0f, 4.0f);
			const float a = fabsf(v);
			if (a > peak)
				peak = a;
			core->in_frame[core->in_fill + i] = v;
		}
		core->in_fill += n;
		done += n;

		if (core->in_fill == core->hop) {
			core->in_fill = 0;
			en_core_process_hop(core);
			en_core_ring_write(core, core->out_frame, core->hop);
		}
	}
	core->in_peak_local = peak;

	/* Hand the peaks over to the reader of the statistics. */
	en_lock_acquire(&core->params_lock);
	if (core->in_peak_local > core->in_peak)
		core->in_peak = core->in_peak_local;
	if (core->out_peak_local > core->out_peak)
		core->out_peak = core->out_peak_local;
	core->engine_errors += core->engine_errors_local;
	core->in_peak_local = 0.0f;
	core->out_peak_local = 0.0f;
	core->engine_errors_local = 0;
	if (core->rec_active && core->rec_buf) {
		size_t n = core->rec_cap - core->rec_len;
		if (n > frames)
			n = frames;
		for (size_t i = 0; i < n; i++) {
			float v = mono[i];
			core->rec_buf[core->rec_len + i] = (v == v) ? en_clampf(v, -1.0f, 1.0f) : 0.0f;
		}
		core->rec_len += n;
		if (core->rec_len >= core->rec_cap)
			core->rec_active = false;
	}
	en_lock_release(&core->params_lock);
}

static size_t en_reader_pull(en_core_t *core, struct en_reader *r, float *mono, size_t frames)
{

	size_t produced = 0;
	const size_t min_fill = core->hop * (core->low_latency ? EN_LOW_MIN_HOPS : EN_MIN_HOPS);
	const size_t max_fill = core->hop * (core->low_latency ? EN_LOW_MAX_HOPS : EN_MAX_HOPS);

	if (!r->active) {
		memset(mono, 0, frames * sizeof(float));
		return 0;
	}

	if (!r->primed && r->count >= min_fill) {
		/* Enough audio has collected to ride out timing jitter. Hold
		 * the level it started with. */
		r->primed = true;
		r->fill_setpoint = 0.0;
		r->fill_avg = (double)r->count;
		r->settle_sum = 0.0;
		r->settle_n = 0;
		r->settle_left = core->rate * (size_t)EN_SETTLE_SECONDS;
		r->frac = 0.0;
	}

	if (r->primed) {
		/* Follow the fill level (smoothed) and derive the reading speed
		 * from how far it is from the level to hold: 1 means as fast
		 * as the output asks, a bit more drains the buffer, a bit less
		 * lets it fill. */
		double alpha = (double)frames / ((double)core->rate * EN_FILL_SMOOTHING_SECONDS);
		if (alpha > 1.0)
			alpha = 1.0;
		r->fill_avg += ((double)r->count - r->fill_avg) * alpha;

		double speed = 1.0;
		const double error = r->fill_avg - r->fill_setpoint;
		if (r->fill_setpoint == 0.0) {
			/* Settling: plain speed, collect the average fill level. */
			r->settle_sum += (double)r->count;
			r->settle_n++;
			if (r->settle_left <= frames) {
				double mean = r->settle_sum / (double)r->settle_n;
				if (mean < (double)min_fill)
					mean = (double)min_fill;
				if (mean > (double)max_fill)
					mean = (double)max_fill;
				r->fill_setpoint = mean;
				r->fill_avg = mean;
				/* Far too much buffered (a burst at the start): skip the
				 * surplus once instead of draining it slowly. */
				if ((double)r->count > (double)max_fill + (double)core->hop) {
					const size_t drop = r->count - (size_t)mean;
					r->rd = (r->rd + drop) % core->ring_cap;
					r->count -= drop;
					r->frac = 0.0;
				}
			} else {
				r->settle_left -= frames;
			}
		} else if (error > EN_DEADBAND)
			speed = 1.0 + (error - EN_DEADBAND) * EN_DRIFT_GAIN;
		else if (error < -EN_DEADBAND)
			speed = 1.0 + (error + EN_DEADBAND) * EN_DRIFT_GAIN;
		if (speed > 1.0 + EN_DRIFT_MAX)
			speed = 1.0 + EN_DRIFT_MAX;
		if (speed < 1.0 - EN_DRIFT_MAX)
			speed = 1.0 - EN_DRIFT_MAX;
		if (speed == 1.0)
			r->frac = 0.0; /* whole samples again */

		while (produced < frames) {
			if (r->count == 0) {
				r->primed = false;
				r->underruns++;
				break;
			}
			const float p1 = core->ring[r->rd];
			float out = p1;
			if (r->frac > 0.0) {
				const float p0 = r->prev;
				const float p2 = r->count >= 2 ? core->ring[(r->rd + 1) % core->ring_cap] : p1;
				const float p3 = r->count >= 3 ? core->ring[(r->rd + 2) % core->ring_cap] : p2;
				out = en_cubic(p0, p1, p2, p3, (float)r->frac);
			}
			mono[produced++] = out;

			r->frac += speed;
			while (r->frac >= 1.0 && r->count > 0) {
				r->frac -= 1.0;
				r->prev = core->ring[r->rd];
				r->rd = (r->rd + 1) % core->ring_cap;
				r->count--;
			}
			if (r->count == 0)
				r->frac = 0.0;
		}
	}

	if (produced < frames)
		memset(mono + produced, 0, (frames - produced) * sizeof(float));
	return produced;
}

size_t en_core_pull(en_core_t *core, float *mono, size_t frames)
{
	if (!mono)
		return 0;
	if (!core) {
		memset(mono, 0, frames * sizeof(float));
		return 0;
	}
	en_lock_acquire(&core->ring_lock);
	size_t n = en_reader_pull(core, &core->readers[0], mono, frames);
	en_lock_release(&core->ring_lock);
	return n;
}

size_t en_core_monitor_pull(en_core_t *core, float *mono, size_t frames)
{
	if (!mono)
		return 0;
	if (!core) {
		memset(mono, 0, frames * sizeof(float));
		return 0;
	}
	en_lock_acquire(&core->ring_lock);
	size_t n = en_reader_pull(core, &core->readers[1], mono, frames);
	en_lock_release(&core->ring_lock);
	return n;
}

void en_core_set_monitor(en_core_t *core, bool on)
{
	if (!core)
		return;
	en_lock_acquire(&core->ring_lock);
	core->readers[1].active = on;
	en_reader_reset(core, &core->readers[1]);
	en_lock_release(&core->ring_lock);
}

void en_core_set_low_latency(en_core_t *core, bool on)
{
	if (!core)
		return;
	en_lock_acquire(&core->ring_lock);
	if (core->low_latency != on) {
		core->low_latency = on;
		/* Start over at the new level; going down drops what is
		 * buffered above it (a short skip, once). */
		const size_t keep = core->hop * (on ? EN_LOW_MIN_HOPS : EN_MIN_HOPS);
		for (int i = 0; i < EN_READERS; i++) {
			struct en_reader *r = &core->readers[i];
			if (r->count > keep) {
				r->rd = (r->rd + (r->count - keep)) % core->ring_cap;
				r->count = keep;
			}
			r->primed = false;
			r->frac = 0.0;
		}
	}
	en_lock_release(&core->ring_lock);
}

/* ------------------------------------------------------------------------- */
/* Before/after test                                                         */
/* ------------------------------------------------------------------------- */

bool en_core_record_start(en_core_t *core, size_t frames)
{
	if (!core || frames == 0)
		return false;
	float *buf = calloc(frames, sizeof(float));
	if (!buf)
		return false;
	en_lock_acquire(&core->params_lock);
	float *old = core->rec_buf;
	core->rec_buf = buf;
	core->rec_cap = frames;
	core->rec_len = 0;
	core->rec_active = true;
	en_lock_release(&core->params_lock);
	free(old);
	return true;
}

size_t en_core_record_progress(en_core_t *core, bool *done)
{
	size_t len = 0;
	bool finished = false;
	if (core) {
		en_lock_acquire(&core->params_lock);
		len = core->rec_len;
		finished = core->rec_buf && !core->rec_active && core->rec_len >= core->rec_cap;
		en_lock_release(&core->params_lock);
	}
	if (done)
		*done = finished;
	return len;
}

float *en_core_record_take(en_core_t *core, size_t *frames)
{
	float *buf = NULL;
	size_t len = 0;
	if (core) {
		en_lock_acquire(&core->params_lock);
		if (core->rec_buf && !core->rec_active && core->rec_len >= core->rec_cap) {
			buf = core->rec_buf;
			len = core->rec_len;
			core->rec_buf = NULL;
			core->rec_cap = 0;
			core->rec_len = 0;
		}
		en_lock_release(&core->params_lock);
	}
	if (frames)
		*frames = len;
	return buf;
}

void en_core_record_cancel(en_core_t *core)
{
	if (!core)
		return;
	en_lock_acquire(&core->params_lock);
	float *old = core->rec_buf;
	core->rec_buf = NULL;
	core->rec_cap = 0;
	core->rec_len = 0;
	core->rec_active = false;
	en_lock_release(&core->params_lock);
	free(old);
}

bool en_core_render(const struct en_core_params *params, const float *in, float *out, size_t frames)
{
	if (!params || !in || !out)
		return false;
	en_core_t *core = en_core_create();
	if (!core)
		return false;

	struct en_core_params p = *params;
	p.muted = false;
	p.bleep = false;
	en_core_set_params(core, &p);
	en_core_apply_params(core);
	en_core_reset(core);
	core->mix = core->applied.enabled ? 1.0f : 0.0f;

	const size_t hop = core->hop;
	const size_t latency = core->delay + en_dyn_latency(&core->dyn);
	size_t written = 0; /* output samples produced (including the delay) */
	size_t consumed = 0;

	while (written < frames + latency) {
		for (size_t i = 0; i < hop; i++)
			core->in_frame[i] = consumed + i < frames ? in[consumed + i] : 0.0f;
		consumed += hop;
		en_core_process_hop(core);
		for (size_t i = 0; i < hop; i++) {
			const size_t t = written + i;
			if (t >= latency && t - latency < frames)
				out[t - latency] = core->out_frame[i];
		}
		written += hop;
	}
	en_core_free(core);
	return true;
}
