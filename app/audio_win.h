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

/* Windows audio devices (WASAPI): listing them and running the stream
 *
 *   microphone --> en_core --> output device
 */

#pragma once

#include <windows.h>

#include "en_core.h"

#define EN_DEV_ID_LEN 192
#define EN_DEV_NAME_LEN 128
#define EN_DEV_MAX 64

/* Values for the input channel setting. */
#define EN_CHANNEL_AUTO 0 /* all channels mixed, or channel 1 on multi channel interfaces */
#define EN_CHANNEL_MIX 1  /* all channels mixed */
#define EN_CHANNEL_FIRST 2 /* 2 = channel 1, 3 = channel 2, ... */

struct en_device {
	WCHAR id[EN_DEV_ID_LEN];
	WCHAR name[EN_DEV_NAME_LEN];
	BOOL is_default;
};

struct en_device_list {
	struct en_device dev[EN_DEV_MAX];
	int count;
};

/* Lists active capture (capture = TRUE) or playback devices. COM must be
 * initialised in the calling thread. Returns FALSE if Windows could not be
 * asked at all (the list is then empty). */
BOOL en_list_devices(BOOL capture, struct en_device_list *list);

/* Number of channels Windows mixes the device in (0 on error). */
UINT en_device_channels(const WCHAR *id, BOOL capture);

enum en_engine_state { EN_ENGINE_STARTING, EN_ENGINE_RUNNING, EN_ENGINE_FAILED };

typedef struct en_engine en_engine_t;

/* Starts the stream in the background. Never blocks for long: poll
 * en_engine_state(). The core must outlive the engine. */
en_engine_t *en_engine_start(en_core_t *core, const WCHAR *input_id, const WCHAR *output_id, int input_channel);

enum en_engine_state en_engine_state(en_engine_t *engine);

/* Human readable reason after EN_ENGINE_FAILED. */
void en_engine_error(en_engine_t *engine, WCHAR *text, size_t text_chars);

/* Stops the stream and frees the engine. */
void en_engine_stop(en_engine_t *engine);

/* Low latency mode of the output side (fewer samples queued at the device). */
void en_engine_set_low_latency(en_engine_t *engine, BOOL on);

/* Estimated delay of the devices themselves (input period plus what is
 * queued at the output), in milliseconds; 0 before the stream runs. */
int en_engine_device_latency_ms(en_engine_t *engine);

/* Monitor: plays the filtered voice on a second device (headphones), with
 * its own clock. device_id NULL or "": Windows' default playback device. */
typedef struct en_monitor en_monitor_t;
en_monitor_t *en_monitor_start(en_core_t *core, const WCHAR *device_id);
enum en_engine_state en_monitor_state(en_monitor_t *monitor);
void en_monitor_error(en_monitor_t *monitor, WCHAR *text, size_t text_chars);
void en_monitor_stop(en_monitor_t *monitor);

/* TRUE once a hanging driver kept an audio thread from ending: that thread
 * may still look at the core, so the core must not be freed any more. */
BOOL en_audio_abandoned(void);

/* Plays mono samples (copied) on Windows' default playback device, in the
 * background. Replaces a running playback. */
BOOL en_play_start(const float *mono, size_t frames, size_t rate);

/* TRUE while something is playing. */
BOOL en_play_active(void);

/* Stops the playback (waits for the player to finish). */
void en_play_stop(void);
