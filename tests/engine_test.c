/* Runs the real DeepFilterNet engine (the Rust library in deepfilter/)
 * through its C interface and checks that it behaves as the plugin expects:
 * it starts, reports sane parameters, suppresses noise, honours the
 * attenuation limit, has the delay it reports and is faster than real time.
 *
 * Usage: easynoise-engine-test [noisy.wav clean.wav]
 *
 * With the two optional recordings (the same speech with and without noise,
 * 48 kHz mono 16 bit, as shipped in the DeepFilterNet repository under
 * assets/) it also checks that speech survives while the noise is removed.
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

/* Reads a 16 bit PCM mono WAV file. Returns NULL if it is not one. */
static float *read_wav(const char *path, size_t *frames, unsigned int *rate)
{
	FILE *file = fopen(path, "rb");
	unsigned char header[12];
	unsigned char chunk[8];
	unsigned char fmt[16];
	int have_fmt = 0;
	float *samples = NULL;

	*frames = 0;
	*rate = 0;
	if (!file)
		return NULL;

	if (fread(header, 1, 12, file) != 12 || memcmp(header, "RIFF", 4) != 0 || memcmp(header + 8, "WAVE", 4) != 0) {
		fclose(file);
		return NULL;
	}

	while (fread(chunk, 1, 8, file) == 8) {
		const unsigned long size = (unsigned long)chunk[4] | ((unsigned long)chunk[5] << 8) |
					   ((unsigned long)chunk[6] << 16) | ((unsigned long)chunk[7] << 24);

		if (memcmp(chunk, "fmt ", 4) == 0 && size >= 16) {
			if (fread(fmt, 1, 16, file) != 16)
				break;
			const unsigned int format = fmt[0] | (fmt[1] << 8);
			const unsigned int channels = fmt[2] | (fmt[3] << 8);
			const unsigned int bits = fmt[14] | (fmt[15] << 8);
			*rate = (unsigned int)fmt[4] | ((unsigned int)fmt[5] << 8) | ((unsigned int)fmt[6] << 16) |
				((unsigned int)fmt[7] << 24);
			if (format != 1 || channels != 1 || bits != 16)
				break;
			have_fmt = 1;
			if (fseek(file, (long)(size - 16 + (size & 1)), SEEK_CUR) != 0)
				break;
		} else if (memcmp(chunk, "data", 4) == 0 && have_fmt) {
			const size_t count = size / 2;
			unsigned char *raw = malloc(size ? size : 1);
			if (fread(raw, 1, size, file) == size) {
				samples = malloc((count ? count : 1) * sizeof(float));
				for (size_t i = 0; i < count; i++) {
					const int value = (int)(short)((unsigned)raw[2 * i] | ((unsigned)raw[2 * i + 1] << 8));
					samples[i] = (float)value / 32768.0f;
				}
				*frames = count;
			}
			free(raw);
			break;
		} else {
			if (fseek(file, (long)(size + (size & 1)), SEEK_CUR) != 0)
				break;
		}
	}

	fclose(file);
	return samples;
}

/* Scale-invariant signal-to-distortion ratio of "estimate" against "target" in dB. */
static double si_sdr(const float *estimate, const float *target, size_t n)
{
	double dot = 0.0;
	double target_energy = 0.0;
	double signal = 0.0;
	double residual = 0.0;

	for (size_t i = 0; i < n; i++) {
		dot += (double)estimate[i] * (double)target[i];
		target_energy += (double)target[i] * (double)target[i];
	}
	if (target_energy <= 0.0)
		return -200.0;

	const double alpha = dot / target_energy;
	for (size_t i = 0; i < n; i++) {
		const double projected = alpha * (double)target[i];
		const double error = (double)estimate[i] - projected;
		signal += projected * projected;
		residual += error * error;
	}
	if (residual <= 0.0)
		return 200.0;
	if (signal <= 0.0)
		return -200.0;
	return 10.0 * log10(signal / residual);
}

/* Real speech with real noise: the result must be much closer to the clean
 * recording than the noisy input is, i.e. speech is kept and noise removed. */
static void speech_test(const char *noisy_path, const char *clean_path)
{
	size_t noisy_frames = 0;
	size_t clean_frames = 0;
	unsigned int noisy_rate = 0;
	unsigned int clean_rate = 0;
	float *noisy = read_wav(noisy_path, &noisy_frames, &noisy_rate);
	float *clean = read_wav(clean_path, &clean_frames, &clean_rate);

	CHECK(noisy != NULL, "could not read %s", noisy_path);
	CHECK(clean != NULL, "could not read %s", clean_path);
	if (!noisy || !clean) {
		free(noisy);
		free(clean);
		return;
	}
	CHECK(noisy_rate == 48000 && clean_rate == 48000, "recordings are not 48 kHz");
	CHECK(noisy_frames == clean_frames && noisy_frames > 48000 * 4, "recordings do not match (%d / %d frames)",
	      (int)noisy_frames, (int)clean_frames);

	en_df_t *st = en_df_create();
	CHECK(st != NULL, "could not create a second engine");
	if (st && noisy_frames == clean_frames && noisy_frames > 48000 * 4) {
		const size_t hop = en_df_hop_size(st);
		const size_t delay = en_df_delay_samples(st);
		const size_t frames = noisy_frames / hop;
		const size_t total = frames * hop;
		float *enhanced = calloc(total, sizeof(float));
		int ok = 1;

		for (size_t f = 0; f < frames && ok; f++)
			ok = en_df_process(st, noisy + f * hop, enhanced + f * hop) == 0;
		CHECK(ok, "processing the recording failed");

		/* Skip the first second, line the output up with the input. */
		const size_t start = 48000;
		const size_t n = total - delay - start;
		const double before = si_sdr(noisy + start, clean + start, n);
		const double after = si_sdr(enhanced + start + delay, clean + start, n);

		/* Where does the output line up best with the clean recording? */
		long best_lag = 0;
		double best = -1e30;
		for (long lag = (long)delay - 960; lag <= (long)delay + 960; lag++) {
			const double v = si_sdr(enhanced + start + lag, clean + start, 48000 * 3);
			if (v > best) {
				best = v;
				best_lag = lag;
			}
		}

		/* Level change in pauses (clean recording silent) and during speech. */
		double pause_in = 0.0, pause_out = 0.0, speech_in = 0.0, speech_out = 0.0;
		size_t pauses = 0, speeches = 0;
		for (size_t f = start / hop; (f + 1) * hop + delay <= total; f++) {
			const double ce = energy(clean + f * hop, hop);
			const double ne = energy(noisy + f * hop, hop);
			const double ee = energy(enhanced + f * hop + delay, hop);
			if (ce < 1e-7) {
				pause_in += ne;
				pause_out += ee;
				pauses++;
			} else if (ce > 1e-3) {
				speech_in += ne;
				speech_out += ee;
				speeches++;
			}
		}
		const double pause_reduction = 10.0 * log10((pause_in + 1e-30) / (pause_out + 1e-30));
		const double speech_change = 10.0 * log10((speech_out + 1e-30) / (speech_in + 1e-30));

		/* Quality second by second: no part of the recording may get worse. */
		double worst_second = 1e30;
		for (size_t sec = 1; (sec + 1) * 48000 + delay <= total; sec++) {
			const double sec_before = si_sdr(noisy + sec * 48000, clean + sec * 48000, 48000);
			const double sec_after = si_sdr(enhanced + sec * 48000 + delay, clean + sec * 48000, 48000);
			printf("engine:   second %2d: quality before %5.1f dB, after %5.1f dB\n", (int)sec, sec_before,
			       sec_after);
			if (sec_after - sec_before < worst_second)
				worst_second = sec_after - sec_before;
		}

		printf("engine: speech recording, quality before %.1f dB, after %.1f dB (SI-SDR)\n", before, after);
		printf("engine: noise in %d pause frames reduced by %.1f dB, level of %d speech frames changed by %.1f dB\n",
		       (int)pauses, pause_reduction, (int)speeches, speech_change);
		printf("engine: output lines up with the clean recording at %ld samples (expected %d)\n", best_lag,
		       (int)delay);

		CHECK(after >= before + 8.0, "speech quality only improved from %.1f dB to %.1f dB", before, after);
		CHECK(after >= 15.0, "speech quality after filtering is only %.1f dB", after);
		CHECK(worst_second >= 3.0, "one second of the recording only changed by %.1f dB", worst_second);
		CHECK(pauses > 50 && pause_reduction >= 15.0, "noise in pauses only reduced by %.1f dB", pause_reduction);
		CHECK(speeches > 50 && speech_change > -3.0 && speech_change < 1.0,
		      "speech level changed by %.1f dB", speech_change);
		CHECK(best_lag == (long)delay, "output lines up at %ld samples instead of %d", best_lag, (int)delay);

		free(enhanced);
	}

	en_df_free(st);
	free(noisy);
	free(clean);
}

int main(int argc, char **argv)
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

	/* 6. Real speech, if recordings were supplied. */
	if (argc >= 3)
		speech_test(argv[1], argv[2]);
	else
		printf("engine: no recordings given, speech test skipped\n");

	printf("engine test: %d failure(s)\n", failures);
	return failures ? 1 : 0;
}
