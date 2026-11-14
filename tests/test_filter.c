/* Exercises the real filter source (src/easynoise-filter.c) against a delay
 * line standing in for DeepFilterNet. Because that stand-in only delays the
 * audio, every sample that goes into the filter must come out again
 * unchanged and in order - any lost, duplicated or misplaced sample, any
 * wrong packet size or timestamp is detected. */

#include <obs-module.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/easynoise-eq.h"
#include "mock.h"

extern struct obs_source_info easynoise_filter;

static int checks;
static int failures;
static const char *current_test = "";

#define CHECK(cond, ...)                                                    \
	do {                                                                \
		checks++;                                                   \
		if (!(cond)) {                                              \
			failures++;                                         \
			if (failures <= 40) {                               \
				fprintf(stderr, "FAIL [%s] ", current_test); \
				fprintf(stderr, __VA_ARGS__);               \
				fprintf(stderr, "\n");                      \
			}                                                   \
		}                                                           \
	} while (0)

/* ---------------------------------------------------------------- */

enum signal_type { SIGNAL_NOISE, SIGNAL_SINE };

struct run {
	size_t channels;
	uint32_t rate;

	float *in[MAX_AV_PLANES];
	size_t in_len;
	float *out[MAX_AV_PLANES];
	size_t out_len;
	size_t capacity;

	uint32_t *in_frames;
	uint64_t *in_ts;
	size_t in_packets;
	uint32_t *out_frames;
	uint64_t *out_ts;
	size_t out_packets;
	size_t packet_capacity;

	size_t null_returns;
	size_t passthrough_returns;
	uint32_t max_packet;
	uint64_t next_ts;
	uint32_t seed;
	enum signal_type signal;
};

static void run_init(struct run *r, size_t channels, uint32_t rate, enum signal_type signal)
{
	memset(r, 0, sizeof(*r));
	r->channels = channels;
	r->rate = rate;
	r->signal = signal;
	r->seed = 12345;
	r->next_ts = 5000000000ULL;
}

static void run_free(struct run *r)
{
	for (size_t c = 0; c < MAX_AV_PLANES; c++) {
		free(r->in[c]);
		free(r->out[c]);
	}
	free(r->in_frames);
	free(r->in_ts);
	free(r->out_frames);
	free(r->out_ts);
}

static void run_reserve(struct run *r, size_t samples)
{
	if (r->in_len + samples > r->capacity || r->out_len + samples > r->capacity) {
		r->capacity = (r->capacity + samples) * 2;
		for (size_t c = 0; c < r->channels; c++) {
			r->in[c] = realloc(r->in[c], r->capacity * sizeof(float));
			r->out[c] = realloc(r->out[c], r->capacity * sizeof(float));
		}
	}
	if (r->in_packets + 1 > r->packet_capacity) {
		r->packet_capacity = (r->packet_capacity + 16) * 2;
		r->in_frames = realloc(r->in_frames, r->packet_capacity * sizeof(uint32_t));
		r->in_ts = realloc(r->in_ts, r->packet_capacity * sizeof(uint64_t));
		r->out_frames = realloc(r->out_frames, r->packet_capacity * sizeof(uint32_t));
		r->out_ts = realloc(r->out_ts, r->packet_capacity * sizeof(uint64_t));
	}
}

static float next_sample(struct run *r, size_t channel, size_t index)
{
	if (r->signal == SIGNAL_SINE) {
		const double freq = 440.0 + 110.0 * (double)channel;
		return (float)(0.5 * sin(2.0 * 3.14159265358979323846 * freq * (double)index / (double)r->rate));
	}
	r->seed = r->seed * 1664525u + 1013904223u;
	return (float)((double)(r->seed >> 8) / 8388608.0 - 1.0);
}

/* Sends one packet through the filter and records what comes back.
 * Returns the pointer the filter returned. */
static struct obs_audio_data *run_packet(struct run *r, void *filter, uint32_t frames)
{
	struct obs_audio_data audio;
	struct obs_audio_data *result;

	memset(&audio, 0, sizeof(audio));
	run_reserve(r, frames);

	/* Exactly sized heap blocks: reading past the end or keeping the
	 * pointer after the call would be caught by the address sanitizer. */
	for (size_t c = 0; c < r->channels; c++) {
		float *buf = malloc((frames ? frames : 1) * sizeof(float));
		for (uint32_t i = 0; i < frames; i++) {
			buf[i] = next_sample(r, c, r->in_len + i);
			r->in[c][r->in_len + i] = buf[i];
		}
		audio.data[c] = (uint8_t *)buf;
	}
	audio.frames = frames;
	audio.timestamp = r->next_ts;

	r->in_frames[r->in_packets] = frames;
	r->in_ts[r->in_packets] = audio.timestamp;
	r->in_packets++;
	r->in_len += frames;
	r->next_ts += r->rate ? (uint64_t)frames * 1000000000ULL / r->rate : 0;
	if (frames > r->max_packet)
		r->max_packet = frames;

	result = easynoise_filter.filter_audio(filter, &audio);

	if (!result) {
		r->null_returns++;
	} else {
		if (result == &audio)
			r->passthrough_returns++;

		run_reserve(r, result->frames);
		for (size_t c = 0; c < r->channels; c++) {
			CHECK(result->data[c] != NULL, "output plane %d is NULL", (int)c);
			if (result->data[c])
				memcpy(r->out[c] + r->out_len, result->data[c], result->frames * sizeof(float));
		}
		r->out_frames[r->out_packets] = result->frames;
		r->out_ts[r->out_packets] = result->timestamp;
		r->out_packets++;
		r->out_len += result->frames;
	}

	for (size_t c = 0; c < r->channels; c++)
		free(audio.data[c]);

	return result;
}

static uint32_t rnd_state = 987654321u;
static uint32_t rnd(uint32_t max)
{
	rnd_state = rnd_state * 1103515245u + 12345u;
	return (rnd_state >> 8) % max;
}

static void *create_filter(uint32_t rate, uint32_t channels)
{
	stub_sample_rate = rate;
	stub_channels = channels;
	return easynoise_filter.create(NULL, NULL);
}

static void destroy_and_check_leaks(void *filter)
{
	easynoise_filter.destroy(filter);
	CHECK(stub_live_allocations == 0, "%ld OBS allocations leaked", stub_live_allocations);
	CHECK(mock_df_live_instances == 0, "%d engine instances leaked", mock_df_live_instances);
	CHECK(stub_live_resamplers == 0, "%d resamplers leaked", stub_live_resamplers);
}

/* Packet sizes and timestamps of the output must mirror the input. */
static void check_packets(const struct run *r, uint64_t latency_ns)
{
	CHECK(r->out_packets <= r->in_packets, "more packets out (%d) than in (%d)", (int)r->out_packets,
	      (int)r->in_packets);
	for (size_t i = 0; i < r->out_packets && i < r->in_packets; i++) {
		CHECK(r->out_frames[i] == r->in_frames[i], "packet %d: %d frames out, %d in", (int)i,
		      (int)r->out_frames[i], (int)r->in_frames[i]);
		CHECK(r->out_ts[i] == r->in_ts[i] - latency_ns, "packet %d: timestamp off by %lld ns", (int)i,
		      (long long)(r->out_ts[i] - (r->in_ts[i] - latency_ns)));
	}
}

/* ---------------------------------------------------------------- */

/* 48 kHz: output must be bit-identical to the input, delayed by the engine delay. */
static void test_exact(const char *name, uint32_t channels, uint32_t packets, uint32_t fixed_size, uint32_t max_size)
{
	struct run r;
	current_test = name;

	void *filter = create_filter(48000, channels);
	const size_t eff_channels = channels > MAX_AV_PLANES ? MAX_AV_PLANES : channels;
	run_init(&r, eff_channels, 48000, SIGNAL_NOISE);

	for (uint32_t p = 0; p < packets; p++) {
		const uint32_t frames = fixed_size ? fixed_size : 1 + rnd(max_size);
		struct obs_audio_data *res = run_packet(&r, filter, frames);
		CHECK(r.passthrough_returns == 0, "filter returned the input packet instead of processed audio");
		(void)res;
	}

	check_packets(&r, (uint64_t)MOCK_DELAY * 1000000000ULL / MOCK_RATE);

	for (size_t c = 0; c < r.channels; c++) {
		size_t bad = 0;
		for (size_t k = 0; k < r.out_len; k++) {
			const float expected = k < MOCK_DELAY ? 0.0f : r.in[c][k - MOCK_DELAY];
			if (r.out[c][k] != expected)
				bad++;
		}
		CHECK(bad == 0, "channel %d: %d of %d samples differ from the delayed input", (int)c, (int)bad,
		      (int)r.out_len);
	}

	CHECK(r.out_len > 0, "no audio came out");
	/* At most one packet is handed back per call (as in the filter that
	 * ships with OBS), so a few packets can be pending - but the amount
	 * must stay small and must not grow with the length of the stream. */
	if (fixed_size)
		CHECK(r.in_len - r.out_len <= (size_t)MOCK_HOP + 2 * (size_t)fixed_size,
		      "too much audio held back: %d samples", (int)(r.in_len - r.out_len));
	else
		CHECK(r.in_len - r.out_len <= 4 * ((size_t)MOCK_HOP + (size_t)r.max_packet),
		      "too much audio held back: %d samples", (int)(r.in_len - r.out_len));
	if (fixed_size && fixed_size % MOCK_HOP == 0)
		CHECK(r.null_returns == 0, "packets aligned to the frame size must never be held back (%d were)",
		      (int)r.null_returns);
	CHECK(stub_error_logs == 0, "unexpected error log");

	run_free(&r);
	destroy_and_check_leaks(filter);
}

/* Other sample rates: audio is resampled to 48 kHz and back. The stand-in
 * resampler interpolates linearly, so compare with a small tolerance. */
static void test_resampled(const char *name, uint32_t rate, uint32_t channels, uint32_t packets, uint32_t fixed_size,
			   uint32_t max_size)
{
	struct run r;
	current_test = name;

	void *filter = create_filter(rate, channels);
	run_init(&r, channels, rate, SIGNAL_SINE);

	for (uint32_t p = 0; p < packets; p++) {
		const uint32_t frames = fixed_size ? fixed_size : 1 + rnd(max_size);
		run_packet(&r, filter, frames);
	}
	CHECK(r.passthrough_returns == 0, "filter returned the input packet instead of processed audio");

	check_packets(&r, (uint64_t)MOCK_DELAY * 1000000000ULL / MOCK_RATE);

	/* Engine delay expressed in samples at the OBS rate. */
	const double delay = (double)MOCK_DELAY * (double)rate / (double)MOCK_RATE;
	const size_t settle = (size_t)delay + 64;

	for (size_t c = 0; c < r.channels; c++) {
		size_t bad = 0;
		double worst = 0.0;
		for (size_t k = settle; k < r.out_len; k++) {
			const double src = (double)k - delay;
			const size_t i0 = (size_t)src;
			const double frac = src - (double)i0;
			const double expected = (double)r.in[c][i0] +
						((double)r.in[c][i0 + 1 < r.in_len ? i0 + 1 : i0] - (double)r.in[c][i0]) * frac;
			const double err = fabs((double)r.out[c][k] - expected);
			if (err > worst)
				worst = err;
			if (err > 0.01)
				bad++;
		}
		CHECK(bad == 0, "channel %d: %d samples off (worst error %.4f)", (int)c, (int)bad, worst);
	}

	CHECK(r.out_len > settle, "not enough audio came out (%d samples)", (int)r.out_len);
	const size_t hop_at_obs_rate = (size_t)((double)MOCK_HOP * (double)rate / (double)MOCK_RATE) + 1;
	CHECK(r.in_len - r.out_len <= 4 * (hop_at_obs_rate + (size_t)r.max_packet) + 64,
	      "too much audio held back: %d samples", (int)(r.in_len - r.out_len));
	CHECK(stub_error_logs == 0, "unexpected error log");

	run_free(&r);
	destroy_and_check_leaks(filter);
}

/* If the engine cannot be set up, audio must pass through untouched. */
static void test_setup_failure(const char *name, uint32_t rate, uint32_t channels, int *fail_flag)
{
	struct run r;
	current_test = name;

	if (fail_flag)
		*fail_flag = 1;
	void *filter = create_filter(rate, channels);
	if (fail_flag)
		*fail_flag = 0;

	CHECK(stub_error_logs > 0, "setup failure was not logged");
	stub_error_logs = 0;
	CHECK(mock_df_live_instances == 0, "engine instances left behind after failed setup");
	CHECK(stub_live_resamplers == 0, "resamplers left behind after failed setup");

	run_init(&r, channels > MAX_AV_PLANES ? MAX_AV_PLANES : channels, rate, SIGNAL_NOISE);
	for (uint32_t p = 0; p < 50; p++)
		run_packet(&r, filter, 1 + rnd(1000));

	CHECK(r.passthrough_returns == r.in_packets, "audio was not passed through unchanged");
	CHECK(easynoise_filter.get_properties(filter) != NULL, "no properties");

	run_free(&r);
	destroy_and_check_leaks(filter);
}

/* If the engine fails while running, the unprocessed audio must be used. */
static void test_process_failure(void)
{
	struct run r;
	current_test = "engine fails while processing";

	void *filter = create_filter(48000, 2);
	run_init(&r, 2, 48000, SIGNAL_NOISE);

	mock_df_fail_process = 1;
	for (uint32_t p = 0; p < 200; p++)
		run_packet(&r, filter, 1 + rnd(1500));
	mock_df_fail_process = 0;

	check_packets(&r, (uint64_t)MOCK_DELAY * 1000000000ULL / MOCK_RATE);
	for (size_t c = 0; c < r.channels; c++) {
		size_t bad = 0;
		for (size_t k = 0; k < r.out_len; k++)
			if (r.out[c][k] != r.in[c][k])
				bad++;
		CHECK(bad == 0, "channel %d: %d samples differ from the input", (int)c, (int)bad);
	}
	CHECK(stub_error_logs == 1, "failure should be logged exactly once, was logged %d times", stub_error_logs);
	stub_error_logs = 0;

	run_free(&r);
	destroy_and_check_leaks(filter);
}

/* If the resampler fails while running, the stream must stay consistent. */
static void test_resample_failure(void)
{
	struct run r;
	current_test = "resampler fails while processing";

	void *filter = create_filter(44100, 2);
	run_init(&r, 2, 44100, SIGNAL_SINE);

	for (uint32_t p = 0; p < 300; p++) {
		stub_resampler_fail_resample = (p >= 100 && p < 200);
		run_packet(&r, filter, 1 + rnd(1500));
	}
	stub_resampler_fail_resample = 0;

	check_packets(&r, (uint64_t)MOCK_DELAY * 1000000000ULL / MOCK_RATE);
	CHECK(r.in_len - r.out_len <= 4 * ((size_t)MOCK_HOP + (size_t)r.max_packet) + 64,
	      "too much audio held back: %d samples", (int)(r.in_len - r.out_len));

	run_free(&r);
	destroy_and_check_leaks(filter);
}

/* A jump in the timestamps starts a new stream: old audio is dropped. */
static void test_timestamp_jump(void)
{
	struct run r;
	current_test = "timestamp jump";

	void *filter = create_filter(48000, 2);
	run_init(&r, 2, 48000, SIGNAL_NOISE);

	for (uint32_t p = 0; p < 20; p++)
		run_packet(&r, filter, 333);

	const size_t packets_before = r.out_packets;
	r.next_ts += 5000000000ULL;

	const size_t first_new = r.in_packets;
	size_t first_new_out = 0;
	int found = 0;
	for (uint32_t p = 0; p < 40; p++) {
		struct obs_audio_data *res = run_packet(&r, filter, 500);
		if (res && !found) {
			found = 1;
			first_new_out = r.out_packets - 1;
		}
	}

	CHECK(found, "no output after the jump");
	CHECK(first_new_out >= packets_before, "bookkeeping error");
	if (found) {
		/* The first packet after the jump must describe the first packet of the new stream. */
		CHECK(r.out_frames[first_new_out] == 500, "first packet after jump has %d frames",
		      (int)r.out_frames[first_new_out]);
		CHECK(r.out_ts[first_new_out] ==
			      r.in_ts[first_new] - (uint64_t)MOCK_DELAY * 1000000000ULL / MOCK_RATE,
		      "first packet after jump has a wrong timestamp");
	}

	/* Backwards jump as well. */
	r.next_ts -= 3000000000ULL;
	for (uint32_t p = 0; p < 40; p++)
		run_packet(&r, filter, 480);

	run_free(&r);
	destroy_and_check_leaks(filter);
}

static void test_odd_packets(void)
{
	current_test = "empty and incomplete packets";

	void *filter = create_filter(48000, 2);
	struct obs_audio_data audio;
	float samples[16] = {0};

	memset(&audio, 0, sizeof(audio));
	audio.timestamp = 1000;
	CHECK(easynoise_filter.filter_audio(filter, &audio) == &audio, "empty packet was not passed through");

	audio.frames = 16;
	audio.data[0] = (uint8_t *)samples;
	audio.data[1] = NULL;
	CHECK(easynoise_filter.filter_audio(filter, &audio) == &audio,
	      "packet with a missing channel was not passed through");

	destroy_and_check_leaks(filter);
}

static void test_settings(void)
{
	struct run r;
	current_test = "settings";

	stub_setting_attenuation = 40;
	stub_setting_post_filter = 1;
	void *filter = create_filter(48000, 2);
	run_init(&r, 2, 48000, SIGNAL_NOISE);

	run_packet(&r, filter, 480);
	CHECK(mock_df_last_atten == 40.0f, "attenuation not applied (%f)", mock_df_last_atten);
	CHECK(fabsf(mock_df_last_beta - 0.02f) < 1e-6f, "post filter not applied (%f)", mock_df_last_beta);

	stub_setting_attenuation = 500;
	stub_setting_post_filter = 0;
	easynoise_filter.update(filter, NULL);
	run_packet(&r, filter, 480);
	CHECK(mock_df_last_atten == 100.0f, "attenuation not clamped to maximum (%f)", mock_df_last_atten);
	CHECK(mock_df_last_beta == 0.0f, "post filter not switched off (%f)", mock_df_last_beta);

	stub_setting_attenuation = -5;
	easynoise_filter.update(filter, NULL);
	run_packet(&r, filter, 480);
	CHECK(mock_df_last_atten == 6.0f, "attenuation not clamped to minimum (%f)", mock_df_last_atten);

	stub_setting_attenuation = 100;

	CHECK(easynoise_filter.get_properties(filter) != NULL, "no properties");
	CHECK(easynoise_filter.get_properties(NULL) != NULL, "no properties without instance");
	easynoise_filter.get_defaults(NULL);
	CHECK(easynoise_filter.get_name(NULL) != NULL, "no name");
	CHECK(strcmp(easynoise_filter.id, "easynoise_filter") == 0, "unexpected id");
	CHECK(easynoise_filter.type == OBS_SOURCE_TYPE_FILTER, "not a filter");
	CHECK(easynoise_filter.output_flags == OBS_SOURCE_AUDIO, "not an audio filter");

	run_free(&r);
	destroy_and_check_leaks(filter);
}

/* With the equalizer on, the output must be exactly what the equalizer
 * makes of the delayed input - no matter how the audio is cut into packets. */
static void test_equalizer(const char *name, uint32_t rate_unused, uint32_t channels, uint32_t max_size)
{
	struct run r;
	struct en_eq reference;
	struct en_eq_settings settings;
	current_test = name;
	(void)rate_unused;

	stub_setting_eq_enabled = 1;
	stub_setting_eq_low_cut = 1;
	stub_setting_eq_bass = 4.0;
	stub_setting_eq_low_mid = -3.0;
	stub_setting_eq_presence = 3.5;
	stub_setting_eq_treble = 2.0;

	void *filter = create_filter(48000, channels);
	run_init(&r, channels, 48000, SIGNAL_NOISE);

	for (uint32_t p = 0; p < 1500; p++)
		run_packet(&r, filter, 1 + rnd(max_size));

	check_packets(&r, (uint64_t)MOCK_DELAY * 1000000000ULL / MOCK_RATE);

	memset(&settings, 0, sizeof(settings));
	settings.enabled = true;
	settings.low_cut = true;
	settings.bass_db = 4.0;
	settings.low_mid_db = -3.0;
	settings.presence_db = 3.5;
	settings.treble_db = 2.0;
	memset(&reference, 0, sizeof(reference));
	en_eq_configure(&reference, &settings, 48000.0);

	float *expected = malloc((r.out_len ? r.out_len : 1) * sizeof(float));
	const size_t eq_len = r.out_len;
	for (size_t c = 0; c < r.channels; c++) {
		size_t bad = 0;
		size_t unchanged = 0;
		for (size_t k = 0; k < r.out_len; k++)
			expected[k] = k < MOCK_DELAY ? 0.0f : r.in[c][k - MOCK_DELAY];
		for (size_t k = MOCK_DELAY; k < r.out_len; k++)
			if (r.out[c][k] == expected[k])
				unchanged++;
		en_eq_process(&reference, c, expected, r.out_len);
		for (size_t k = 0; k < r.out_len; k++)
			if (r.out[c][k] != expected[k])
				bad++;
		CHECK(bad == 0, "channel %d: %d of %d samples differ from the equalized input", (int)c, (int)bad,
		      (int)r.out_len);
		CHECK(unchanged < r.out_len / 100, "channel %d: equalizer had no effect", (int)c);
	}
	free(expected);

	/* Switched off while running: from then on the audio is only delayed again. */
	stub_setting_eq_enabled = 0;
	easynoise_filter.update(filter, NULL);
	for (uint32_t p = 0; p < 300; p++)
		run_packet(&r, filter, 1 + rnd(max_size));
	for (size_t c = 0; c < r.channels; c++) {
		size_t bad = 0;
		for (size_t k = eq_len; k < r.out_len; k++)
			if (r.out[c][k] != r.in[c][k - MOCK_DELAY])
				bad++;
		CHECK(bad == 0, "channel %d: %d samples still altered after switching the equalizer off", (int)c,
		      (int)bad);
	}
	CHECK(r.out_len > eq_len, "no audio after switching the equalizer off");

	/* Out-of-range and invalid values must be limited, not crash. */
	stub_setting_eq_enabled = 1;
	stub_setting_eq_bass = 1e9;
	stub_setting_eq_low_mid = -1e9;
	stub_setting_eq_presence = NAN;
	stub_setting_eq_treble = INFINITY;
	easynoise_filter.update(filter, NULL);
	for (uint32_t p = 0; p < 100; p++)
		run_packet(&r, filter, 480);
	for (size_t c = 0; c < r.channels; c++) {
		size_t invalid = 0;
		for (size_t k = 0; k < r.out_len; k++)
			if (!isfinite(r.out[c][k]) || fabsf(r.out[c][k]) > 64.0f)
				invalid++;
		CHECK(invalid == 0, "channel %d: %d invalid samples with extreme settings", (int)c, (int)invalid);
	}

	stub_setting_eq_enabled = 0;
	stub_setting_eq_low_cut = 0;
	stub_setting_eq_bass = 0.0;
	stub_setting_eq_low_mid = 0.0;
	stub_setting_eq_presence = 0.0;
	stub_setting_eq_treble = 0.0;
	CHECK(stub_error_logs == 0, "unexpected error log");

	run_free(&r);
	destroy_and_check_leaks(filter);
}

int main(void)
{
	test_exact("48 kHz stereo, 10 ms packets", 2, 3000, 480, 0);
	test_exact("48 kHz stereo, 20 ms packets", 2, 1500, 960, 0);
	test_exact("48 kHz stereo, 1024 sample packets", 2, 2000, 1024, 0);
	test_exact("48 kHz stereo, 441 sample packets", 2, 2000, 441, 0);
	test_exact("48 kHz stereo, single sample packets", 2, 5000, 1, 0);
	test_exact("48 kHz stereo, random packets up to 2000", 2, 4000, 0, 2000);
	test_exact("48 kHz stereo, random packets up to 100", 2, 6000, 0, 100);
	test_exact("48 kHz stereo, random packets up to 20000", 2, 400, 0, 20000);
	test_exact("48 kHz stereo, long run of random packets", 2, 60000, 0, 300);
	test_exact("48 kHz mono, random packets", 1, 3000, 0, 1500);
	test_exact("48 kHz 5.1, random packets", 6, 2000, 0, 1500);
	test_exact("48 kHz 7 channels, random packets", 7, 1000, 0, 1500);
	test_exact("48 kHz 7.1, random packets", 8, 2000, 0, 1500);
	test_exact("48 kHz, more channels than supported", 12, 500, 0, 1500);

	test_resampled("44.1 kHz stereo, 441 sample packets", 44100, 2, 3000, 441, 0);
	test_resampled("44.1 kHz stereo, 1024 sample packets", 44100, 2, 2000, 1024, 0);
	test_resampled("44.1 kHz stereo, random packets", 44100, 2, 4000, 0, 2000);
	test_resampled("44.1 kHz stereo, small random packets", 44100, 2, 6000, 0, 64);
	test_resampled("44.1 kHz stereo, long run of 441 sample packets", 44100, 2, 60000, 441, 0);
	test_resampled("44.1 kHz mono, random packets", 44100, 1, 3000, 0, 1500);
	test_resampled("44.1 kHz 5.1, random packets", 44100, 6, 1500, 0, 1500);
	test_resampled("96 kHz stereo, random packets", 96000, 2, 3000, 0, 3000);
	test_resampled("32 kHz stereo, random packets", 32000, 2, 3000, 0, 1500);

	test_setup_failure("engine cannot be created", 48000, 2, &mock_df_fail_create);
	test_setup_failure("engine cannot be copied", 48000, 2, &mock_df_fail_clone);
	test_setup_failure("resampler cannot be created", 44100, 2, &stub_resampler_fail_create);
	test_setup_failure("unsupported channel layout with resampling", 44100, 7, NULL);
	test_setup_failure("no channels", 48000, 0, NULL);
	test_setup_failure("no sample rate", 0, 2, NULL);

	test_equalizer("equalizer, stereo, random packets", 48000, 2, 2000);
	test_equalizer("equalizer, stereo, small packets", 48000, 2, 64);
	test_equalizer("equalizer, mono", 48000, 1, 1500);
	test_equalizer("equalizer, 7.1", 48000, 8, 1500);

	test_process_failure();
	test_resample_failure();
	test_timestamp_jump();
	test_odd_packets();
	test_settings();

	printf("%d checks, %d failed, %ld frames processed\n", checks, failures, mock_df_frames_processed);
	return failures ? 1 : 0;
}
