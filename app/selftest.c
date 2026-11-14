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

#include "selftest.h"

#include "en_core.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PI 3.14159265358979323846
#define SECONDS 6

static int g_failures = 0;
static FILE *g_report = NULL;

#define EXPECT(cond, ...)                                       \
	do {                                                    \
		if (cond) {                                     \
			fprintf(g_report, "  ok    ");              \
		} else {                                        \
			fprintf(g_report, "  FAIL  ");              \
			g_failures++;                           \
		}                                               \
		fprintf(g_report, __VA_ARGS__);                 \
		fprintf(g_report, "\n");                        \
	} while (0)

static double now_seconds(void)
{
	struct timespec ts;
	timespec_get(&ts, TIME_UTC);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static double rms_db(const float *x, size_t from, size_t to)
{
	double sum = 0.0;
	for (size_t i = from; i < to; i++)
		sum += (double)x[i] * (double)x[i];
	sum /= (double)(to - from);
	return 10.0 * log10(sum + 1e-20);
}

/* 0-2 s noise only, 2-4 s noise plus a voice-like tone, 4-6 s noise only. */
static void make_signal(float *x, size_t rate)
{
	uint32_t state = 12345u;
	const size_t total = rate * SECONDS;
	for (size_t n = 0; n < total; n++) {
		state ^= state << 13;
		state ^= state >> 17;
		state ^= state << 5;
		const double noise = ((double)state / 4294967296.0 - 0.5) * 0.2;
		double voice = 0.0;
		const double t = (double)n / (double)rate;
		if (t >= 2.0 && t < 4.0) {
			const double envelope = 0.5 + 0.5 * sin(2.0 * PI * 3.0 * t);
			for (int h = 1; h <= 8; h++)
				voice += sin(2.0 * PI * 140.0 * h * t) / (double)h;
			voice *= 0.15 * envelope;
		}
		x[n] = (float)(noise + voice);
	}
}

struct run_result {
	float *out;
	size_t out_len;
	struct en_core_stats stats;
	size_t min_buffered, max_buffered;
	double elapsed;
};

/* Feeds the signal in 10 ms packets (the microphone clock runs
 * "mic_speed" times as fast as the output clock). */
static void run(en_core_t *core, const float *in, size_t in_len, double mic_speed, struct run_result *r)
{
	const size_t chunk = 480;
	const size_t out_len = in_len - 6000; /* the pipeline holds back some audio */
	r->out = calloc(out_len, sizeof(float));
	r->out_len = out_len;
	r->min_buffered = (size_t)-1;
	r->max_buffered = 0;
	if (!r->out)
		return;

	double mic_pos = 0.0;
	size_t pushed = 0, pulled = 0;
	const double t0 = now_seconds();
	while (pulled + chunk <= out_len) {
		mic_pos += (double)chunk * mic_speed;
		while (pushed + 1 <= (size_t)mic_pos && pushed < in_len) {
			size_t n = (size_t)mic_pos - pushed;
			if (n > in_len - pushed)
				n = in_len - pushed;
			en_core_push(core, in + pushed, n);
			pushed += n;
		}
		en_core_pull(core, r->out + pulled, chunk);
		pulled += chunk;

		struct en_core_stats st;
		en_core_get_stats(core, &st);
		if (pulled > 48000) {
			if (st.buffered < r->min_buffered)
				r->min_buffered = st.buffered;
			if (st.buffered > r->max_buffered)
				r->max_buffered = st.buffered;
		}
	}
	r->elapsed = now_seconds() - t0;
	en_core_get_stats(core, &r->stats);
}

int en_selftest_run(FILE *report, int check_quality)
{
	g_report = report;
	g_failures = 0;

	fprintf(report, "EasyNoise self test\n");

	double t0 = now_seconds();
	en_core_t *core = en_core_create();
	EXPECT(core != NULL, "pipeline created (model loaded in %.2f s)", now_seconds() - t0);
	if (!core)
		return 1;

	const size_t rate = en_core_sample_rate(core);
	EXPECT(rate == 48000, "sample rate %zu Hz", rate);
	if (rate != 48000) {
		en_core_free(core);
		return 1;
	}

	const size_t total = rate * SECONDS;
	float *in = malloc(total * sizeof(float));
	if (!in) {
		en_core_free(core);
		return 1;
	}
	make_signal(in, rate);

	/* 1. Filter on, microphone clock 0.03 % fast. */
	{
		struct run_result r;
		struct en_core_params p;
		en_core_default_params(&p);
		en_core_set_params(core, &p);
		run(core, in, total, 1.0003, &r);
		EXPECT(r.out != NULL, "filter on: ran %.1f s of audio in %.2f s (%.0fx real time)", (double)SECONDS,
		       r.elapsed, r.elapsed > 0 ? (double)SECONDS / r.elapsed : 0.0);
		if (r.out) {
			int bad = 0;
			for (size_t n = 0; n < r.out_len; n++)
				if (!(fabsf(r.out[n]) <= 1.0f))
					bad++;
			EXPECT(bad == 0, "filter on: all output samples valid (%d bad)", bad);
			EXPECT(r.stats.underruns == 0, "filter on: no underruns (%llu)", (unsigned long long)r.stats.underruns);
			EXPECT(r.stats.overruns == 0, "filter on: no overruns (%llu)", (unsigned long long)r.stats.overruns);
			EXPECT(r.stats.engine_errors == 0, "filter on: engine ran every frame (%llu errors)",
			       (unsigned long long)r.stats.engine_errors);
			EXPECT(r.min_buffered > 480 && r.max_buffered < 6000, "filter on: buffer stayed %zu..%zu samples",
			       r.min_buffered, r.max_buffered);

			/* Noise only, early (1.0 - 1.8 s) and late (4.6 - 5.4 s). */
			const double in_a = rms_db(in, rate * 10 / 10, rate * 18 / 10);
			const double out_a = rms_db(r.out, rate * 10 / 10, rate * 18 / 10);
			const double in_b = rms_db(in, rate * 46 / 10, rate * 54 / 10);
			const double out_b = rms_db(r.out, rate * 46 / 10, rate * 54 / 10);
			fprintf(report, "  info  noise at 1.0-1.8 s: %.1f dB in, %.1f dB out (%.1f dB reduction)\n", in_a,
				out_a, in_a - out_a);
			fprintf(report, "  info  noise at 4.6-5.4 s: %.1f dB in, %.1f dB out (%.1f dB reduction)\n", in_b,
				out_b, in_b - out_b);
			if (check_quality) {
				EXPECT(in_a - out_a > 6.0, "filter on: noise is reduced by more than 6 dB (early)");
				EXPECT(in_b - out_b > 6.0, "filter on: noise is reduced by more than 6 dB (late)");
			}
			const double voice_in = rms_db(in, rate * 25 / 10, rate * 39 / 10);
			const double voice_out = rms_db(r.out, rate * 25 / 10, rate * 39 / 10);
			fprintf(report, "  info  voice-like tone at 2.5-3.9 s: %.1f dB in, %.1f dB out\n", voice_in, voice_out);
			free(r.out);
		}
	}

	/* 2. Filter off: the microphone comes through at the same level. */
	{
		struct run_result r;
		struct en_core_params p;
		en_core_default_params(&p);
		p.enabled = false;
		en_core_reset(core);
		en_core_set_params(core, &p);
		run(core, in, total, 1.0, &r);
		EXPECT(r.out != NULL, "filter off: ran");
		if (r.out) {
			const double in_a = rms_db(in, rate * 10 / 10, rate * 18 / 10);
			const double out_a = rms_db(r.out, rate * 10 / 10, rate * 18 / 10);
			EXPECT(fabs(in_a - out_a) < 0.5, "filter off: level unchanged (%.2f dB vs %.2f dB)", in_a, out_a);
			EXPECT(r.stats.underruns == 0, "filter off: no underruns");
			free(r.out);
		}
	}

	/* 3. Equalizer on: output stays valid and the level changes. */
	{
		struct run_result r;
		struct en_core_params p;
		en_core_default_params(&p);
		p.enabled = false;
		p.eq.enabled = true;
		p.eq.low_cut = true;
		p.eq.bass_db = 6.0;
		p.eq.low_mid_db = 0.0;
		p.eq.presence_db = 6.0;
		p.eq.treble_db = 0.0;
		en_core_reset(core);
		en_core_set_params(core, &p);
		run(core, in, total, 1.0, &r);
		EXPECT(r.out != NULL, "equalizer: ran");
		if (r.out) {
			int bad = 0;
			for (size_t n = 0; n < r.out_len; n++)
				if (!(fabsf(r.out[n]) <= 1.0f))
					bad++;
			EXPECT(bad == 0, "equalizer: all output samples valid");
			const double in_a = rms_db(in, rate * 10 / 10, rate * 18 / 10);
			const double out_a = rms_db(r.out, rate * 10 / 10, rate * 18 / 10);
			EXPECT(fabs(in_a - out_a) > 0.3, "equalizer: changes the sound (%.2f dB vs %.2f dB)", in_a, out_a);
			free(r.out);
		}
	}

	free(in);
	en_core_free(core);

	fprintf(report, "%s\n", g_failures ? "SELF TEST FAILED" : "SELF TEST PASSED");
	return g_failures ? 1 : 0;
}
