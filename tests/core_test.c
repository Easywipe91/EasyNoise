/* Tests for the standalone app's audio pipeline (app/en_core.c), with the
 * delay-line stand-in instead of the real model, so every sample can be
 * checked exactly. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../app/en_core.h"
#include "mock.h"

static int checks = 0;
static int failures = 0;

#define CHECK(cond, ...)                                                       \
	do {                                                                   \
		checks++;                                                      \
		if (!(cond)) {                                                 \
			failures++;                                            \
			printf("FAIL %s:%d: %s -- ", __FILE__, __LINE__, #cond); \
			printf(__VA_ARGS__);                                   \
			printf("\n");                                          \
		}                                                              \
	} while (0)

#define PI 3.14159265358979323846

static float tone(size_t n, double freq)
{
	return (float)(0.5 * sin(2.0 * PI * freq * (double)n / 48000.0));
}

/* Pushes and pulls in lockstep (same clock) in odd chunk sizes. Returns the
 * output in out (capacity total) and the number of real samples. */
static void run_lockstep(en_core_t *core, float *input, float *output, size_t total)
{
	/* Pulls "total" samples; the input array must hold total + 3000. */
	size_t pushed = 0, pulled = 0;
	const size_t push_total = total + 3000;
	size_t in_chunk[] = {441, 1, 479, 480, 960, 100, 7};
	size_t out_chunk[] = {480, 480, 240, 720, 480};
	size_t i = 0, o = 0;
	while (pulled < total) {
		/* Output first needs input, so push a bit ahead. */
		while (pushed < pulled + 2000 && pushed < push_total) {
			size_t n = in_chunk[i++ % 7];
			if (n > push_total - pushed)
				n = push_total - pushed;
			en_core_push(core, input + pushed, n);
			pushed += n;
		}
		size_t n = out_chunk[o++ % 5];
		if (n > total - pulled)
			n = total - pulled;
		en_core_pull(core, output + pulled, n);
		pulled += n;
	}
}

static void test_basic(void)
{
	en_core_t *core = en_core_create();
	CHECK(core != NULL, "create");
	CHECK(en_core_sample_rate(core) == MOCK_RATE, "rate");
	CHECK(mock_df_live_instances == 1, "one engine instance");

	const size_t total = 48000 * 3;
	float *in = malloc((total + 3000) * sizeof(float));
	float *out = calloc(total, sizeof(float));
	for (size_t n = 0; n < total + 3000; n++)
		in[n] = tone(n + 1, 440.0 + (double)(n / 4800));

	run_lockstep(core, in, out, total);

	/* Where the first input sample shows up. */
	size_t first = 0;
	while (first < total && out[first] == 0.0f)
		first++;
	CHECK(first < total, "audio arrives");

	/* From there on every output sample is exactly the input, in order,
	 * without gaps or repeats (equal clocks => no speed correction). */
	int bad = 0;
	for (size_t n = 0; first + n < total; n++) {
		if (out[first + n] != in[n])
			bad++;
	}
	CHECK(bad == 0, "%d samples differ", bad);

	/* The engine's delay plus a little buffering. */
	CHECK(first >= MOCK_DELAY && first <= MOCK_DELAY + 3 * MOCK_HOP, "latency %zu samples", first);

	struct en_core_stats st;
	en_core_get_stats(core, &st);
	CHECK(st.underruns == 0, "no underruns (%llu)", (unsigned long long)st.underruns);
	CHECK(st.overruns == 0, "no overruns");
	CHECK(st.in_peak > 0.45f && st.in_peak <= 0.51f, "in peak %f", st.in_peak);
	CHECK(st.out_peak > 0.45f && st.out_peak <= 0.51f, "out peak %f", st.out_peak);
	en_core_get_stats(core, &st);
	CHECK(st.in_peak == 0.0f, "peaks reset");

	free(in);
	free(out);
	en_core_free(core);
	CHECK(mock_df_live_instances == 0, "engine freed");
}

static void test_bypass_keeps_timing(void)
{
	/* With the filter off the signal must come out unchanged and with the
	 * same timing as with it on (the mock engine is a pure delay, so both
	 * paths must be identical). */
	for (int enabled = 0; enabled <= 1; enabled++) {
		en_core_t *core = en_core_create();
		struct en_core_params p;
		en_core_default_params(&p);
		p.enabled = enabled != 0;
		en_core_set_params(core, &p);
		/* Start state follows the setting after reset. */
		en_core_reset(core);

		const size_t total = 48000;
		float *in = malloc((total + 3000) * sizeof(float));
		float *out = calloc(total, sizeof(float));
		for (size_t n = 0; n < total + 3000; n++)
			in[n] = tone(n + 1, 300.0);
		run_lockstep(core, in, out, total);

		size_t first = 0;
		while (first < total && out[first] == 0.0f)
			first++;
		int bad = 0;
		for (size_t n = 0; first + n < total; n++)
			if (out[first + n] != in[n])
				bad++;
		CHECK(bad == 0, "enabled=%d: %d samples differ", enabled, bad);
		CHECK(first >= MOCK_DELAY, "enabled=%d: latency %zu", enabled, first);

		free(in);
		free(out);
		en_core_free(core);
	}
}

static void test_toggle_is_smooth(void)
{
	/* Real engines change the signal, so use the mock with a different
	 * gain by running the EQ: toggling the filter itself must not click.
	 * With the mock, wet and dry are identical, so any discontinuity
	 * would come from the crossfade logic. */
	en_core_t *core = en_core_create();
	const size_t total = 48000 * 2;
	float *in = malloc(total * sizeof(float));
	float *out = calloc(total, sizeof(float));
	for (size_t n = 0; n < total; n++)
		in[n] = tone(n + 1, 200.0);

	struct en_core_params p;
	en_core_default_params(&p);
	size_t pushed = 0, pulled = 0;
	int toggles = 0;
	while (pulled < total) {
		if (pulled / 4800 != (size_t)toggles && pulled / 4800 > 0) {
			toggles = (int)(pulled / 4800);
			p.enabled = (toggles % 2) == 0;
			en_core_set_params(core, &p);
		}
		while (pushed < pulled + 2000 && pushed < total) {
			en_core_push(core, in + pushed, 480);
			pushed += 480;
		}
		en_core_pull(core, out + pulled, 480);
		pulled += 480;
	}
	/* Output is a continuous sine: biggest step between neighbours must
	 * stay near the sine's own maximum step. */
	float max_step = 0.0f;
	size_t start = 0;
	while (start < total && out[start] == 0.0f)
		start++;
	for (size_t n = start + 1; n < total; n++) {
		float d = fabsf(out[n] - out[n - 1]);
		if (d > max_step)
			max_step = d;
	}
	const float sine_step = (float)(0.5 * 2.0 * PI * 200.0 / 48000.0);
	CHECK(max_step < sine_step * 1.05f, "max step %f vs %f", max_step, sine_step);
	free(in);
	free(out);
	en_core_free(core);
}

static void test_drift(void)
{
	/* The microphone clock runs 0.05 % fast (and then slow); the output
	 * keeps a constant delay without gaps or repeats. Output stays a clean
	 * sine (no jumps). */
	const double ratios[] = {1.0005, 0.9995, 1.002};
	for (int r = 0; r < 3; r++) {
		en_core_t *core = en_core_create();
		const double in_per_out = ratios[r];
		const size_t out_total = 48000 * 60;
		float *chunk_in = malloc(4096 * sizeof(float));
		float out[480];
		double in_pos = 0.0, produced = 0.0;
		size_t in_index = 0;
		float prev = 0.0f;
		float max_step = 0.0f;
		size_t min_buf = (size_t)-1, max_buf = 0;
		int started = 0;
		for (size_t pulled = 0; pulled < out_total; pulled += 480) {
			/* Input the microphone delivered during these 480 output
			 * samples. */
			in_pos += 480.0 * in_per_out;
			size_t want = (size_t)in_pos - in_index;
			while (want > 0) {
				size_t n = want > 4096 ? 4096 : want;
				for (size_t i = 0; i < n; i++)
					chunk_in[i] = tone(in_index + i, 500.0);
				en_core_push(core, chunk_in, n);
				in_index += n;
				want -= n;
			}
			size_t real = en_core_pull(core, out, 480);
			(void)produced;
			if (real == 480) {
				for (size_t i = 0; i < 480; i++) {
					if (started) {
						float d = fabsf(out[i] - prev);
						if (d > max_step)
							max_step = d;
					}
					prev = out[i];
					started = 1;
				}
				struct en_core_stats st;
				en_core_get_stats(core, &st);
				if (pulled > 48000) {
					if (st.buffered < min_buf)
						min_buf = st.buffered;
					if (st.buffered > max_buf)
						max_buf = st.buffered;
				}
			}
		}
		struct en_core_stats st;
		en_core_get_stats(core, &st);
		CHECK(st.underruns == 0, "ratio %f: underruns %llu", in_per_out, (unsigned long long)st.underruns);
		CHECK(st.overruns == 0, "ratio %f: overruns %llu", in_per_out, (unsigned long long)st.overruns);
		CHECK(min_buf > 300 && max_buf < 4000, "ratio %f: buffer %zu..%zu", in_per_out, min_buf, max_buf);
		/* 500 Hz at 0.5 has a step of 0.033; allow resampling + 0.4 %. */
		CHECK(max_step < 0.036f, "ratio %f: max step %f", in_per_out, max_step);
		free(chunk_in);
		en_core_free(core);
	}
}

static void test_underrun_and_recovery(void)
{
	en_core_t *core = en_core_create();
	float out[480];
	float in[480];
	for (int i = 0; i < 480; i++) {
		out[i] = 1.0f;
		in[i] = 0.25f;
	}
	/* Nothing pushed yet. */
	size_t real = en_core_pull(core, out, 480);
	CHECK(real == 0, "no audio yet");
	for (int i = 0; i < 480; i++)
		CHECK(out[i] == 0.0f, "silence");

	/* Fill it up and drain it to the end. */
	for (int i = 0; i < 20; i++)
		en_core_push(core, in, 480);
	size_t total_real = 0;
	for (int i = 0; i < 30; i++)
		total_real += en_core_pull(core, out, 480);
	struct en_core_stats st;
	en_core_get_stats(core, &st);
	CHECK(st.underruns == 1, "one underrun (%llu)", (unsigned long long)st.underruns);
	CHECK(total_real > 0, "played something");

	/* After the underrun it waits for the buffer to fill again. */
	en_core_push(core, in, 480);
	real = en_core_pull(core, out, 480);
	CHECK(real == 0, "waits for refill");
	for (int i = 0; i < 10; i++)
		en_core_push(core, in, 480);
	real = en_core_pull(core, out, 480);
	CHECK(real == 480, "resumes");
	en_core_free(core);
}

static void test_overrun(void)
{
	en_core_t *core = en_core_create();
	float in[4800];
	for (int i = 0; i < 4800; i++)
		in[i] = tone((size_t)i, 440.0);
	for (int i = 0; i < 40; i++) /* 4 seconds with nobody listening */
		en_core_push(core, in, 4800);
	struct en_core_stats st;
	en_core_get_stats(core, &st);
	CHECK(st.overruns > 0, "overrun counted");
	CHECK(st.buffered <= 48000, "buffer bounded (%zu)", st.buffered);
	float out[480];
	CHECK(en_core_pull(core, out, 480) == 480, "still plays");
	en_core_free(core);
}

static void test_params_and_eq(void)
{
	en_core_t *core = en_core_create();
	struct en_core_params p;
	en_core_default_params(&p);
	p.atten_db = 30.0f;
	p.post_filter = 0.5f;
	en_core_set_params(core, &p);
	float chunk[480] = {0};
	en_core_push(core, chunk, 480);
	CHECK(mock_df_last_atten == 30.0f, "attenuation passed on (%f)", mock_df_last_atten);
	CHECK(mock_df_last_beta == 0.5f, "post filter passed on (%f)", mock_df_last_beta);

	/* Out of range / garbage values are tamed. */
	p.atten_db = 1000.0f;
	p.post_filter = -3.0f;
	en_core_set_params(core, &p);
	en_core_push(core, chunk, 480);
	CHECK(mock_df_last_atten == 100.0f, "attenuation clamped (%f)", mock_df_last_atten);
	CHECK(mock_df_last_beta == 0.0f, "post filter clamped (%f)", mock_df_last_beta);
	p.atten_db = NAN;
	p.post_filter = NAN;
	en_core_set_params(core, &p);
	en_core_push(core, chunk, 480);
	CHECK(mock_df_last_atten == 100.0f, "NaN attenuation (%f)", mock_df_last_atten);
	en_core_free(core);

	/* EQ: a +12 dB bass boost raises the level of a 100 Hz tone ~ 8 dB
	 * or more; a low cut removes 30 Hz. */
	for (int variant = 0; variant < 2; variant++) {
		core = en_core_create();
		en_core_default_params(&p);
		p.eq.enabled = variant == 1;
		p.eq.low_cut = false;
		p.eq.bass_db = 12.0;
		p.eq.low_mid_db = 0.0;
		p.eq.presence_db = 0.0;
		p.eq.treble_db = 0.0;
		en_core_set_params(core, &p);
		const size_t total = 48000;
		float *in = malloc((total + 3000) * sizeof(float));
		float *out = calloc(total, sizeof(float));
		for (size_t n = 0; n < total + 3000; n++)
			in[n] = 0.1f * (float)sin(2.0 * PI * 100.0 * (double)n / 48000.0);
		run_lockstep(core, in, out, total);
		float peak = 0.0f;
		for (size_t n = total / 2; n < total; n++)
			if (fabsf(out[n]) > peak)
				peak = fabsf(out[n]);
		if (variant == 0)
			CHECK(fabsf(peak - 0.1f) < 0.002f, "EQ off leaves level (%f)", peak);
		else
			CHECK(peak > 0.1f * 2.5f, "EQ on boosts bass (%f)", peak);
		free(in);
		free(out);
		en_core_free(core);
	}
}

static void test_engine_failure_and_bad_input(void)
{
	en_core_t *core = en_core_create();
	mock_df_fail_process = 1;
	float in[960];
	for (int i = 0; i < 960; i++)
		in[i] = 0.3f;
	in[10] = NAN;
	in[20] = INFINITY;
	en_core_push(core, in, 960);
	mock_df_fail_process = 0;
	struct en_core_stats st;
	en_core_get_stats(core, &st);
	CHECK(st.engine_errors == 2, "errors counted (%llu)", (unsigned long long)st.engine_errors);
	CHECK(st.in_peak <= 4.0f, "input bounded (%f)", st.in_peak);

	/* Output has no NaN and stays within full scale. */
	for (int i = 0; i < 3; i++)
		en_core_push(core, in, 960);
	float out[480];
	for (int i = 0; i < 6; i++) {
		en_core_pull(core, out, 480);
		for (int k = 0; k < 480; k++)
			CHECK(out[k] == out[k] && fabsf(out[k]) <= 1.0f, "sample %d sane", k);
	}
	en_core_free(core);

	/* NULL safety. */
	en_core_push(NULL, in, 10);
	en_core_push(NULL, NULL, 10);
	float o[4] = {1, 1, 1, 1};
	CHECK(en_core_pull(NULL, o, 4) == 0 && o[0] == 0.0f, "pull(NULL) gives silence");
	en_core_set_params(NULL, NULL);
	en_core_free(NULL);
	en_core_reset(NULL);
	en_core_get_stats(NULL, &st);
	CHECK(en_core_sample_rate(NULL) == 0, "rate(NULL)");

	mock_df_fail_create = 1;
	CHECK(en_core_create() == NULL, "create fails cleanly");
	mock_df_fail_create = 0;
	CHECK(mock_df_live_instances == 0, "no leaked engine");
}

static void test_mute_record_render(void)
{
	/* Mute fades out within 10 ms and back in, without clicks. */
	{
		en_core_t *core = en_core_create();
		const size_t total = 48000;
		float *in = malloc(total * sizeof(float));
		float *out = calloc(total, sizeof(float));
		for (size_t n = 0; n < total; n++)
			in[n] = tone(n + 1, 200.0);
		struct en_core_params p;
		en_core_default_params(&p);
		size_t pushed = 0, pulled = 0;
		while (pulled < total) {
			if (pulled == 19200) {
				p.muted = true;
				en_core_set_params(core, &p);
			} else if (pulled == 33600) {
				p.muted = false;
				en_core_set_params(core, &p);
			}
			while (pushed < pulled + 2000 && pushed < total) {
				en_core_push(core, in + pushed, 480);
				pushed += 480;
			}
			en_core_pull(core, out + pulled, 480);
			pulled += 480;
		}
		/* The parameter takes effect when the frame is processed, which
		 * is a few thousand samples earlier than it is played. Look for a
		 * stretch of silence somewhere in between. */
		size_t silent = 0, best = 0;
		for (size_t n = 19200; n < 40000; n++) {
			silent = out[n] == 0.0f ? silent + 1 : 0;
			if (silent > best)
				best = silent;
		}
		CHECK(best > 9000, "muted stretch %zu samples", best);
		float max_step = 0.0f;
		for (size_t n = 9600; n < total; n++)
			max_step = fmaxf(max_step, fabsf(out[n] - out[n - 1]));
		const float sine_step = (float)(0.5 * 2.0 * PI * 200.0 / 48000.0);
		CHECK(max_step < sine_step * 1.05f, "no click: %f vs %f", max_step, sine_step);
		CHECK(fabsf(out[total - 100]) > 0.0f || fabsf(out[total - 101]) > 0.0f, "audible again");
		free(in);
		free(out);
		en_core_free(core);
	}

	/* Recording the raw microphone. */
	{
		en_core_t *core = en_core_create();
		struct en_core_params p;
		en_core_default_params(&p);
		p.muted = true; /* records even while muted */
		en_core_set_params(core, &p);
		bool done = true;
		CHECK(en_core_record_take(core, NULL) == NULL, "nothing to take");
		CHECK(en_core_record_start(core, 1000), "start");
		CHECK(en_core_record_progress(core, &done) == 0 && !done, "empty at start");
		float chunk[300];
		for (size_t i = 0; i < 300; i++)
			chunk[i] = (float)i / 1000.0f;
		chunk[5] = NAN;
		en_core_push(core, chunk, 300);
		CHECK(en_core_record_progress(core, &done) == 300 && !done, "300 so far");
		CHECK(en_core_record_take(core, NULL) == NULL, "not finished yet");
		for (int k = 0; k < 4; k++)
			en_core_push(core, chunk, 300);
		CHECK(en_core_record_progress(core, &done) == 1000 && done, "complete");
		size_t n = 0;
		float *rec = en_core_record_take(core, &n);
		CHECK(rec && n == 1000, "taken %zu", n);
		if (rec) {
			CHECK(rec[0] == 0.0f && rec[299] == 0.299f && rec[300] == 0.0f && rec[999] == chunk[99], "raw samples");
			CHECK(rec[5] == 0.0f, "NaN cleaned");
			free(rec);
		}
		CHECK(en_core_record_take(core, NULL) == NULL, "only once");
		CHECK(en_core_record_start(core, 500), "again");
		en_core_record_cancel(core);
		CHECK(en_core_record_progress(core, &done) == 0 && !done, "cancelled");
		CHECK(en_core_record_start(core, 500), "and again");
		en_core_free(core); /* frees an unfinished recording */
	}

	/* Offline rendering: aligned with the input, same as live. */
	{
		const size_t total = 10000;
		float *in = malloc(total * sizeof(float));
		float *out = malloc(total * sizeof(float));
		for (size_t n = 0; n < total; n++)
			in[n] = tone(n + 1, 300.0);
		struct en_core_params p;
		en_core_default_params(&p);
		p.muted = true; /* ignored */
		CHECK(en_core_render(&p, in, out, total), "render");
		float maxdiff = 0.0f;
		for (size_t n = 0; n < total; n++)
			maxdiff = fmaxf(maxdiff, fabsf(out[n] - in[n]));
		CHECK(maxdiff < 1e-6f, "mock render is the input, diff %g", maxdiff);

		/* With compressor and make-up the level changes. */
		p.dyn.comp = true;
		p.dyn.comp_threshold_db = -30.0f;
		p.dyn.comp_ratio = 4.0f;
		p.dyn.comp_makeup_db = 0.0f;
		CHECK(en_core_render(&p, in, out, total), "render compressed");
		float a = 0.0f, b = 0.0f;
		for (size_t n = total / 2; n < total; n++) {
			a = fmaxf(a, fabsf(in[n]));
			b = fmaxf(b, fabsf(out[n]));
		}
		CHECK(b < a * 0.5f, "compressed %f vs %f", b, a);
		free(in);
		free(out);
	}
}

static void test_monitor_and_latency(void)
{
	/* The monitor gets the same audio as the output, independently. */
	{
		en_core_t *core = en_core_create();
		const size_t total = 48000;
		float *in = malloc(total * sizeof(float));
		float *out = calloc(total, sizeof(float));
		float *mon = calloc(total, sizeof(float));
		for (size_t n = 0; n < total; n++)
			in[n] = tone(n + 1, 300.0);
		float probe[480];
		CHECK(en_core_monitor_pull(core, probe, 480) == 0, "monitor off: nothing");
		CHECK(probe[0] == 0.0f && probe[479] == 0.0f, "monitor off: silence");
		en_core_set_monitor(core, true);
		size_t pushed = 0, pulled = 0;
		while (pulled < total) {
			while (pushed < pulled + 2400 && pushed < total) {
				en_core_push(core, in + pushed, 480);
				pushed += 480;
			}
			en_core_pull(core, out + pulled, 480);
			en_core_monitor_pull(core, mon + pulled, 480);
			pulled += 480;
		}
		float diff = 0.0f, level = 0.0f;
		for (size_t n = 0; n < total; n++) {
			diff = fmaxf(diff, fabsf(out[n] - mon[n]));
			level = fmaxf(level, fabsf(mon[n]));
		}
		CHECK(level > 0.4f, "monitor carries the audio: %f", level);
		CHECK(diff < 1e-6f, "monitor equals the output: %g", diff);

		/* A monitor that stops reading does not disturb the output. */
		float tail[480];
		for (int k = 0; k < 400; k++) {
			en_core_push(core, in + (k % 90) * 480, 480);
			en_core_pull(core, tail, 480);
		}
		struct en_core_stats st;
		en_core_get_stats(core, &st);
		CHECK(st.overruns == 0, "output unaffected by a stalled monitor (%llu overruns)", (unsigned long long)st.overruns);
		en_core_set_monitor(core, false);
		CHECK(en_core_monitor_pull(core, probe, 480) == 0, "monitor off again");
		free(in);
		free(out);
		free(mon);
		en_core_free(core);
	}

	/* Low latency: a smaller buffer, and the reported latency shrinks. */
	{
		size_t latency[2], buffered[2];
		for (int low = 0; low < 2; low++) {
			en_core_t *core = en_core_create();
			en_core_set_low_latency(core, low != 0);
			float buf[480];
			for (size_t n = 0; n < 480; n++)
				buf[n] = tone(n + 1, 200.0);
			/* Output asks in steps of 480, input comes the same way. */
			for (int k = 0; k < 8; k++)
				en_core_push(core, buf, 480);
			for (int k = 0; k < 300; k++) {
				en_core_push(core, buf, 480);
				en_core_pull(core, buf, 480);
			}
			struct en_core_stats st;
			en_core_get_stats(core, &st);
			latency[low] = st.latency;
			buffered[low] = st.buffered;
			CHECK(st.underruns == 0, "no underruns (low %d)", low);
			en_core_free(core);
		}
		CHECK(buffered[1] <= 480 * 3, "low latency buffer %zu", buffered[1]);
		CHECK(latency[1] < latency[0], "latency %zu -> %zu", latency[0], latency[1]);

		/* Switching while running drops to the lower level at once. */
		en_core_t *core = en_core_create();
		float buf[480] = {0};
		for (int k = 0; k < 12; k++)
			en_core_push(core, buf, 480);
		for (int k = 0; k < 200; k++) {
			en_core_push(core, buf, 480);
			en_core_pull(core, buf, 480);
		}
		en_core_set_low_latency(core, true);
		struct en_core_stats st;
		en_core_get_stats(core, &st);
		CHECK(st.buffered <= 480 * 2, "dropped to the low level: %zu", st.buffered);
		for (int k = 0; k < 200; k++) {
			en_core_push(core, buf, 480);
			en_core_pull(core, buf, 480);
		}
		en_core_get_stats(core, &st);
		CHECK(st.underruns == 0, "keeps running after the switch");
		en_core_free(core);
	}
}

/* Strength of one frequency in a signal (amplitude). */
static float tone_level(const float *x, size_t n, double hz)
{
	double re = 0.0, im = 0.0;
	for (size_t i = 0; i < n; i++) {
		const double a = 2.0 * 3.14159265358979 * hz * (double)i / 48000.0;
		re += x[i] * cos(a);
		im += x[i] * sin(a);
	}
	return (float)(2.0 * sqrt(re * re + im * im) / (double)n);
}

static float *bleep_run(int effect, float word, bool press, bool muted)
{
	en_core_t *core = en_core_create();
	struct en_core_params p;
	en_core_default_params(&p);
	p.vfx.enabled = effect != EN_VFX_NONE;
	p.vfx.effect = effect;
	p.muted = muted;
	en_core_set_params(core, &p);
	en_core_reset(core);
	float *out = calloc(480 * 300, sizeof(float));
	float buf[480];
	for (size_t f = 0; f < 300; f++) {
		const bool held = f >= 100 && f < 150;
		if (press && (f == 100 || f == 150)) {
			p.bleep = held;
			en_core_set_params(core, &p);
		}
		for (size_t i = 0; i < 480; i++) {
			const double t = (double)(f * 480 + i) / 48000.0;
			buf[i] = held ? word * (float)sin(2.0 * 3.14159265358979 * 700.0 * t)
				      : 0.2f * (float)sin(2.0 * 3.14159265358979 * 300.0 * t);
		}
		en_core_push(core, buf, 480);
		en_core_pull(core, out + f * 480, 480);
	}
	en_core_free(core);
	return out;
}

static float max_diff(const float *a, const float *b, size_t n)
{
	float m = 0.0f;
	for (size_t i = 0; i < n; i++)
		m = fmaxf(m, fabsf(a[i] - b[i]));
	return m;
}

/* Censor tone: whatever is said while the key is held leaves no trace in the
 * output, not even as an echo: it sounds the same as if nothing was said. */
static void test_bleep(void)
{
	const size_t n = 480 * 300;
	const int fx[] = {EN_VFX_NONE, EN_VFX_ECHO, EN_VFX_HALL, EN_VFX_CHOIR};
	for (size_t k = 0; k < sizeof(fx) / sizeof(fx[0]); k++) {
		float *word = bleep_run(fx[k], 0.3f, true, false);
		float *silent = bleep_run(fx[k], 0.0f, true, false);
		float *open = bleep_run(fx[k], 0.3f, false, false);
		float *open_silent = bleep_run(fx[k], 0.0f, false, false);
		CHECK(max_diff(open, open_silent, n) > 0.1f, "effect %d: without the key the word is heard", fx[k]);
		const float leak = max_diff(word, silent, n);
		CHECK(leak < 1e-4f, "effect %d: the word never gets out, %g", fx[k], leak);
		CHECK(tone_level(word + 480 * 115, 480 * 30, 1000.0) > 0.19f, "effect %d: tone is there", fx[k]);
		CHECK(tone_level(word + 480 * 200, 480 * 50, 1000.0) < 0.003f, "effect %d: tone ends", fx[k]);
		float back = 0.0f;
		for (size_t i = 480 * 200; i < n; i++)
			back = fmaxf(back, fabsf(word[i]));
		CHECK(back > 0.08f, "effect %d: voice is back, %g", fx[k], back);
		if (fx[k] == EN_VFX_NONE) {
			float jump = 0.0f;
			for (size_t i = 480 * 20; i < n; i++)
				jump = fmaxf(jump, fabsf(word[i] - word[i - 1]));
			CHECK(jump < 0.06f, "no clicks, step %g", jump);
		}
		free(word);
		free(silent);
		free(open);
		free(open_silent);
	}
	/* Muted wins: no tone. */
	float *m = bleep_run(EN_VFX_NONE, 0.3f, true, true);
	float pk = 0.0f;
	for (size_t i = 0; i < n; i++)
		pk = fmaxf(pk, fabsf(m[i]));
	CHECK(pk == 0.0f, "muted: no tone, %g", pk);
	free(m);
}

int main(void)
{
	test_basic();
	test_bypass_keeps_timing();
	test_toggle_is_smooth();
	test_drift();
	test_underrun_and_recovery();
	test_overrun();
	test_params_and_eq();
	test_engine_failure_and_bad_input();
	test_mute_record_render();
	test_monitor_and_latency();
	test_bleep();

	printf("%d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
