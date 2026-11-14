/* End-to-end test: starts the real libobs (audio only, no window), loads the
 * built plugin exactly like OBS does, puts the EasyNoise filter on an audio
 * source and pushes audio through it.
 *
 * Usage: easynoise-obs-test <plugin binary> <plugin data dir> <sample rate> <locale>
 *
 * Built and executed by the GitHub Actions workflow. */

#include <obs.h>
#include <util/base.h>
#include <util/bmem.h>
#include <util/platform.h>

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
static int plugin_errors;
static int plugin_ready_logged;

#define CHECK(cond, ...)                             \
	do {                                         \
		if (!(cond)) {                       \
			failures++;                  \
			printf("FAIL: ");            \
			printf(__VA_ARGS__);         \
			printf("\n");                \
		}                                    \
	} while (0)

static void log_handler(int level, const char *format, va_list args, void *param)
{
	char line[4096];
	(void)param;

	vsnprintf(line, sizeof(line), format, args);
	if (strstr(line, "[easynoise]")) {
		if (level <= LOG_ERROR)
			plugin_errors++;
		if (strstr(line, "DeepFilterNet ready"))
			plugin_ready_logged++;
		printf("  obs log: %s\n", line);
	} else if (level <= LOG_WARNING) {
		printf("  obs log: %s\n", line);
	}
}

/* ---- a minimal audio source to hang the filters on ---- */

static const char *test_input_name(void *unused)
{
	(void)unused;
	return "EasyNoise test input";
}

static void *test_input_create(obs_data_t *settings, obs_source_t *source)
{
	(void)settings;
	return source;
}

static void test_input_destroy(void *data)
{
	(void)data;
}

static struct obs_source_info test_input = {
	.id = "easynoise_test_input",
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_AUDIO,
	.get_name = test_input_name,
	.create = test_input_create,
	.destroy = test_input_destroy,
};

/* ---- a filter that records what EasyNoise hands on ---- */

struct capture {
	uint64_t frames;
	uint64_t packets;
	uint64_t first_ts;
	uint64_t last_ts;
	int ts_in_order;
	int samples_valid;
	int measure;
	double energy;
	uint64_t energy_frames;
};

static struct capture cap;
static size_t cap_channels;

static const char *test_capture_name(void *unused)
{
	(void)unused;
	return "EasyNoise test capture";
}

static void *test_capture_create(obs_data_t *settings, obs_source_t *source)
{
	(void)settings;
	return source;
}

static void test_capture_destroy(void *data)
{
	(void)data;
}

static struct obs_audio_data *test_capture_filter_audio(void *data, struct obs_audio_data *audio)
{
	(void)data;

	if (cap.packets == 0)
		cap.first_ts = audio->timestamp;
	else if (audio->timestamp <= cap.last_ts)
		cap.ts_in_order = 0;
	cap.last_ts = audio->timestamp;
	cap.packets++;
	cap.frames += audio->frames;

	for (size_t c = 0; c < cap_channels; c++) {
		const float *samples = (const float *)audio->data[c];
		if (!samples) {
			cap.samples_valid = 0;
			continue;
		}
		for (uint32_t i = 0; i < audio->frames; i++) {
			if (!isfinite(samples[i]) || fabsf(samples[i]) > 4.0f)
				cap.samples_valid = 0;
			if (cap.measure)
				cap.energy += (double)samples[i] * (double)samples[i];
		}
	}
	if (cap.measure)
		cap.energy_frames += audio->frames;

	return audio;
}

static struct obs_source_info test_capture = {
	.id = "easynoise_test_capture",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_AUDIO,
	.get_name = test_capture_name,
	.create = test_capture_create,
	.destroy = test_capture_destroy,
	.filter_audio = test_capture_filter_audio,
};

/* ---- audio feeding ---- */

static unsigned int noise_seed = 2463534242u;

static float white_noise(float amplitude)
{
	noise_seed = noise_seed * 1664525u + 1013904223u;
	return amplitude * (float)((double)(noise_seed >> 8) / 8388608.0 - 1.0);
}

struct feeder {
	obs_source_t *source;
	uint32_t rate;
	uint32_t packet_frames;
	uint64_t next_ts;
	uint64_t first_ts;
	uint64_t frames;
	double energy;
	uint64_t energy_frames;
	float *left;
	float *right;
};

/* Feeds "seconds" of stereo white noise in packets, like an audio device would. */
static void feed(struct feeder *f, double seconds, int measure)
{
	const uint64_t total = (uint64_t)(seconds * (double)f->rate);
	uint64_t done = 0;

	cap.measure = measure;

	while (done < total) {
		struct obs_source_audio audio;

		for (uint32_t i = 0; i < f->packet_frames; i++) {
			f->left[i] = white_noise(0.1f);
			f->right[i] = white_noise(0.1f);
			if (measure)
				f->energy += (double)f->left[i] * (double)f->left[i] +
					     (double)f->right[i] * (double)f->right[i];
		}
		if (measure)
			f->energy_frames += f->packet_frames;

		memset(&audio, 0, sizeof(audio));
		audio.data[0] = (const uint8_t *)f->left;
		audio.data[1] = (const uint8_t *)f->right;
		audio.frames = f->packet_frames;
		audio.speakers = SPEAKERS_STEREO;
		audio.format = AUDIO_FORMAT_FLOAT_PLANAR;
		audio.samples_per_sec = f->rate;
		audio.timestamp = f->next_ts;

		if (f->frames == 0)
			f->first_ts = audio.timestamp;

		obs_source_output_audio(f->source, &audio);

		f->frames += f->packet_frames;
		f->next_ts += (uint64_t)f->packet_frames * 1000000000ULL / f->rate;
		done += f->packet_frames;
	}

	cap.measure = 0;
}

static double reduction_db(struct feeder *f)
{
	const double in = f->energy / (double)(f->energy_frames ? f->energy_frames : 1);
	const double out = cap.energy / (double)(cap.energy_frames ? cap.energy_frames : 1);

	f->energy = 0.0;
	f->energy_frames = 0;
	cap.energy = 0.0;
	cap.energy_frames = 0;

	if (out <= 0.0)
		return 200.0;
	return 10.0 * log10(in / out);
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);

	if (argc < 5) {
		printf("usage: %s <plugin binary> <plugin data dir> <sample rate> <locale>\n", argv[0]);
		return 2;
	}

	const char *plugin_path = argv[1];
	const char *plugin_data = argv[2];
	const uint32_t rate = (uint32_t)atoi(argv[3]);
	const char *locale = argv[4];

	printf("obs test: plugin %s, %d Hz, locale %s\n", plugin_path, (int)rate, locale);

	base_set_log_handler(log_handler, NULL);

	if (!obs_startup(locale, NULL, NULL)) {
		printf("FAIL: obs_startup failed\n");
		return 1;
	}

	struct obs_audio_info audio_info;
	memset(&audio_info, 0, sizeof(audio_info));
	audio_info.samples_per_sec = rate;
	audio_info.speakers = SPEAKERS_STEREO;
	if (!obs_reset_audio(&audio_info)) {
		printf("FAIL: obs_reset_audio failed\n");
		return 1;
	}

	obs_register_source(&test_input);
	obs_register_source(&test_capture);

	/* Load the plugin the same way OBS does. */
	obs_module_t *module = NULL;
	const int code = obs_open_module(&module, plugin_path, plugin_data);
	CHECK(code == MODULE_SUCCESS, "obs_open_module failed with code %d", code);
	if (code != MODULE_SUCCESS || !module) {
		printf("obs test: %d failure(s)\n", failures);
		return 1;
	}
	CHECK(obs_init_module(module), "obs_init_module failed");

	const char *display_name = obs_source_get_display_name("easynoise_filter");
	printf("obs test: filter is listed as \"%s\"\n", display_name ? display_name : "(null)");
	CHECK(display_name != NULL, "filter type is not registered");
	if (display_name) {
		if (strcmp(locale, "de-DE") == 0)
			CHECK(strcmp(display_name, "EasyNoise KI-Rauschunterdr\xc3\xbc"
						   "ckung") == 0,
			      "German name not loaded");
		else
			CHECK(strcmp(display_name, "EasyNoise AI Noise Suppression") == 0, "English name not loaded");
	}

	obs_source_t *source = obs_source_create_private("easynoise_test_input", "input", NULL);
	obs_source_t *filter = obs_source_create_private("easynoise_filter", "easynoise", NULL);
	obs_source_t *capture = obs_source_create_private("easynoise_test_capture", "capture", NULL);
	CHECK(source != NULL, "could not create test source");
	CHECK(filter != NULL, "could not create EasyNoise filter");
	CHECK(capture != NULL, "could not create capture filter");
	if (!source || !filter || !capture) {
		printf("obs test: %d failure(s)\n", failures);
		return 1;
	}
	CHECK(plugin_ready_logged == 1, "the engine did not report that it is ready");

	/* Default settings and the settings dialog. */
	obs_data_t *settings = obs_source_get_settings(filter);
	CHECK(obs_data_get_int(settings, "attenuation_db") == 100, "unexpected default attenuation");
	CHECK(!obs_data_get_bool(settings, "post_filter"), "unexpected default post filter");
	CHECK(!obs_data_get_bool(settings, "eq_enabled"), "equalizer must be off by default");
	CHECK(obs_data_get_double(settings, "eq_bass") == 3.0, "unexpected default equalizer setting");
	obs_data_release(settings);

	obs_properties_t *props = obs_source_properties(filter);
	CHECK(props != NULL, "no properties");
	if (props) {
		CHECK(obs_properties_get(props, "attenuation_db") != NULL, "attenuation slider missing");
		CHECK(obs_properties_get(props, "post_filter") != NULL, "post filter checkbox missing");
		CHECK(obs_properties_get(props, "engine_status") == NULL, "engine failure notice is shown");
		CHECK(obs_properties_get(props, "eq_enabled") != NULL, "equalizer group missing");
		CHECK(obs_properties_get(props, "eq_low_cut") != NULL, "equalizer low cut missing");
		CHECK(obs_properties_get(props, "eq_bass") != NULL, "equalizer bass slider missing");
		CHECK(obs_properties_get(props, "eq_low_mid") != NULL, "equalizer low-mid slider missing");
		CHECK(obs_properties_get(props, "eq_presence") != NULL, "equalizer presence slider missing");
		CHECK(obs_properties_get(props, "eq_treble") != NULL, "equalizer treble slider missing");
		obs_properties_destroy(props);
	}

	/* Filters run in the order they were added: EasyNoise first, then the capture. */
	cap_channels = 2;
	memset(&cap, 0, sizeof(cap));
	cap.ts_in_order = 1;
	cap.samples_valid = 1;
	obs_source_filter_add(source, filter);
	obs_source_filter_add(source, capture);

	struct feeder f;
	memset(&f, 0, sizeof(f));
	f.source = source;
	f.rate = rate;
	f.packet_frames = rate / 100; /* 10 ms packets */
	f.next_ts = os_gettime_ns();
	f.left = malloc(f.packet_frames * sizeof(float));
	f.right = malloc(f.packet_frames * sizeof(float));

	/* 1. Full suppression. */
	feed(&f, 3.0, 0);
	feed(&f, 3.0, 1);
	const double full = reduction_db(&f);
	printf("obs test: white noise reduced by %.1f dB\n", full);
	CHECK(full >= 10.0, "noise was only reduced by %.1f dB", full);

	/* 2. Changing the setting while running must take effect. */
	settings = obs_data_create();
	obs_data_set_int(settings, "attenuation_db", 6);
	obs_source_update(filter, settings);
	obs_data_release(settings);
	feed(&f, 2.0, 0);
	feed(&f, 3.0, 1);
	const double limited = reduction_db(&f);
	printf("obs test: with 6 dB limit noise reduced by %.1f dB\n", limited);
	CHECK(limited > 3.0 && limited < 9.0, "6 dB limit gave %.1f dB reduction", limited);

	/* 3. Post filter switched on, limit back to maximum. */
	settings = obs_data_create();
	obs_data_set_int(settings, "attenuation_db", 100);
	obs_data_set_bool(settings, "post_filter", true);
	obs_source_update(filter, settings);
	obs_data_release(settings);
	feed(&f, 2.0, 0);
	feed(&f, 2.0, 1);
	const double with_pf = reduction_db(&f);
	printf("obs test: with post filter noise reduced by %.1f dB\n", with_pf);
	CHECK(with_pf >= 10.0, "post filter run only reduced noise by %.1f dB", with_pf);

	/* 4. Equalizer. With a 6 dB limit half of the input passes through, so
	 * the equalizer has something to work on: cutting the highs by 12 dB
	 * must lower the level of white noise clearly, boosting must raise it. */
	settings = obs_data_create();
	obs_data_set_int(settings, "attenuation_db", 6);
	obs_data_set_bool(settings, "post_filter", false);
	obs_data_set_bool(settings, "eq_enabled", true);
	obs_data_set_bool(settings, "eq_low_cut", false);
	obs_data_set_double(settings, "eq_bass", 0.0);
	obs_data_set_double(settings, "eq_low_mid", 0.0);
	obs_data_set_double(settings, "eq_presence", -12.0);
	obs_data_set_double(settings, "eq_treble", -12.0);
	obs_source_update(filter, settings);
	obs_data_release(settings);
	feed(&f, 2.0, 0);
	feed(&f, 2.0, 1);
	const double eq_cut = reduction_db(&f);
	printf("obs test: 6 dB limit plus treble cut reduces noise by %.1f dB\n", eq_cut);
	CHECK(eq_cut > limited + 3.0, "equalizer cut had no effect (%.1f dB vs %.1f dB)", eq_cut, limited);

	settings = obs_data_create();
	obs_data_set_double(settings, "eq_presence", 12.0);
	obs_data_set_double(settings, "eq_treble", 12.0);
	obs_source_update(filter, settings);
	obs_data_release(settings);
	feed(&f, 2.0, 0);
	feed(&f, 2.0, 1);
	const double eq_boost = reduction_db(&f);
	printf("obs test: 6 dB limit plus treble boost reduces noise by %.1f dB\n", eq_boost);
	CHECK(eq_boost < limited - 3.0, "equalizer boost had no effect (%.1f dB vs %.1f dB)", eq_boost, limited);

	/* 5. Bookkeeping: nothing lost, packets in order, timestamps corrected by the latency. */
	const int64_t held_back = (int64_t)f.frames - (int64_t)cap.frames;
	const int64_t ts_shift_us = ((int64_t)f.first_ts - (int64_t)cap.first_ts) / 1000;
	printf("obs test: %d frames in, %d frames out in %d packets, first timestamp shifted by %d us\n", (int)f.frames,
	       (int)cap.frames, (int)cap.packets, (int)ts_shift_us);
	CHECK(held_back >= 0 && held_back <= 4096, "%d frames went missing", (int)held_back);
	CHECK(cap.ts_in_order, "timestamps are not strictly increasing");
	CHECK(cap.samples_valid, "output contains invalid samples");
	CHECK(ts_shift_us >= 29000 && ts_shift_us <= 36000, "timestamp shift of %d us is not the expected ~30 ms",
	      (int)ts_shift_us);
	CHECK(plugin_errors == 0, "the plugin logged %d error(s)", plugin_errors);

	free(f.left);
	free(f.right);

	/* Tear everything down the way OBS does and look for leaks. */
	obs_source_filter_remove(source, filter);
	obs_source_filter_remove(source, capture);
	obs_source_release(filter);
	obs_source_release(capture);
	obs_source_release(source);
	obs_shutdown();

	const long leaks = bnum_allocs();
	printf("obs test: %ld memory leak(s) reported by libobs\n", leaks);
	CHECK(leaks == 0, "memory leaks detected");

	printf("obs test: %d failure(s)\n", failures);
	return failures ? 1 : 0;
}
