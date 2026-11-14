/* Test double for the DeepFilterNet engine.
 *
 * Behaves like a pure delay line: output = input delayed by MOCK_DELAY
 * samples. That makes it possible to verify the plugin's buffering exactly:
 * whatever goes in must come out again, unchanged, in order, MOCK_DELAY
 * samples later. */

#include <stdlib.h>
#include <string.h>

#include "../src/easynoise-df.h"
#include "mock.h"

struct EnDf {
	float delay[MOCK_DELAY];
	size_t pos;
	float atten;
	float beta;
};

int mock_df_fail_create = 0;
int mock_df_fail_clone = 0;
int mock_df_fail_process = 0;
int mock_df_live_instances = 0;
float mock_df_last_atten = -1.0f;
float mock_df_last_beta = -1.0f;
long mock_df_frames_processed = 0;
float mock_df_last_thresholds[3] = {0.0f, 0.0f, 0.0f};

en_df_t *en_df_create(void)
{
	if (mock_df_fail_create)
		return NULL;
	en_df_t *st = calloc(1, sizeof(*st));
	mock_df_live_instances++;
	return st;
}

en_df_t *en_df_clone(const en_df_t *src)
{
	if (!src || mock_df_fail_clone)
		return NULL;
	en_df_t *st = malloc(sizeof(*st));
	memcpy(st, src, sizeof(*st));
	mock_df_live_instances++;
	return st;
}

size_t en_df_hop_size(const en_df_t *st)
{
	return st ? MOCK_HOP : 0;
}

size_t en_df_sample_rate(const en_df_t *st)
{
	return st ? MOCK_RATE : 0;
}

size_t en_df_delay_samples(const en_df_t *st)
{
	return st ? MOCK_DELAY : 0;
}

void en_df_set_atten_lim(en_df_t *st, float lim_db)
{
	if (!st)
		return;
	st->atten = lim_db;
	mock_df_last_atten = lim_db;
}

void en_df_set_post_filter(en_df_t *st, float beta)
{
	if (!st)
		return;
	st->beta = beta;
	mock_df_last_beta = beta;
}

void en_df_set_thresholds(en_df_t *st, float min_db, float max_erb_db, float max_df_db)
{
	(void)st;
	mock_df_last_thresholds[0] = min_db;
	mock_df_last_thresholds[1] = max_erb_db;
	mock_df_last_thresholds[2] = max_df_db;
}

int32_t en_df_process(en_df_t *st, const float *input, float *output)
{
	if (!st || !input || !output)
		return -1;
	if (mock_df_fail_process)
		return -1;

	for (size_t i = 0; i < MOCK_HOP; i++) {
		output[i] = st->delay[st->pos];
		st->delay[st->pos] = input[i];
		st->pos = (st->pos + 1) % MOCK_DELAY;
	}
	mock_df_frames_processed++;
	return 0;
}

void en_df_free(en_df_t *st)
{
	if (!st)
		return;
	mock_df_live_instances--;
	free(st);
}
