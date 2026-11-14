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

/* The buffering scheme follows the noise suppression filter that ships with
 * OBS Studio (plugins/obs-filters/noise-suppress-filter.c): incoming packets
 * are queued, processed in fixed size frames and handed back with their
 * original packet sizes and latency corrected timestamps. */

#include <obs-module.h>
#include <media-io/audio-resampler.h>
#include <util/darray.h>
#include <util/deque.h>
#include <util/platform.h>
#include <util/threading.h>
#include <plugin-support.h>

#include <math.h>

#include "easynoise-df.h"
#include "easynoise-eq.h"

#define S_ATTENUATION "attenuation_db"
#define S_POST_FILTER "post_filter"
#define S_EQ_ENABLED "eq_enabled"
#define S_EQ_LOW_CUT "eq_low_cut"
#define S_EQ_BASS "eq_bass"
#define S_EQ_LOW_MID "eq_low_mid"
#define S_EQ_PRESENCE "eq_presence"
#define S_EQ_TREBLE "eq_treble"

#define TEXT_NAME obs_module_text("EasyNoise.Name")
#define TEXT_ATTENUATION obs_module_text("EasyNoise.Attenuation")
#define TEXT_ATTENUATION_DESC obs_module_text("EasyNoise.Attenuation.Description")
#define TEXT_POST_FILTER obs_module_text("EasyNoise.PostFilter")
#define TEXT_POST_FILTER_DESC obs_module_text("EasyNoise.PostFilter.Description")
#define TEXT_ENGINE_FAILED obs_module_text("EasyNoise.EngineFailed")
#define TEXT_EQ obs_module_text("EasyNoise.Equalizer")
#define TEXT_EQ_LOW_CUT obs_module_text("EasyNoise.Equalizer.LowCut")
#define TEXT_EQ_LOW_CUT_DESC obs_module_text("EasyNoise.Equalizer.LowCut.Description")
#define TEXT_EQ_BASS obs_module_text("EasyNoise.Equalizer.Bass")
#define TEXT_EQ_BASS_DESC obs_module_text("EasyNoise.Equalizer.Bass.Description")
#define TEXT_EQ_LOW_MID obs_module_text("EasyNoise.Equalizer.LowMid")
#define TEXT_EQ_LOW_MID_DESC obs_module_text("EasyNoise.Equalizer.LowMid.Description")
#define TEXT_EQ_PRESENCE obs_module_text("EasyNoise.Equalizer.Presence")
#define TEXT_EQ_PRESENCE_DESC obs_module_text("EasyNoise.Equalizer.Presence.Description")
#define TEXT_EQ_TREBLE obs_module_text("EasyNoise.Equalizer.Treble")
#define TEXT_EQ_TREBLE_DESC obs_module_text("EasyNoise.Equalizer.Treble.Description")

/* Attenuation limit in dB. The maximum means "no limit". */
#define ATTENUATION_MIN 6
#define ATTENUATION_MAX 100
#define ATTENUATION_DEFAULT 100

/* Strength used by DeepFilterNet when the post filter is switched on. */
#define POST_FILTER_BETA 0.02f

/* Equalizer gains travel between threads as whole hundredths of a dB. */
#define EQ_GAIN_SCALE 100.0
#define EQ_GAIN_COUNT 4

/* What the equalizer starts with when it is switched on: a fuller, clearer voice. */
#define EQ_DEFAULT_LOW_CUT true
#define EQ_DEFAULT_BASS 3.0
#define EQ_DEFAULT_LOW_MID -2.0
#define EQ_DEFAULT_PRESENCE 2.0
#define EQ_DEFAULT_TREBLE 1.0

#define EN_MAX_CHANNELS MAX_AUDIO_CHANNELS

struct easynoise_audio_info {
	uint32_t frames;
	uint64_t timestamp;
};

struct easynoise_data {
	obs_source_t *context;

	/* ---- set once in create(), read-only afterwards ---- */
	bool ready;
	size_t channels;
	uint32_t sample_rate; /* OBS audio sample rate */
	uint32_t model_rate;  /* sample rate the model works at */
	size_t hop;           /* samples per model frame */
	uint64_t latency_ns;  /* algorithmic delay of the model */
	en_df_t *states[EN_MAX_CHANNELS];
	audio_resampler_t *resampler_in;  /* OBS rate -> model rate */
	audio_resampler_t *resampler_out; /* model rate -> OBS rate */
	float *frame_in[EN_MAX_CHANNELS];
	float *frame_out[EN_MAX_CHANNELS];

	/* ---- written by update() (UI thread), read by the audio thread ---- */
	volatile long attenuation_db;
	volatile long post_filter;
	volatile long eq_enabled;
	volatile long eq_low_cut;
	volatile long eq_gains[EQ_GAIN_COUNT]; /* bass, low-mid, presence, treble */
	volatile bool settings_changed;

	/* ---- audio thread only ---- */
	uint64_t last_timestamp;
	uint64_t resampler_in_delay_ns;
	uint64_t resampler_out_delay_ns;
	bool process_error_logged;
	struct en_eq eq; /* applied to the processed audio, at the OBS rate */
	struct deque info_buffer;
	struct deque model_input[EN_MAX_CHANNELS];    /* at model rate */
	struct deque output_buffers[EN_MAX_CHANNELS]; /* at OBS rate */
	struct obs_audio_data output_audio;
	DARRAY(float) output_data;
};

/* -------------------------------------------------------- */

static const char *easynoise_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return TEXT_NAME;
}

static inline enum speaker_layout easynoise_speaker_layout(size_t channels)
{
	switch (channels) {
	case 1:
		return SPEAKERS_MONO;
	case 2:
		return SPEAKERS_STEREO;
	case 3:
		return SPEAKERS_2POINT1;
	case 4:
		return SPEAKERS_4POINT0;
	case 5:
		return SPEAKERS_4POINT1;
	case 6:
		return SPEAKERS_5POINT1;
	case 8:
		return SPEAKERS_7POINT1;
	default:
		return SPEAKERS_UNKNOWN;
	}
}

static void easynoise_free_engine(struct easynoise_data *en)
{
	en->ready = false;

	for (size_t c = 0; c < EN_MAX_CHANNELS; c++) {
		en_df_free(en->states[c]);
		en->states[c] = NULL;
		en->frame_in[c] = NULL;
		en->frame_out[c] = NULL;
	}

	if (en->resampler_in) {
		audio_resampler_destroy(en->resampler_in);
		en->resampler_in = NULL;
	}
	if (en->resampler_out) {
		audio_resampler_destroy(en->resampler_out);
		en->resampler_out = NULL;
	}
}

/* Sets up the model instances, work buffers and (if needed) resamplers.
 * On any failure everything is released again and the filter stays in
 * pass-through mode (en->ready == false). */
static void easynoise_init_engine(struct easynoise_data *en)
{
	const uint64_t start_ns = os_gettime_ns();
	float *frames;

	if (en->channels == 0 || en->sample_rate == 0) {
		obs_log(LOG_ERROR, "invalid OBS audio configuration, filter disabled");
		return;
	}

	en->states[0] = en_df_create();
	if (!en->states[0]) {
		obs_log(LOG_ERROR, "could not initialize DeepFilterNet, filter disabled");
		return;
	}

	for (size_t c = 1; c < en->channels; c++) {
		en->states[c] = en_df_clone(en->states[0]);
		if (!en->states[c]) {
			obs_log(LOG_ERROR, "could not create DeepFilterNet instance for channel %d, filter disabled",
				(int)c);
			easynoise_free_engine(en);
			return;
		}
	}

	en->hop = en_df_hop_size(en->states[0]);
	en->model_rate = (uint32_t)en_df_sample_rate(en->states[0]);

	if (en->hop == 0 || en->model_rate == 0) {
		obs_log(LOG_ERROR, "DeepFilterNet reported an invalid configuration, filter disabled");
		easynoise_free_engine(en);
		return;
	}

	en->latency_ns = (uint64_t)en_df_delay_samples(en->states[0]) * 1000000000ULL / (uint64_t)en->model_rate;

	if (en->sample_rate != en->model_rate) {
		struct resample_info obs_info;
		struct resample_info model_info;

		obs_info.samples_per_sec = en->sample_rate;
		obs_info.format = AUDIO_FORMAT_FLOAT_PLANAR;
		obs_info.speakers = easynoise_speaker_layout(en->channels);

		model_info.samples_per_sec = en->model_rate;
		model_info.format = AUDIO_FORMAT_FLOAT_PLANAR;
		model_info.speakers = easynoise_speaker_layout(en->channels);

		en->resampler_in = audio_resampler_create(&model_info, &obs_info);
		en->resampler_out = audio_resampler_create(&obs_info, &model_info);

		if (!en->resampler_in || !en->resampler_out) {
			obs_log(LOG_ERROR, "could not create resamplers (%d Hz <-> %d Hz), filter disabled",
				(int)en->sample_rate, (int)en->model_rate);
			easynoise_free_engine(en);
			return;
		}
	}

	/* One allocation holds the input and output frame of every channel. */
	frames = bzalloc(en->hop * sizeof(float) * en->channels * 2);
	for (size_t c = 0; c < en->channels; c++) {
		en->frame_in[c] = frames + (c * 2) * en->hop;
		en->frame_out[c] = frames + (c * 2 + 1) * en->hop;
	}

	en->ready = true;

	obs_log(LOG_INFO, "DeepFilterNet ready: %d channel(s), OBS %d Hz, model %d Hz, latency %d ms, setup took %d ms",
		(int)en->channels, (int)en->sample_rate, (int)en->model_rate, (int)(en->latency_ns / 1000000ULL),
		(int)((os_gettime_ns() - start_ns) / 1000000ULL));
}

static void easynoise_update(void *data, obs_data_t *settings)
{
	struct easynoise_data *en = data;
	long attenuation = (long)obs_data_get_int(settings, S_ATTENUATION);

	if (attenuation < ATTENUATION_MIN)
		attenuation = ATTENUATION_MIN;
	else if (attenuation > ATTENUATION_MAX)
		attenuation = ATTENUATION_MAX;

	os_atomic_store_long(&en->attenuation_db, attenuation);
	os_atomic_store_long(&en->post_filter, obs_data_get_bool(settings, S_POST_FILTER) ? 1 : 0);

	const char *const gain_names[EQ_GAIN_COUNT] = {S_EQ_BASS, S_EQ_LOW_MID, S_EQ_PRESENCE, S_EQ_TREBLE};

	os_atomic_store_long(&en->eq_enabled, obs_data_get_bool(settings, S_EQ_ENABLED) ? 1 : 0);
	os_atomic_store_long(&en->eq_low_cut, obs_data_get_bool(settings, S_EQ_LOW_CUT) ? 1 : 0);

	for (size_t i = 0; i < EQ_GAIN_COUNT; i++) {
		double gain = obs_data_get_double(settings, gain_names[i]);

		if (!(gain == gain)) /* NaN */
			gain = 0.0;
		else if (gain > EN_EQ_MAX_GAIN_DB)
			gain = EN_EQ_MAX_GAIN_DB;
		else if (gain < -EN_EQ_MAX_GAIN_DB)
			gain = -EN_EQ_MAX_GAIN_DB;

		os_atomic_store_long(&en->eq_gains[i], lround(gain * EQ_GAIN_SCALE));
	}

	os_atomic_store_bool(&en->settings_changed, true);
}

static void *easynoise_create(obs_data_t *settings, obs_source_t *filter)
{
	struct easynoise_data *en = bzalloc(sizeof(struct easynoise_data));
	audio_t *audio = obs_get_audio();

	en->context = filter;

	if (audio) {
		en->sample_rate = audio_output_get_sample_rate(audio);
		en->channels = audio_output_get_channels(audio);
	}
	if (en->channels > EN_MAX_CHANNELS)
		en->channels = EN_MAX_CHANNELS;

	easynoise_init_engine(en);
	easynoise_update(en, settings);
	return en;
}

static void easynoise_destroy(void *data)
{
	struct easynoise_data *en = data;
	float *frames = en->frame_in[0];

	easynoise_free_engine(en);
	bfree(frames);

	for (size_t c = 0; c < EN_MAX_CHANNELS; c++) {
		deque_free(&en->model_input[c]);
		deque_free(&en->output_buffers[c]);
	}

	deque_free(&en->info_buffer);
	da_free(en->output_data);
	bfree(en);
}

/* -------------------------------------------------------- */

static inline void easynoise_clear_deque(struct deque *buf)
{
	deque_pop_front(buf, NULL, buf->size);
}

static void easynoise_reset_buffers(struct easynoise_data *en)
{
	for (size_t c = 0; c < en->channels; c++) {
		easynoise_clear_deque(&en->model_input[c]);
		easynoise_clear_deque(&en->output_buffers[c]);
	}

	easynoise_clear_deque(&en->info_buffer);
	en_eq_reset(&en->eq);
}

static void easynoise_apply_settings(struct easynoise_data *en)
{
	const float attenuation = (float)os_atomic_load_long(&en->attenuation_db);
	const float beta = os_atomic_load_long(&en->post_filter) ? POST_FILTER_BETA : 0.0f;

	struct en_eq_settings eq_settings;

	for (size_t c = 0; c < en->channels; c++) {
		en_df_set_atten_lim(en->states[c], attenuation);
		en_df_set_post_filter(en->states[c], beta);
	}

	eq_settings.enabled = os_atomic_load_long(&en->eq_enabled) != 0;
	eq_settings.low_cut = os_atomic_load_long(&en->eq_low_cut) != 0;
	eq_settings.bass_db = (double)os_atomic_load_long(&en->eq_gains[0]) / EQ_GAIN_SCALE;
	eq_settings.low_mid_db = (double)os_atomic_load_long(&en->eq_gains[1]) / EQ_GAIN_SCALE;
	eq_settings.presence_db = (double)os_atomic_load_long(&en->eq_gains[2]) / EQ_GAIN_SCALE;
	eq_settings.treble_db = (double)os_atomic_load_long(&en->eq_gains[3]) / EQ_GAIN_SCALE;

	en_eq_configure(&en->eq, &eq_settings, (double)en->sample_rate);
}

/* Number of frames at rate "to" that correspond to "frames" at rate "from". */
static inline size_t easynoise_convert_frames(size_t frames, uint32_t from, uint32_t to)
{
	return (size_t)(((uint64_t)frames * (uint64_t)to) / (uint64_t)from);
}

/* Queues an incoming packet for the model, converting the sample rate if
 * the OBS rate differs from the model rate. */
static void easynoise_push_input(struct easynoise_data *en, const struct obs_audio_data *audio)
{
	if (!en->resampler_in) {
		for (size_t c = 0; c < en->channels; c++)
			deque_push_back(&en->model_input[c], audio->data[c], (size_t)audio->frames * sizeof(float));
		return;
	}

	uint8_t *resampled[MAX_AV_PLANES] = {0};
	uint32_t out_frames = 0;
	uint64_t ts_offset = 0;

	if (audio_resampler_resample(en->resampler_in, resampled, &out_frames, &ts_offset,
				     (const uint8_t *const *)audio->data, audio->frames)) {
		en->resampler_in_delay_ns = ts_offset;
		for (size_t c = 0; c < en->channels; c++)
			deque_push_back(&en->model_input[c], resampled[c], (size_t)out_frames * sizeof(float));
	} else {
		/* Keep the stream length consistent: insert silence instead. */
		const size_t frames = easynoise_convert_frames(audio->frames, en->sample_rate, en->model_rate);
		for (size_t c = 0; c < en->channels; c++)
			deque_push_back_zero(&en->model_input[c], frames * sizeof(float));
	}
}

/* Queues one processed model frame for output, converting back to the OBS
 * sample rate if necessary. */
static void easynoise_push_output(struct easynoise_data *en)
{
	if (!en->resampler_out) {
		for (size_t c = 0; c < en->channels; c++)
			deque_push_back(&en->output_buffers[c], en->frame_out[c], en->hop * sizeof(float));
		return;
	}

	uint8_t *resampled[MAX_AV_PLANES] = {0};
	uint32_t out_frames = 0;
	uint64_t ts_offset = 0;

	if (audio_resampler_resample(en->resampler_out, resampled, &out_frames, &ts_offset,
				     (const uint8_t *const *)en->frame_out, (uint32_t)en->hop)) {
		en->resampler_out_delay_ns = ts_offset;
		for (size_t c = 0; c < en->channels; c++)
			deque_push_back(&en->output_buffers[c], resampled[c], (size_t)out_frames * sizeof(float));
	} else {
		const size_t frames = easynoise_convert_frames(en->hop, en->model_rate, en->sample_rate);
		for (size_t c = 0; c < en->channels; c++)
			deque_push_back_zero(&en->output_buffers[c], frames * sizeof(float));
	}
}

/* Runs the model over every complete frame that is waiting in the queue. */
static void easynoise_process_frames(struct easynoise_data *en)
{
	const size_t frame_bytes = en->hop * sizeof(float);

	while (en->model_input[0].size >= frame_bytes) {
		for (size_t c = 0; c < en->channels; c++) {
			deque_pop_front(&en->model_input[c], en->frame_in[c], frame_bytes);

			if (en_df_process(en->states[c], en->frame_in[c], en->frame_out[c]) != 0) {
				/* Never drop audio: fall back to the unprocessed frame. */
				memcpy(en->frame_out[c], en->frame_in[c], frame_bytes);

				if (!en->process_error_logged) {
					en->process_error_logged = true;
					obs_log(LOG_ERROR, "DeepFilterNet failed to process audio, passing it through");
				}
			}
		}

		easynoise_push_output(en);
	}
}

static struct obs_audio_data *easynoise_filter_audio(void *data, struct obs_audio_data *audio)
{
	struct easynoise_data *en = data;
	struct easynoise_audio_info info;
	size_t out_bytes;
	uint64_t latency_ns;

	if (!en->ready || !audio || audio->frames == 0)
		return audio;

	for (size_t c = 0; c < en->channels; c++) {
		if (!audio->data[c])
			return audio;
	}

	/* -----------------------------------------------
	 * if the timestamp has changed dramatically, consider it a new stream
	 * of audio data and drop everything that is still queued. */
	if (en->last_timestamp) {
		const uint64_t diff = en->last_timestamp > audio->timestamp ? en->last_timestamp - audio->timestamp
									    : audio->timestamp - en->last_timestamp;

		if (diff > 1000000000ULL)
			easynoise_reset_buffers(en);
	}

	en->last_timestamp = audio->timestamp;

	if (os_atomic_exchange_bool(&en->settings_changed, false))
		easynoise_apply_settings(en);

	/* -----------------------------------------------
	 * remember size and timestamp of this packet, queue its audio and
	 * process as many complete frames as possible. */
	info.frames = audio->frames;
	info.timestamp = audio->timestamp;
	deque_push_back(&en->info_buffer, &info, sizeof(info));

	easynoise_push_input(en, audio);
	easynoise_process_frames(en);

	/* -----------------------------------------------
	 * hand back the oldest queued packet once enough processed audio is
	 * available for it, otherwise output nothing for now. */
	memset(&info, 0, sizeof(info));
	deque_peek_front(&en->info_buffer, &info, sizeof(info));
	out_bytes = (size_t)info.frames * sizeof(float);

	if (en->output_buffers[0].size < out_bytes)
		return NULL;

	deque_pop_front(&en->info_buffer, NULL, sizeof(info));
	da_resize(en->output_data, (size_t)info.frames * en->channels);

	for (size_t c = 0; c < en->channels; c++) {
		en->output_audio.data[c] = (uint8_t *)&en->output_data.array[c * (size_t)info.frames];
		deque_pop_front(&en->output_buffers[c], en->output_audio.data[c], out_bytes);
		en_eq_process(&en->eq, c, (float *)en->output_audio.data[c], info.frames);
	}

	latency_ns = en->latency_ns + en->resampler_in_delay_ns + en->resampler_out_delay_ns;

	en->output_audio.frames = info.frames;
	en->output_audio.timestamp = info.timestamp > latency_ns ? info.timestamp - latency_ns : info.timestamp;
	return &en->output_audio;
}

/* -------------------------------------------------------- */

static void easynoise_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, S_ATTENUATION, ATTENUATION_DEFAULT);
	obs_data_set_default_bool(settings, S_POST_FILTER, false);

	obs_data_set_default_bool(settings, S_EQ_ENABLED, false);
	obs_data_set_default_bool(settings, S_EQ_LOW_CUT, EQ_DEFAULT_LOW_CUT);
	obs_data_set_default_double(settings, S_EQ_BASS, EQ_DEFAULT_BASS);
	obs_data_set_default_double(settings, S_EQ_LOW_MID, EQ_DEFAULT_LOW_MID);
	obs_data_set_default_double(settings, S_EQ_PRESENCE, EQ_DEFAULT_PRESENCE);
	obs_data_set_default_double(settings, S_EQ_TREBLE, EQ_DEFAULT_TREBLE);
}

static void easynoise_add_eq_slider(obs_properties_t *props, const char *name, const char *text, const char *description)
{
	obs_property_t *prop =
		obs_properties_add_float_slider(props, name, text, -EN_EQ_MAX_GAIN_DB, EN_EQ_MAX_GAIN_DB, 0.5);

	obs_property_float_set_suffix(prop, " dB");
	obs_property_set_long_description(prop, description);
}

static obs_properties_t *easynoise_properties(void *data)
{
	struct easynoise_data *en = data;
	obs_properties_t *props = obs_properties_create();
	obs_property_t *prop;

	if (en && !en->ready) {
		prop = obs_properties_add_text(props, "engine_status", TEXT_ENGINE_FAILED, OBS_TEXT_INFO);
		obs_property_text_set_info_type(prop, OBS_TEXT_INFO_ERROR);
	}

	prop = obs_properties_add_int_slider(props, S_ATTENUATION, TEXT_ATTENUATION, ATTENUATION_MIN, ATTENUATION_MAX,
					     1);
	obs_property_int_set_suffix(prop, " dB");
	obs_property_set_long_description(prop, TEXT_ATTENUATION_DESC);

	prop = obs_properties_add_bool(props, S_POST_FILTER, TEXT_POST_FILTER);
	obs_property_set_long_description(prop, TEXT_POST_FILTER_DESC);

	/* Equalizer: a group with its own on/off checkbox. */
	obs_properties_t *eq_props = obs_properties_create();

	prop = obs_properties_add_bool(eq_props, S_EQ_LOW_CUT, TEXT_EQ_LOW_CUT);
	obs_property_set_long_description(prop, TEXT_EQ_LOW_CUT_DESC);
	easynoise_add_eq_slider(eq_props, S_EQ_BASS, TEXT_EQ_BASS, TEXT_EQ_BASS_DESC);
	easynoise_add_eq_slider(eq_props, S_EQ_LOW_MID, TEXT_EQ_LOW_MID, TEXT_EQ_LOW_MID_DESC);
	easynoise_add_eq_slider(eq_props, S_EQ_PRESENCE, TEXT_EQ_PRESENCE, TEXT_EQ_PRESENCE_DESC);
	easynoise_add_eq_slider(eq_props, S_EQ_TREBLE, TEXT_EQ_TREBLE, TEXT_EQ_TREBLE_DESC);

	obs_properties_add_group(props, S_EQ_ENABLED, TEXT_EQ, OBS_GROUP_CHECKABLE, eq_props);

	return props;
}

struct obs_source_info easynoise_filter = {
	.id = "easynoise_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_AUDIO,
	.get_name = easynoise_name,
	.create = easynoise_create,
	.destroy = easynoise_destroy,
	.update = easynoise_update,
	.filter_audio = easynoise_filter_audio,
	.get_defaults = easynoise_defaults,
	.get_properties = easynoise_properties,
};
