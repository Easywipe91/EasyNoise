/* Runs the real DeepFilterNet engine (the Rust library in deepfilter/)
 * through its C interface and checks that it behaves as the plugin expects:
 * it starts, reports sane parameters, suppresses noise, honours the
 * attenuation limit, has the delay it reports and is faster than real time.
 *
 * Built and executed by the GitHub Actions workflow. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../src/easynoise-df.h"

static int failures;

#define CHECK(cond, ...)                             \
	do {                                         \
		if (!(cond)) {                       \
			failures++;                  \
			printf("FAIL: ");            \
			printf(__VA_ARGS__);         \
			printf("\n");                \
		}                                    \
	} while (0)

static double now_seconds(void)
{
	struct timespec ts;
	timespec_get(&ts, TIME_UTC);
	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static unsigned int noise_seed = 2463534242u;

static float white_noise(float amplitude)
{
	noise_seed = noise_seed * 1664525u + 1013904223u;
	return amplitude * (float)((double)(noise_seed >> 8) / 8388608.0 - 1.0);
}

static double energy(const float *x, size_t n)
{
	double e = 0.0;
	for (size_t i = 0; i < n; i++)
		e += (double)x[i] * (double)x[i];
	return e / (double)(n ? n : 1);
}

/* Processes "frames" frames of white noise; returns the noise reduction in dB
 * measured over the second half. Optionally keeps input and output. */
static double run_noise(en_df_t *st, size_t hop, size_t frames, float *keep_in, float *keep_out)
{
	float *in = malloc(hop * sizeof(float));
	float *out = malloc(hop * sizeof(float));
	double e_in = 0.0;
	double e_out = 0.0;
	int all_finite = 1;

	for (size_t f = 0; f < frames; f++) {
		for (size_t i = 0; i < hop; i++)
			in[i] = white_noise(0.1f);
		memset(out, 0, hop * sizeof(float));

		const int rc = en_df_process(st, in, out);
		CHECK(rc == 0, "en_df_process failed at frame %d", (int)f);
		if (rc != 0)
			break;

		for (size_t i = 0; i < hop; i++) {
			if (!isfinite(out[i]) || fabsf(out[i]) > 4.0f)
				all_finite = 0;
		}
		if (f >= frames / 2) {
			e_in += energy(in, hop);
			e_out += energy(out, hop);
		}
		if (keep_in)
			memcpy(keep_in + f * hop, in, hop * sizeof(float));
		if (keep_out)
			memcpy(keep_out + f * hop, out, hop * sizeof(float));
	}

	CHECK(all_finite, "output contains invalid or absurdly large samples");
	free(in);
	free(out);

	if (e_out <= 0.0)
		return 200.0;
	return 10.0 * log10(e_in / e_out);
}

int main(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);

	/* NULL must be accepted everywhere. */
	CHECK(en_df_hop_size(NULL) == 0, "hop size of NULL");
	CHECK(en_df_sample_rate(NULL) == 0, "sample rate of NULL");
	CHECK(en_df_delay_samples(NULL) == 0, "delay of NULL");
	CHECK(en_df_clone(NULL) == NULL, "clone of NULL");
	CHECK(en_df_process(NULL, NULL, NULL) != 0, "process with NULL");
	en_df_set_atten_lim(NULL, 10.0f);
	en_df_set_post_filter(NULL, 0.02f);
	en_df_free(NULL);

	double t0 = now_seconds();
	en_df_t *st = en_df_create();
	const double create_seconds = now_seconds() - t0;
	CHECK(st != NULL, "en_df_create returned NULL");
	if (!st) {
		printf("engine test: %d failure(s)\n", failures);
		return 1;
	}

	const size_t hop = en_df_hop_size(st);
	const size_t rate = en_df_sample_rate(st);
	const size_t delay = en_df_delay_samples(st);
	printf("engine: hop %d samples, %d Hz, delay %d samples, created in %.0f ms\n", (int)hop, (int)rate,
	       (int)delay, create_seconds * 1000.0);
	CHECK(hop == 480, "unexpected hop size %d", (int)hop);
	CHECK(rate == 48000, "unexpected sample rate %d", (int)rate);
	CHECK(delay > 0 && delay < 4800, "unexpected delay %d", (int)delay);
	CHECK(create_seconds < 20.0, "creating the engine took too long");

	t0 = now_seconds();
	en_df_t *copy = en_df_clone(st);
	const double clone_seconds = now_seconds() - t0;
	CHECK(copy != NULL, "en_df_clone returned NULL");
	printf("engine: copy created in %.0f ms\n", clone_seconds * 1000.0);

	/* 1. Noise suppression and speed: 6 seconds of white noise. */
	const size_t frames = 600;
	float *in1 = malloc(frames * hop * sizeof(float));
	float *out1 = malloc(frames * hop * sizeof(float));
	float *out2 = malloc(frames * hop * sizeof(float));

	const unsigned int seed = noise_seed;
	t0 = now_seconds();
	const double reduction = run_noise(st, hop, frames, in1, out1);
	const double process_seconds = now_seconds() - t0;
	const double audio_seconds = (double)(frames * hop) / (double)rate;
	const double rtf = process_seconds / audio_seconds;

	printf("engine: white noise reduced by %.1f dB\n", reduction);
	printf("engine: %.2f s of audio processed in %.2f s (real-time factor %.3f)\n", audio_seconds, process_seconds,
	       rtf);
	CHECK(reduction >= 10.0, "noise was only reduced by %.1f dB", reduction);
	CHECK(rtf < 0.5, "engine is too slow for real-time use (factor %.3f)", rtf);

	/* 2. The copy must be independent and behave identically. */
	if (copy) {
		noise_seed = seed;
		run_noise(copy, hop, frames, NULL, out2);
		size_t different = 0;
		for (size_t i = 0; i < frames * hop; i++)
			if (out1[i] != out2[i])
				different++;
		CHECK(different == 0, "copy produced different output (%d samples)", (int)different);
	}

	/* 3. Attenuation limit: with a 6 dB limit the noise must only drop by about 6 dB. */
	en_df_set_atten_lim(st, 6.0f);
	const double limited = run_noise(st, hop, 400, NULL, NULL);
	printf("engine: with 6 dB limit noise reduced by %.1f dB\n", limited);
	CHECK(limited > 3.0 && limited < 9.0, "6 dB limit gave %.1f dB reduction", limited);

	/* 4. Post filter can be switched on and off without breaking anything. */
	en_df_set_atten_lim(st, 100.0f);
	en_df_set_post_filter(st, 0.02f);
	const double with_pf = run_noise(st, hop, 400, NULL, NULL);
	printf("engine: with post filter noise reduced by %.1f dB\n", with_pf);
	CHECK(with_pf >= 10.0, "post filter run only reduced noise by %.1f dB", with_pf);
	en_df_set_post_filter(st, 0.0f);

	/* 5. Delay: with a 1 dB limit most of the input passes through, so the
	 * lag with the highest correlation between input and output is the
	 * delay of the engine. It must match what the engine reports, because
	 * the plugin corrects the audio timestamps by that amount. */
	en_df_set_atten_lim(st, 1.0f);
	run_noise(st, hop, 300, in1, out1);
	{
		const size_t n = 300 * hop;
		const size_t start = 100 * hop;
		const size_t span = 100 * hop;
		size_t best_lag = 0;
		double best = -1e30;
		for (size_t lag = 0; lag < 4800; lag++) {
			double acc = 0.0;
			for (size_t i = start; i < start + span && i + lag < n; i++)
				acc += (double)in1[i] * (double)out1[i + lag];
			if (acc > best) {
				best = acc;
				best_lag = lag;
			}
		}
		printf("engine: measured delay %d samples (reported %d)\n", (int)best_lag, (int)delay);
		CHECK(best_lag == delay, "measured delay %d differs from reported delay %d", (int)best_lag, (int)delay);
	}

	free(in1);
	free(out1);
	free(out2);
	en_df_free(copy);
	en_df_free(st);

	printf("engine test: %d failure(s)\n", failures);
	return failures ? 1 : 0;
}
