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

/* The audio pipeline of the standalone app, independent of Windows so it can
 * be tested anywhere:
 *
 *   microphone samples --push--> DeepFilterNet --> voice EQ --> voice changer --> gate/compressor/limiter
 *                                --> censor tone --> mute --> buffer --pull--> output device
 *
 * The microphone and the output device run on different clocks, so the buffer
 * in the middle steers its read speed by a tiny amount (well below what can
 * be heard) to keep a small, constant delay instead of drifting apart.
 *
 * push() and pull() may be called from different threads, set_params() and the
 * getters from a third one. All audio is mono at en_core_sample_rate(). */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../src/easynoise-eq.h"
#include "en_dynamics.h"
#include "en_voicefx.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct en_core en_core_t;

struct en_core_params {
	bool enabled;     /* false: the microphone passes through unfiltered (same delay) */
	float atten_db;   /* maximum noise reduction in dB, >= 100 means unlimited */
	float post_filter; /* post filter strength, 0 = off */
	struct en_eq_settings eq;
	struct en_vfx_settings vfx;
	struct en_dyn_settings dyn;
	bool muted; /* output fades to silence (the stream keeps running) */
	bool bleep; /* a censor tone instead of the voice; silent while muted */
};

struct en_core_stats {
	float in_peak;  /* highest absolute input sample since the last call, 0..1+ */
	float out_peak; /* highest absolute output sample since the last call */
	uint64_t underruns; /* times the output ran dry */
	uint64_t overruns;  /* times input had to be dropped */
	uint64_t engine_errors; /* frames the engine failed to process */
	size_t buffered;    /* samples waiting in the buffer right now */
	size_t latency;     /* microphone to output inside the pipeline, in samples (without the devices) */
	uint64_t monitor_underruns;
};

/* Creates the pipeline (loads the model, takes a moment). NULL on failure. */
en_core_t *en_core_create(void);
void en_core_free(en_core_t *core);

/* Sample rate every function works at (48000 for DeepFilterNet3). */
size_t en_core_sample_rate(const en_core_t *core);

/* Fills params with defaults: filter on, unlimited reduction, EQ off. */
void en_core_default_params(struct en_core_params *params);

/* Thread safe, can be called at any time. */
void en_core_set_params(en_core_t *core, const struct en_core_params *params);

/* Feeds microphone samples (any number per call). */
void en_core_push(en_core_t *core, const float *mono, size_t frames);

/* Produces exactly "frames" output samples. Always fills the whole buffer;
 * returns the number of samples that are real audio (the rest is silence
 * while the buffer fills up or after an underrun). */
size_t en_core_pull(en_core_t *core, float *mono, size_t frames);

/* Reads and resets the peak values. */
void en_core_get_stats(en_core_t *core, struct en_core_stats *stats);

/* Clears all buffers and filter states (for a new stream). */
void en_core_reset(en_core_t *core);

/* Monitor ("listen to yourself"): a second reader of the same output, for
 * headphones with their own clock. Off by default; en_core_monitor_pull()
 * then gives silence. */
void en_core_set_monitor(en_core_t *core, bool on);
size_t en_core_monitor_pull(en_core_t *core, float *mono, size_t frames);

/* Low latency mode: a smaller buffer (2-3 frames instead of 3-5). */
void en_core_set_low_latency(en_core_t *core, bool on);

/* Recording of the unfiltered microphone (for the before/after test). Starts
 * a recording of "frames" samples, replacing an unfinished one. */
bool en_core_record_start(en_core_t *core, size_t frames);

/* Samples recorded so far; *done tells whether the recording is complete. */
size_t en_core_record_progress(en_core_t *core, bool *done);

/* Hands over a finished recording (free() it), NULL if there is none. */
float *en_core_record_take(en_core_t *core, size_t *frames);

/* Stops and discards a recording. */
void en_core_record_cancel(en_core_t *core);

/* Runs a recording through a fresh pipeline with the given settings (not
 * muted), with the processing delay removed: out[i] belongs to in[i]. Loads
 * the model, takes a moment. false on failure. */
bool en_core_render(const struct en_core_params *params, const float *in, float *out, size_t frames);

#ifdef __cplusplus
}
#endif
