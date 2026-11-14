/* Minimal stand-ins for the libobs functions used by the filter, so that the
 * real filter source can be compiled and exercised without OBS itself.
 *
 * The signatures come from the real OBS headers: if the filter used an OBS
 * function incorrectly, this would not compile. */

#include <obs-module.h>
#include <media-io/audio-resampler.h>
#include <util/platform.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mock.h"

uint32_t stub_sample_rate = 48000;
uint32_t stub_channels = 2;
long long stub_setting_attenuation = 100;
int stub_setting_post_filter = 0;
int stub_setting_eq_enabled = 0;
int stub_setting_eq_low_cut = 0;
double stub_setting_eq_bass = 0.0;
double stub_setting_eq_low_mid = 0.0;
double stub_setting_eq_presence = 0.0;
double stub_setting_eq_treble = 0.0;
int stub_resampler_fail_create = 0;
int stub_resampler_fail_resample = 0;
long stub_live_allocations = 0;
int stub_live_resamplers = 0;
int stub_error_logs = 0;

/* ---- memory ---- */

void *bmalloc(size_t size)
{
	void *ptr = malloc(size ? size : 1);
	if (!ptr)
		abort();
	stub_live_allocations++;
	return ptr;
}

void *brealloc(void *ptr, size_t size)
{
	if (!ptr)
		stub_live_allocations++;
	ptr = realloc(ptr, size ? size : 1);
	if (!ptr)
		abort();
	return ptr;
}

void bfree(void *ptr)
{
	if (ptr)
		stub_live_allocations--;
	free(ptr);
}

/* ---- logging / time ---- */

void blogva(int log_level, const char *format, va_list args)
{
	if (log_level <= LOG_ERROR)
		stub_error_logs++;
	if (getenv("EASYNOISE_TEST_VERBOSE")) {
		vfprintf(stderr, format, args);
		fputc('\n', stderr);
	}
}

uint64_t os_gettime_ns(void)
{
	static uint64_t now = 1000000000ULL;
	now += 1000000ULL;
	return now;
}

/* ---- module / settings / properties ---- */

const char *obs_module_text(const char *val)
{
	return val;
}

long long obs_data_get_int(obs_data_t *data, const char *name)
{
	UNUSED_PARAMETER(data);
	if (strcmp(name, "attenuation_db") != 0)
		abort();
	return stub_setting_attenuation;
}

bool obs_data_get_bool(obs_data_t *data, const char *name)
{
	UNUSED_PARAMETER(data);
	if (strcmp(name, "post_filter") == 0)
		return stub_setting_post_filter != 0;
	if (strcmp(name, "eq_enabled") == 0)
		return stub_setting_eq_enabled != 0;
	if (strcmp(name, "eq_low_cut") == 0)
		return stub_setting_eq_low_cut != 0;
	abort();
}

double obs_data_get_double(obs_data_t *data, const char *name)
{
	UNUSED_PARAMETER(data);
	if (strcmp(name, "eq_bass") == 0)
		return stub_setting_eq_bass;
	if (strcmp(name, "eq_low_mid") == 0)
		return stub_setting_eq_low_mid;
	if (strcmp(name, "eq_presence") == 0)
		return stub_setting_eq_presence;
	if (strcmp(name, "eq_treble") == 0)
		return stub_setting_eq_treble;
	abort();
}

void obs_data_set_default_double(obs_data_t *data, const char *name, double val)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(name);
	UNUSED_PARAMETER(val);
}

void obs_data_set_default_int(obs_data_t *data, const char *name, long long val)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(name);
	UNUSED_PARAMETER(val);
}

void obs_data_set_default_bool(obs_data_t *data, const char *name, bool val)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(name);
	UNUSED_PARAMETER(val);
}

static int dummy_props;
static int dummy_prop;

obs_properties_t *obs_properties_create(void)
{
	return (obs_properties_t *)&dummy_props;
}

obs_property_t *obs_properties_add_text(obs_properties_t *props, const char *name, const char *description,
					enum obs_text_type type)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(name);
	UNUSED_PARAMETER(description);
	UNUSED_PARAMETER(type);
	return (obs_property_t *)&dummy_prop;
}

void obs_property_text_set_info_type(obs_property_t *p, enum obs_text_info_type type)
{
	UNUSED_PARAMETER(p);
	UNUSED_PARAMETER(type);
}

obs_property_t *obs_properties_add_int_slider(obs_properties_t *props, const char *name, const char *description,
					      int min, int max, int step)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(name);
	UNUSED_PARAMETER(description);
	UNUSED_PARAMETER(min);
	UNUSED_PARAMETER(max);
	UNUSED_PARAMETER(step);
	return (obs_property_t *)&dummy_prop;
}

obs_property_t *obs_properties_add_float_slider(obs_properties_t *props, const char *name, const char *description,
						double min, double max, double step)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(name);
	UNUSED_PARAMETER(description);
	UNUSED_PARAMETER(min);
	UNUSED_PARAMETER(max);
	UNUSED_PARAMETER(step);
	return (obs_property_t *)&dummy_prop;
}

void obs_property_float_set_suffix(obs_property_t *p, const char *suffix)
{
	UNUSED_PARAMETER(p);
	UNUSED_PARAMETER(suffix);
}

obs_property_t *obs_properties_add_group(obs_properties_t *props, const char *name, const char *description,
					 enum obs_group_type type, obs_properties_t *group)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(name);
	UNUSED_PARAMETER(description);
	UNUSED_PARAMETER(type);
	UNUSED_PARAMETER(group);
	return (obs_property_t *)&dummy_prop;
}

void obs_property_int_set_suffix(obs_property_t *p, const char *suffix)
{
	UNUSED_PARAMETER(p);
	UNUSED_PARAMETER(suffix);
}

void obs_property_set_long_description(obs_property_t *p, const char *long_description)
{
	UNUSED_PARAMETER(p);
	UNUSED_PARAMETER(long_description);
}

obs_property_t *obs_properties_add_bool(obs_properties_t *props, const char *name, const char *description)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(name);
	UNUSED_PARAMETER(description);
	return (obs_property_t *)&dummy_prop;
}

/* ---- audio output ---- */

static int dummy_audio;

audio_t *obs_get_audio(void)
{
	return (audio_t *)&dummy_audio;
}

size_t audio_output_get_channels(const audio_t *audio)
{
	UNUSED_PARAMETER(audio);
	return stub_channels;
}

uint32_t audio_output_get_sample_rate(const audio_t *audio)
{
	UNUSED_PARAMETER(audio);
	return stub_sample_rate;
}

/* ---- resampler: streaming linear interpolation ----
 *
 * Like the real one it returns a varying number of frames per call and
 * keeps the output in a buffer it owns. */

struct audio_resampler {
	uint32_t in_rate;
	uint32_t out_rate;
	size_t channels;
	double pos;                      /* position of next output sample, in input samples,
	                                    relative to the start of the current input block */
	float last[MAX_AV_PLANES];       /* last input sample of the previous block */
	float *out[MAX_AV_PLANES];
	size_t out_capacity;
};

audio_resampler_t *audio_resampler_create(const struct resample_info *dst, const struct resample_info *src)
{
	if (stub_resampler_fail_create)
		return NULL;
	if (dst->format != AUDIO_FORMAT_FLOAT_PLANAR || src->format != AUDIO_FORMAT_FLOAT_PLANAR)
		abort();
	if (dst->speakers != src->speakers || dst->speakers == SPEAKERS_UNKNOWN)
		return NULL;

	audio_resampler_t *rs = calloc(1, sizeof(*rs));
	rs->in_rate = src->samples_per_sec;
	rs->out_rate = dst->samples_per_sec;
	rs->channels = get_audio_channels(dst->speakers);
	stub_live_resamplers++;
	return rs;
}

void audio_resampler_destroy(audio_resampler_t *rs)
{
	if (!rs)
		return;
	for (size_t c = 0; c < MAX_AV_PLANES; c++)
		free(rs->out[c]);
	free(rs);
	stub_live_resamplers--;
}

bool audio_resampler_resample(audio_resampler_t *rs, uint8_t *output[], uint32_t *out_frames, uint64_t *ts_offset,
			      const uint8_t *const input[], uint32_t in_frames)
{
	if (!rs || stub_resampler_fail_resample)
		return false;

	const double step = (double)rs->in_rate / (double)rs->out_rate;
	const size_t needed = (size_t)((double)in_frames / step) + 4;

	if (needed > rs->out_capacity) {
		for (size_t c = 0; c < rs->channels; c++) {
			rs->out[c] = realloc(rs->out[c], needed * sizeof(float));
			if (!rs->out[c])
				abort();
		}
		rs->out_capacity = needed;
	}

	/* Sample -1 is the last sample of the previous block. Output samples
	 * are produced while their position lies before the last input sample. */
	uint32_t produced = 0;
	double pos = rs->pos;

	while (pos < (double)in_frames - 1.0 + 1e-9 && in_frames > 0) {
		const double base = pos < 0.0 ? -1.0 : (double)(long)pos;
		const long idx = (long)base;
		const double frac = pos - base;

		for (size_t c = 0; c < rs->channels; c++) {
			const float *in = (const float *)input[c];
			const float a = idx < 0 ? rs->last[c] : in[idx];
			const float b = in[idx + 1 < (long)in_frames ? idx + 1 : (long)in_frames - 1];
			rs->out[c][produced] = (float)((double)a + ((double)b - (double)a) * frac);
		}
		produced++;
		pos += step;
		if (produced >= rs->out_capacity)
			abort();
	}

	if (in_frames > 0) {
		for (size_t c = 0; c < rs->channels; c++)
			rs->last[c] = ((const float *)input[c])[in_frames - 1];
		rs->pos = pos - (double)in_frames;
	}

	for (size_t c = 0; c < rs->channels; c++)
		output[c] = (uint8_t *)rs->out[c];

	*out_frames = produced;
	*ts_offset = 0;
	return true;
}
