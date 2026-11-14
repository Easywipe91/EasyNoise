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

/* C interface of the DeepFilterNet engine (implemented in deepfilter/src/lib.rs).
 *
 * One instance processes one mono channel. All functions accept NULL. None of
 * them is thread safe on its own: an instance must only ever be used by one
 * thread at a time. */

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct EnDf en_df_t;

/* Creates an instance with the built-in DeepFilterNet3 model.
 * Takes a moment (model setup). Returns NULL on failure. */
en_df_t *en_df_create(void);

/* Creates an independent copy of an instance (fast). Returns NULL on failure. */
en_df_t *en_df_clone(const en_df_t *st);

/* Samples per processing frame. */
size_t en_df_hop_size(const en_df_t *st);

/* Sample rate the model works at. */
size_t en_df_sample_rate(const en_df_t *st);

/* Delay between input and output in samples. */
size_t en_df_delay_samples(const en_df_t *st);

/* Maximum noise attenuation in dB, values >= 100 mean unlimited. */
void en_df_set_atten_lim(en_df_t *st, float lim_db);

/* Post filter strength, 0 disables the post filter. */
void en_df_set_post_filter(en_df_t *st, float beta);

/* Local SNR thresholds in dB that decide how much of the model runs for a
 * frame: below min_db the frame counts as pure noise, above max_erb_db as
 * clean (left untouched), above max_df_db only the first stage runs. */
void en_df_set_thresholds(en_df_t *st, float min_db, float max_erb_db, float max_df_db);

/* Processes one frame of en_df_hop_size() samples from input to output.
 * input and output must not overlap. Returns 0 on success; on failure the
 * contents of output are unspecified. */
int32_t en_df_process(en_df_t *st, const float *input, float *output);

/* Destroys an instance. */
void en_df_free(en_df_t *st);

#ifdef __cplusplus
}
#endif
