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

#define COBJMACROS
/* The interface and class ids of the audio APIs are defined in this file, so
 * initguid.h has to come before every other Windows header. */
#include <initguid.h>
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <mmreg.h>
#include <functiondiscoverykeys_devpkey.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_win.h"
#include "log.h"

/* The ids of the audio interfaces, spelled out here: the Windows headers only
 * declare them, and not every build setup has a library that defines them. */
static const GUID EN_CLSID_MMDeviceEnumerator = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
static const GUID EN_IID_IMMDeviceEnumerator = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
static const GUID EN_IID_IAudioClient = {0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
static const GUID EN_IID_IAudioCaptureClient = {0xC8ADBD64, 0xE71E, 0x48A0, {0xA4, 0xDE, 0x18, 0x5C, 0x39, 0x5C, 0xD3, 0x17}};
static const GUID EN_IID_IAudioRenderClient = {0xF294ACFC, 0x3146, 0x4483, {0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2}};

/* ------------------------------------------------------------------------- */
/* Devices                                                                   */
/* ------------------------------------------------------------------------- */

static void copy_text(WCHAR *dst, size_t dst_chars, const WCHAR *src)
{
	if (dst_chars == 0)
		return;
	wcsncpy_s(dst, dst_chars, src ? src : L"", _TRUNCATE);
}

BOOL en_list_devices(BOOL capture, struct en_device_list *list)
{
	IMMDeviceEnumerator *enumerator = NULL;
	IMMDeviceCollection *collection = NULL;
	IMMDevice *default_device = NULL;
	WCHAR default_id[EN_DEV_ID_LEN] = L"";
	const EDataFlow flow = capture ? eCapture : eRender;
	UINT count = 0;

	memset(list, 0, sizeof(*list));

	HRESULT hr = CoCreateInstance(&EN_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &EN_IID_IMMDeviceEnumerator,
				      (void **)&enumerator);
	if (FAILED(hr)) {
		en_log(L"CoCreateInstance(MMDeviceEnumerator) failed: 0x%08X", (unsigned)hr);
		return FALSE;
	}

	hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator, flow, eConsole, &default_device);
	if (SUCCEEDED(hr) && default_device) {
		LPWSTR id = NULL;
		if (SUCCEEDED(IMMDevice_GetId(default_device, &id)) && id) {
			copy_text(default_id, EN_DEV_ID_LEN, id);
			CoTaskMemFree(id);
		}
		IMMDevice_Release(default_device);
	}

	hr = IMMDeviceEnumerator_EnumAudioEndpoints(enumerator, flow, DEVICE_STATE_ACTIVE, &collection);
	if (FAILED(hr)) {
		en_log(L"EnumAudioEndpoints failed: 0x%08X", (unsigned)hr);
		IMMDeviceEnumerator_Release(enumerator);
		return FALSE;
	}

	hr = IMMDeviceCollection_GetCount(collection, &count);
	if (FAILED(hr))
		count = 0;

	for (UINT i = 0; i < count && list->count < EN_DEV_MAX; i++) {
		IMMDevice *device = NULL;
		if (FAILED(IMMDeviceCollection_Item(collection, i, &device)) || !device)
			continue;

		struct en_device *entry = &list->dev[list->count];
		LPWSTR id = NULL;
		if (SUCCEEDED(IMMDevice_GetId(device, &id)) && id) {
			copy_text(entry->id, EN_DEV_ID_LEN, id);
			CoTaskMemFree(id);

			IPropertyStore *store = NULL;
			PROPVARIANT value;
			PropVariantInit(&value);
			if (SUCCEEDED(IMMDevice_OpenPropertyStore(device, STGM_READ, &store)) && store) {
				if (SUCCEEDED(IPropertyStore_GetValue(store, &PKEY_Device_FriendlyName, &value)) &&
				    value.vt == VT_LPWSTR && value.pwszVal)
					copy_text(entry->name, EN_DEV_NAME_LEN, value.pwszVal);
				PropVariantClear(&value);
				IPropertyStore_Release(store);
			}
			if (entry->name[0] == 0)
				copy_text(entry->name, EN_DEV_NAME_LEN, L"(unbekanntes Gerät)");
			entry->is_default = default_id[0] && wcscmp(default_id, entry->id) == 0;
			list->count++;
		}
		IMMDevice_Release(device);
	}

	IMMDeviceCollection_Release(collection);
	IMMDeviceEnumerator_Release(enumerator);
	return TRUE;
}

UINT en_device_channels(const WCHAR *id, BOOL capture)
{
	(void)capture;
	if (!id || !id[0])
		return 0;

	IMMDeviceEnumerator *enumerator = NULL;
	IMMDevice *device = NULL;
	IAudioClient *client = NULL;
	WAVEFORMATEX *mix = NULL;
	UINT channels = 0;

	if (FAILED(CoCreateInstance(&EN_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &EN_IID_IMMDeviceEnumerator,
				    (void **)&enumerator)))
		return 0;
	if (SUCCEEDED(IMMDeviceEnumerator_GetDevice(enumerator, id, &device)) && device) {
		if (SUCCEEDED(IMMDevice_Activate(device, &EN_IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&client)) &&
		    client) {
			if (SUCCEEDED(IAudioClient_GetMixFormat(client, &mix)) && mix) {
				channels = mix->nChannels;
				CoTaskMemFree(mix);
			}
			IAudioClient_Release(client);
		}
		IMMDevice_Release(device);
	}
	IMMDeviceEnumerator_Release(enumerator);
	return channels;
}

/* ------------------------------------------------------------------------- */
/* Stream                                                                    */
/* ------------------------------------------------------------------------- */

struct en_engine {
	en_core_t *core;
	WCHAR input_id[EN_DEV_ID_LEN];
	WCHAR output_id[EN_DEV_ID_LEN];
	int input_channel;

	HANDLE stop_event;
	volatile LONG stopping; /* set before stop_event: touch the core no more */
	HANDLE capture_thread;
	HANDLE render_thread;

	volatile LONG capture_ready;
	volatile LONG render_ready;
	volatile LONG low_latency;
	volatile LONG device_latency_ms;
	volatile LONG capture_period_ms;
	volatile LONG failing;
	volatile LONG failed;
	WCHAR error[256];
};

/* How long to wait for an audio thread that should end. Normally it takes
 * milliseconds; only a driver that hangs needs longer. */
#define STOP_WAIT_MS 3000

static volatile LONG g_abandoned;

BOOL en_audio_abandoned(void)
{
	return g_abandoned != 0;
}

/* Asks the threads to end. FALSE: a driver hangs; then the caller must leave
 * the memory the thread still uses alone (it is given up on purpose). */
static BOOL stop_threads(struct en_engine *e, HANDLE *threads, DWORD count)
{
	InterlockedExchange(&e->stopping, 1);
	SetEvent(e->stop_event);
	const DWORD w = WaitForMultipleObjects(count, threads, TRUE, STOP_WAIT_MS);
	for (DWORD i = 0; i < count; i++)
		CloseHandle(threads[i]);
	if (w == WAIT_TIMEOUT || w == WAIT_FAILED) {
		InterlockedExchange(&g_abandoned, 1);
		en_log(L"an audio driver does not respond, leaving its stream behind");
		return FALSE;
	}
	return TRUE;
}

static void engine_fail(struct en_engine *e, const WCHAR *what, HRESULT hr)
{
	if (InterlockedCompareExchange(&e->failing, 1, 0) == 0) {
		const WCHAR *hint = L"";
		if (hr == (HRESULT)0x88890004) /* AUDCLNT_E_DEVICE_INVALIDATED */
			hint = L" (Gerät getrennt)";
		else if (hr == (HRESULT)0x8889000A) /* AUDCLNT_E_DEVICE_IN_USE */
			hint = L" (Gerät wird exklusiv von einem anderen Programm benutzt)";
		else if (hr == (HRESULT)0x88890008) /* AUDCLNT_E_UNSUPPORTED_FORMAT */
			hint = L" (Format wird vom Gerät nicht unterstützt)";
		else if (hr == (HRESULT)0x80070490 || hr == (HRESULT)0x80070005) /* not found / access denied */
			hint = L" (Gerät nicht verfügbar oder Zugriff verweigert - Mikrofon-Datenschutz?)";
		swprintf_s(e->error, 256, L"%ls: 0x%08X%ls", what, (unsigned)hr, hint);
		en_log(L"engine failure: %ls", e->error);
		InterlockedExchange(&e->failed, 1); /* now the text is complete */
	}
	SetEvent(e->stop_event);
}

/* KSDATAFORMAT_SUBTYPE_IEEE_FLOAT and the speaker positions, spelled out so
 * no further header is needed. */
static const GUID EN_SUBTYPE_IEEE_FLOAT = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
#define EN_SPEAKER_FRONT_LEFT 0x1
#define EN_SPEAKER_FRONT_RIGHT 0x2
#define EN_SPEAKER_FRONT_CENTER 0x4

/* Float format at the core's sample rate with the channel layout of the
 * device's mix format. Windows converts rate and sample format for us
 * (AUTOCONVERTPCM), so only the layout has to match the device. */
static void make_format(const WAVEFORMATEX *mix, DWORD rate, WAVEFORMATEXTENSIBLE *out)
{
	memset(out, 0, sizeof(*out));
	out->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
	out->Format.nChannels = mix->nChannels;
	out->Format.nSamplesPerSec = rate;
	out->Format.wBitsPerSample = 32;
	out->Format.nBlockAlign = (WORD)(mix->nChannels * 4);
	out->Format.nAvgBytesPerSec = rate * out->Format.nBlockAlign;
	out->Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
	out->Samples.wValidBitsPerSample = 32;
	out->SubFormat = EN_SUBTYPE_IEEE_FLOAT;
	if (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mix->cbSize >= 22) {
		out->dwChannelMask = ((const WAVEFORMATEXTENSIBLE *)mix)->dwChannelMask;
	} else if (mix->nChannels == 1) {
		out->dwChannelMask = EN_SPEAKER_FRONT_CENTER;
	} else if (mix->nChannels == 2) {
		out->dwChannelMask = EN_SPEAKER_FRONT_LEFT | EN_SPEAKER_FRONT_RIGHT;
	} else {
		out->dwChannelMask = 0;
	}
}

struct stream {
	IMMDeviceEnumerator *enumerator;
	IMMDevice *device;
	IAudioClient *client;
	WAVEFORMATEX *mix;
	HANDLE event;
	UINT32 buffer_frames;
	UINT32 period_frames;
	UINT channels;
};

static void stream_close(struct stream *s)
{
	if (s->client)
		IAudioClient_Stop(s->client);
	if (s->client)
		IAudioClient_Release(s->client);
	if (s->device)
		IMMDevice_Release(s->device);
	if (s->enumerator)
		IMMDeviceEnumerator_Release(s->enumerator);
	if (s->mix)
		CoTaskMemFree(s->mix);
	if (s->event)
		CloseHandle(s->event);
	memset(s, 0, sizeof(*s));
}

/* Opens a device and initialises a shared, event driven stream. */
static BOOL stream_open(struct en_engine *e, struct stream *s, const WCHAR *id, DWORD rate, const WCHAR *what)
{
	WAVEFORMATEXTENSIBLE format;
	REFERENCE_TIME default_period = 0, min_period = 0;
	HRESULT hr;

	memset(s, 0, sizeof(*s));

	hr = CoCreateInstance(&EN_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &EN_IID_IMMDeviceEnumerator,
			      (void **)&s->enumerator);
	if (FAILED(hr)) {
		engine_fail(e, L"Audiosystem", hr);
		return FALSE;
	}
	hr = IMMDeviceEnumerator_GetDevice(s->enumerator, id, &s->device);
	if (FAILED(hr)) {
		engine_fail(e, what, hr);
		return FALSE;
	}
	hr = IMMDevice_Activate(s->device, &EN_IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&s->client);
	if (FAILED(hr)) {
		engine_fail(e, what, hr);
		return FALSE;
	}
	hr = IAudioClient_GetMixFormat(s->client, &s->mix);
	if (FAILED(hr) || !s->mix || s->mix->nChannels == 0) {
		engine_fail(e, what, FAILED(hr) ? hr : E_FAIL);
		return FALSE;
	}
	s->channels = s->mix->nChannels;
	make_format(s->mix, rate, &format);

	if (FAILED(IAudioClient_GetDevicePeriod(s->client, &default_period, &min_period)) || default_period <= 0)
		default_period = 100000; /* 10 ms */

	en_log(L"%ls: mix format %u ch, %u Hz, %u bit; opening %u ch float %u Hz, period %lld (100 ns)", what,
	       (unsigned)s->mix->nChannels, (unsigned)s->mix->nSamplesPerSec, (unsigned)s->mix->wBitsPerSample,
	       (unsigned)format.Format.nChannels, (unsigned)rate, (long long)default_period);

	hr = IAudioClient_Initialize(s->client, AUDCLNT_SHAREMODE_SHARED,
				     AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
					     AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
				     default_period, 0, &format.Format, NULL);
	if (FAILED(hr)) {
		engine_fail(e, what, hr);
		return FALSE;
	}

	s->event = CreateEventW(NULL, FALSE, FALSE, NULL);
	if (!s->event) {
		engine_fail(e, what, HRESULT_FROM_WIN32(GetLastError()));
		return FALSE;
	}
	hr = IAudioClient_SetEventHandle(s->client, s->event);
	if (FAILED(hr)) {
		engine_fail(e, what, hr);
		return FALSE;
	}
	hr = IAudioClient_GetBufferSize(s->client, &s->buffer_frames);
	if (FAILED(hr) || s->buffer_frames == 0) {
		engine_fail(e, what, FAILED(hr) ? hr : E_FAIL);
		return FALSE;
	}
	s->period_frames = (UINT32)((long long)default_period * rate / 10000000LL);
	if (s->period_frames == 0 || s->period_frames > s->buffer_frames)
		s->period_frames = s->buffer_frames;
	return TRUE;
}

static DWORD WINAPI capture_proc(LPVOID param)
{
	struct en_engine *e = param;
	struct stream s;
	IAudioCaptureClient *capture = NULL;
	float *mono = NULL;
	HANDLE mmcss = NULL;
	DWORD task_index = 0;
	BOOL com = FALSE;
	int channel = -1;
	HRESULT hr;

	memset(&s, 0, sizeof(s));

	hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
	if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) {
		engine_fail(e, L"COM", hr);
		return 1;
	}
	com = SUCCEEDED(hr);
	mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_index);

	if (!stream_open(e, &s, e->input_id, (DWORD)en_core_sample_rate(e->core), L"Mikrofon"))
		goto done;
	InterlockedExchange(&e->capture_period_ms, (LONG)(s.period_frames * 1000 / en_core_sample_rate(e->core)));

	hr = IAudioClient_GetService(s.client, &EN_IID_IAudioCaptureClient, (void **)&capture);
	if (FAILED(hr)) {
		engine_fail(e, L"Mikrofon", hr);
		goto done;
	}

	/* Which channel is the microphone? */
	if (e->input_channel == EN_CHANNEL_AUTO)
		channel = s.channels > 2 ? 0 : -1;
	else if (e->input_channel == EN_CHANNEL_MIX)
		channel = -1;
	else
		channel = e->input_channel - EN_CHANNEL_FIRST;
	if (channel >= (int)s.channels)
		channel = 0;

	mono = calloc((size_t)s.buffer_frames * 2 + 4096, sizeof(float));
	if (!mono) {
		engine_fail(e, L"Speicher", E_OUTOFMEMORY);
		goto done;
	}
	const size_t mono_capacity = (size_t)s.buffer_frames * 2 + 4096;

	hr = IAudioClient_Start(s.client);
	if (FAILED(hr)) {
		engine_fail(e, L"Mikrofon starten", hr);
		goto done;
	}
	InterlockedExchange(&e->capture_ready, 1);

	HANDLE waits[2] = {e->stop_event, s.event};
	for (;;) {
		DWORD w = WaitForMultipleObjects(2, waits, FALSE, 1000);
		if (w == WAIT_OBJECT_0)
			break;
		if (w != WAIT_OBJECT_0 + 1 && w != WAIT_TIMEOUT) {
			engine_fail(e, L"Warten auf Mikrofon", HRESULT_FROM_WIN32(GetLastError()));
			break;
		}

		UINT32 packet = 0;
		hr = IAudioCaptureClient_GetNextPacketSize(capture, &packet);
		if (FAILED(hr)) {
			engine_fail(e, L"Mikrofon lesen", hr);
			break;
		}
		while (packet > 0) {
			BYTE *data = NULL;
			UINT32 frames = 0;
			DWORD flags = 0;
			hr = IAudioCaptureClient_GetBuffer(capture, &data, &frames, &flags, NULL, NULL);
			if (FAILED(hr)) {
				engine_fail(e, L"Mikrofon lesen", hr);
				goto stop_loop;
			}
			if (frames > mono_capacity)
				frames = (UINT32)mono_capacity;

			if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) || !data) {
				memset(mono, 0, frames * sizeof(float));
			} else {
				const float *in = (const float *)data;
				const UINT nch = s.channels;
				if (channel >= 0) {
					for (UINT32 i = 0; i < frames; i++)
						mono[i] = in[(size_t)i * nch + (UINT)channel];
				} else if (nch == 1) {
					memcpy(mono, in, frames * sizeof(float));
				} else {
					const float scale = 1.0f / (float)nch;
					for (UINT32 i = 0; i < frames; i++) {
						float sum = 0.0f;
						for (UINT c = 0; c < nch; c++)
							sum += in[(size_t)i * nch + c];
						mono[i] = sum * scale;
					}
				}
			}
			if (e->stopping)
				goto stop_loop;
			en_core_push(e->core, mono, frames);

			IAudioCaptureClient_ReleaseBuffer(capture, frames);
			hr = IAudioCaptureClient_GetNextPacketSize(capture, &packet);
			if (FAILED(hr)) {
				engine_fail(e, L"Mikrofon lesen", hr);
				goto stop_loop;
			}
		}
	}
stop_loop:;

done:
	InterlockedExchange(&e->capture_ready, 0);
	free(mono);
	if (capture)
		IAudioCaptureClient_Release(capture);
	stream_close(&s);
	if (mmcss)
		AvRevertMmThreadCharacteristics(mmcss);
	if (com)
		CoUninitialize();
	return 0;
}

static DWORD WINAPI render_proc(LPVOID param)
{
	struct en_engine *e = param;
	struct stream s;
	IAudioRenderClient *render = NULL;
	float *mono = NULL;
	HANDLE mmcss = NULL;
	DWORD task_index = 0;
	BOOL com = FALSE;
	HRESULT hr;

	memset(&s, 0, sizeof(s));

	hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
	if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) {
		engine_fail(e, L"COM", hr);
		return 1;
	}
	com = SUCCEEDED(hr);
	mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_index);

	if (!stream_open(e, &s, e->output_id, (DWORD)en_core_sample_rate(e->core), L"Ausgabegerät"))
		goto done;

	hr = IAudioClient_GetService(s.client, &EN_IID_IAudioRenderClient, (void **)&render);
	if (FAILED(hr)) {
		engine_fail(e, L"Ausgabegerät", hr);
		goto done;
	}

	mono = calloc((size_t)s.buffer_frames, sizeof(float));
	if (!mono) {
		engine_fail(e, L"Speicher", E_OUTOFMEMORY);
		goto done;
	}

	/* Start with a silent buffer. */
	{
		BYTE *data = NULL;
		hr = IAudioRenderClient_GetBuffer(render, s.buffer_frames, &data);
		if (FAILED(hr)) {
			engine_fail(e, L"Ausgabegerät vorbereiten", hr);
			goto done;
		}
		IAudioRenderClient_ReleaseBuffer(render, s.buffer_frames, AUDCLNT_BUFFERFLAGS_SILENT);
	}

	hr = IAudioClient_Start(s.client);
	if (FAILED(hr)) {
		engine_fail(e, L"Ausgabegerät starten", hr);
		goto done;
	}
	InterlockedExchange(&e->render_ready, 1);

	HANDLE waits[2] = {e->stop_event, s.event};
	for (;;) {
		DWORD w = WaitForMultipleObjects(2, waits, FALSE, 1000);
		if (w == WAIT_OBJECT_0)
			break;
		if (w != WAIT_OBJECT_0 + 1 && w != WAIT_TIMEOUT) {
			engine_fail(e, L"Warten auf Ausgabegerät", HRESULT_FROM_WIN32(GetLastError()));
			break;
		}

		UINT32 padding = 0;
		hr = IAudioClient_GetCurrentPadding(s.client, &padding);
		if (FAILED(hr)) {
			engine_fail(e, L"Ausgabegerät schreiben", hr);
			break;
		}
		/* Low latency: keep only two device periods queued instead of
		 * the whole buffer. */
		UINT32 target = s.buffer_frames;
		if (e->low_latency && s.period_frames * 2 < target)
			target = s.period_frames * 2;
		{
			const size_t rate = en_core_sample_rate(e->core);
			InterlockedExchange(&e->device_latency_ms, (LONG)(target * 1000 / rate) + e->capture_period_ms);
		}
		if (padding >= target)
			continue;
		const UINT32 frames = target - padding;

		BYTE *data = NULL;
		hr = IAudioRenderClient_GetBuffer(render, frames, &data);
		if (FAILED(hr)) {
			engine_fail(e, L"Ausgabegerät schreiben", hr);
			break;
		}

		if (e->stopping)
			break;
		en_core_pull(e->core, mono, frames);
		float *out = (float *)data;
		const UINT nch = s.channels;
		for (UINT32 i = 0; i < frames; i++)
			for (UINT c = 0; c < nch; c++)
				out[(size_t)i * nch + c] = mono[i];

		IAudioRenderClient_ReleaseBuffer(render, frames, 0);
	}

done:
	InterlockedExchange(&e->render_ready, 0);
	free(mono);
	if (render)
		IAudioRenderClient_Release(render);
	stream_close(&s);
	if (mmcss)
		AvRevertMmThreadCharacteristics(mmcss);
	if (com)
		CoUninitialize();
	return 0;
}

en_engine_t *en_engine_start(en_core_t *core, const WCHAR *input_id, const WCHAR *output_id, int input_channel)
{
	if (!core || !input_id || !output_id)
		return NULL;

	struct en_engine *e = calloc(1, sizeof(*e));
	if (!e)
		return NULL;

	e->core = core;
	copy_text(e->input_id, EN_DEV_ID_LEN, input_id);
	copy_text(e->output_id, EN_DEV_ID_LEN, output_id);
	e->input_channel = input_channel;

	en_core_reset(core);

	e->stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
	if (!e->stop_event) {
		free(e);
		return NULL;
	}

	e->render_thread = CreateThread(NULL, 0, render_proc, e, 0, NULL);
	e->capture_thread = CreateThread(NULL, 0, capture_proc, e, 0, NULL);
	if (!e->render_thread || !e->capture_thread) {
		HANDLE one = e->render_thread ? e->render_thread : e->capture_thread;
		if (one && !stop_threads(e, &one, 1))
			return NULL;
		CloseHandle(e->stop_event);
		free(e);
		return NULL;
	}
	return e;
}

enum en_engine_state en_engine_state(en_engine_t *e)
{
	if (!e)
		return EN_ENGINE_FAILED;
	if (e->failed)
		return EN_ENGINE_FAILED;
	if (e->capture_ready && e->render_ready)
		return EN_ENGINE_RUNNING;
	return EN_ENGINE_STARTING;
}

void en_engine_set_low_latency(en_engine_t *e, BOOL on)
{
	if (e)
		InterlockedExchange(&e->low_latency, on ? 1 : 0);
}

int en_engine_device_latency_ms(en_engine_t *e)
{
	return e ? (int)e->device_latency_ms : 0;
}

void en_engine_error(en_engine_t *e, WCHAR *text, size_t text_chars)
{
	if (!text || text_chars == 0)
		return;
	text[0] = 0;
	if (e && e->failed)
		copy_text(text, text_chars, e->error);
}

void en_engine_stop(en_engine_t *e)
{
	if (!e)
		return;
	HANDLE threads[2] = {e->capture_thread, e->render_thread};
	if (!stop_threads(e, threads, 2))
		return;
	CloseHandle(e->stop_event);
	free(e);
}

/* ------------------------------------------------------------------------- */
/* Playback of the before/after test                                         */
/* ------------------------------------------------------------------------- */

struct player {
	struct en_engine e; /* only for stop_event and the error handling */
	float *samples;
	size_t frames;
	size_t rate;
	HANDLE thread;
	volatile LONG active;
};

static struct player *g_player;

static DWORD WINAPI player_proc(LPVOID param)
{
	struct player *pl = param;
	struct stream s;
	IAudioRenderClient *render = NULL;
	IMMDeviceEnumerator *enumerator = NULL;
	IMMDevice *device = NULL;
	LPWSTR id = NULL;
	BOOL com = FALSE;
	HRESULT hr;

	memset(&s, 0, sizeof(s));
	hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
	if (FAILED(hr) && hr != RPC_E_CHANGED_MODE)
		goto done;
	com = SUCCEEDED(hr);

	hr = CoCreateInstance(&EN_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &EN_IID_IMMDeviceEnumerator,
			      (void **)&enumerator);
	if (FAILED(hr))
		goto done;
	hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator, eRender, eConsole, &device);
	if (FAILED(hr))
		goto done;
	hr = IMMDevice_GetId(device, &id);
	if (FAILED(hr) || !id)
		goto done;

	if (!stream_open(&pl->e, &s, id, (DWORD)pl->rate, L"Test-Wiedergabe"))
		goto done;
	hr = IAudioClient_GetService(s.client, &EN_IID_IAudioRenderClient, (void **)&render);
	if (FAILED(hr))
		goto done;
	hr = IAudioClient_Start(s.client);
	if (FAILED(hr))
		goto done;

	size_t pos = 0;
	HANDLE waits[2] = {pl->e.stop_event, s.event};
	for (;;) {
		DWORD w = WaitForMultipleObjects(2, waits, FALSE, 1000);
		if (w == WAIT_OBJECT_0 || (w != WAIT_OBJECT_0 + 1 && w != WAIT_TIMEOUT))
			break;
		UINT32 padding = 0;
		if (FAILED(IAudioClient_GetCurrentPadding(s.client, &padding)))
			break;
		if (pos >= pl->frames) {
			if (padding == 0)
				break; /* everything has been heard */
			continue;
		}
		if (padding >= s.buffer_frames)
			continue;
		UINT32 frames = s.buffer_frames - padding;
		BYTE *data = NULL;
		if (FAILED(IAudioRenderClient_GetBuffer(render, frames, &data)))
			break;
		float *out = (float *)data;
		const UINT nch = s.channels;
		for (UINT32 i = 0; i < frames; i++) {
			const float v = pos < pl->frames ? pl->samples[pos] : 0.0f;
			if (pos < pl->frames)
				pos++;
			for (UINT c = 0; c < nch; c++)
				out[(size_t)i * nch + c] = v;
		}
		IAudioRenderClient_ReleaseBuffer(render, frames, 0);
	}

done:
	if (render)
		IAudioRenderClient_Release(render);
	stream_close(&s);
	if (id)
		CoTaskMemFree(id);
	if (device)
		IMMDevice_Release(device);
	if (enumerator)
		IMMDeviceEnumerator_Release(enumerator);
	if (com)
		CoUninitialize();
	InterlockedExchange(&pl->active, 0);
	return 0;
}

void en_play_stop(void)
{
	struct player *pl = g_player;
	if (!pl)
		return;
	g_player = NULL;
	if (!stop_threads(&pl->e, &pl->thread, 1))
		return;
	CloseHandle(pl->e.stop_event);
	free(pl->samples);
	free(pl);
}

BOOL en_play_start(const float *mono, size_t frames, size_t rate)
{
	en_play_stop();
	if (!mono || frames == 0 || rate == 0)
		return FALSE;
	struct player *pl = calloc(1, sizeof(*pl));
	if (!pl)
		return FALSE;
	pl->samples = malloc(frames * sizeof(float));
	pl->e.stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
	if (!pl->samples || !pl->e.stop_event) {
		if (pl->e.stop_event)
			CloseHandle(pl->e.stop_event);
		free(pl->samples);
		free(pl);
		return FALSE;
	}
	memcpy(pl->samples, mono, frames * sizeof(float));
	pl->frames = frames;
	pl->rate = rate;
	pl->active = 1;
	pl->thread = CreateThread(NULL, 0, player_proc, pl, 0, NULL);
	if (!pl->thread) {
		CloseHandle(pl->e.stop_event);
		free(pl->samples);
		free(pl);
		return FALSE;
	}
	g_player = pl;
	return TRUE;
}

BOOL en_play_active(void)
{
	return g_player && g_player->active;
}

/* ------------------------------------------------------------------------- */
/* Monitor: the filtered voice on headphones                                 */
/* ------------------------------------------------------------------------- */

struct en_monitor {
	struct en_engine e; /* stop_event, error handling, core */
	HANDLE thread;
	volatile LONG running;
};

static DWORD WINAPI monitor_proc(LPVOID param)
{
	struct en_monitor *m = param;
	struct en_engine *e = &m->e;
	struct stream s;
	IAudioRenderClient *render = NULL;
	IMMDeviceEnumerator *enumerator = NULL;
	IMMDevice *device = NULL;
	LPWSTR default_id = NULL;
	float *mono = NULL;
	DWORD task_index = 0;
	HANDLE mmcss = NULL;
	BOOL com = FALSE;
	HRESULT hr;

	memset(&s, 0, sizeof(s));
	hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
	if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) {
		engine_fail(e, L"COM", hr);
		goto done;
	}
	com = SUCCEEDED(hr);
	mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_index);

	const WCHAR *id = e->output_id;
	if (!id[0]) {
		/* Windows' default playback device */
		hr = CoCreateInstance(&EN_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &EN_IID_IMMDeviceEnumerator,
				      (void **)&enumerator);
		if (SUCCEEDED(hr))
			hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator, eRender, eConsole, &device);
		if (SUCCEEDED(hr))
			hr = IMMDevice_GetId(device, &default_id);
		if (FAILED(hr) || !default_id) {
			engine_fail(e, L"Mithören", FAILED(hr) ? hr : E_FAIL);
			goto done;
		}
		id = default_id;
	}
	if (!stream_open(e, &s, id, (DWORD)en_core_sample_rate(e->core), L"Mithören"))
		goto done;
	hr = IAudioClient_GetService(s.client, &EN_IID_IAudioRenderClient, (void **)&render);
	if (FAILED(hr)) {
		engine_fail(e, L"Mithören", hr);
		goto done;
	}
	mono = calloc((size_t)s.buffer_frames, sizeof(float));
	if (!mono) {
		engine_fail(e, L"Speicher", E_OUTOFMEMORY);
		goto done;
	}
	if (e->stopping)
		goto done;
	en_core_set_monitor(e->core, true);
	hr = IAudioClient_Start(s.client);
	if (FAILED(hr)) {
		engine_fail(e, L"Mithören", hr);
		goto done;
	}
	InterlockedExchange(&m->running, 1);

	/* Two device periods queued: what you hear of yourself should be
	 * as quick as possible. */
	const UINT32 target = s.period_frames * 2 < s.buffer_frames ? s.period_frames * 2 : s.buffer_frames;
	HANDLE waits[2] = {e->stop_event, s.event};
	for (;;) {
		DWORD w = WaitForMultipleObjects(2, waits, FALSE, 1000);
		if (w == WAIT_OBJECT_0)
			break;
		if (w != WAIT_OBJECT_0 + 1 && w != WAIT_TIMEOUT) {
			engine_fail(e, L"Mithören", HRESULT_FROM_WIN32(GetLastError()));
			break;
		}
		UINT32 padding = 0;
		hr = IAudioClient_GetCurrentPadding(s.client, &padding);
		if (FAILED(hr)) {
			engine_fail(e, L"Mithören", hr);
			break;
		}
		if (padding >= target)
			continue;
		const UINT32 frames = target - padding;
		BYTE *data = NULL;
		hr = IAudioRenderClient_GetBuffer(render, frames, &data);
		if (FAILED(hr)) {
			engine_fail(e, L"Mithören", hr);
			break;
		}
		if (e->stopping)
			break;
		en_core_monitor_pull(e->core, mono, frames);
		float *out = (float *)data;
		const UINT nch = s.channels;
		for (UINT32 i = 0; i < frames; i++)
			for (UINT c = 0; c < nch; c++)
				out[(size_t)i * nch + c] = mono[i];
		IAudioRenderClient_ReleaseBuffer(render, frames, 0);
	}

done:
	/* When stopped from outside, en_monitor_stop() does this: a new
	 * monitor may be running by now. */
	if (!e->stopping)
		en_core_set_monitor(e->core, false);
	InterlockedExchange(&m->running, 0);
	if (render)
		IAudioRenderClient_Release(render);
	stream_close(&s);
	free(mono);
	if (default_id)
		CoTaskMemFree(default_id);
	if (device)
		IMMDevice_Release(device);
	if (enumerator)
		IMMDeviceEnumerator_Release(enumerator);
	if (mmcss)
		AvRevertMmThreadCharacteristics(mmcss);
	if (com)
		CoUninitialize();
	return 0;
}

en_monitor_t *en_monitor_start(en_core_t *core, const WCHAR *device_id)
{
	if (!core)
		return NULL;
	struct en_monitor *m = calloc(1, sizeof(*m));
	if (!m)
		return NULL;
	m->e.core = core;
	copy_text(m->e.output_id, EN_DEV_ID_LEN, device_id ? device_id : L"");
	m->e.stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
	if (!m->e.stop_event) {
		free(m);
		return NULL;
	}
	m->thread = CreateThread(NULL, 0, monitor_proc, m, 0, NULL);
	if (!m->thread) {
		CloseHandle(m->e.stop_event);
		free(m);
		return NULL;
	}
	return m;
}

enum en_engine_state en_monitor_state(en_monitor_t *m)
{
	if (!m || m->e.failed)
		return EN_ENGINE_FAILED;
	return m->running ? EN_ENGINE_RUNNING : EN_ENGINE_STARTING;
}

void en_monitor_error(en_monitor_t *m, WCHAR *text, size_t text_chars)
{
	en_engine_error(m ? &m->e : NULL, text, text_chars);
}

void en_monitor_stop(en_monitor_t *m)
{
	if (!m)
		return;
	const BOOL ended = stop_threads(&m->e, &m->thread, 1);
	en_core_set_monitor(m->e.core, false);
	if (!ended)
		return;
	CloseHandle(m->e.stop_event);
	free(m);
}
