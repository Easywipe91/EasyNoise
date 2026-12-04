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

/* EasyNoise for Windows: a small tray program that cleans up the microphone
 * with DeepFilterNet and plays the result to a device of your choice, for
 * example a virtual microphone cable, so any program (Discord, games, ...)
 * can use it. */

#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_win.h"
#include "en_core.h"
#include "log.h"
#include "selftest.h"
#include "update_win.h"
#include "version.h"

#define APP_NAME L"EasyNoise"
#define WINDOW_CLASS L"EasyNoiseWindow"
#define MUTEX_NAME L"Local\\EasyNoise.SingleInstance"
#define RUN_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"

/* Window messages */
#define WM_APP_TRAY (WM_APP + 1)
#define WM_APP_CORE_READY (WM_APP + 2)
#define WM_APP_SHOW (WM_APP + 3)
#define WM_APP_QUIT (WM_APP + 4)
#define WM_APP_UPDATE_CHECKED (WM_APP + 5)
#define WM_APP_UPDATE_DOWNLOADED (WM_APP + 6)

#define TIMER_TICK 1
#define TIMER_SAVE 2
#define TIMER_UPDATE_CHECK 3
#define TIMER_HEALTHY 4
#define TICK_MS 50
#define SAVE_DELAY_MS 600
#define RETRY_MS 3000
#define FIRST_UPDATE_CHECK_MS 10000
#define UPDATE_CHECK_INTERVAL_MS (12u * 60u * 60u * 1000u)
#define HEALTHY_AFTER_MS 20000

#define TRAY_ID 1

static void start_update_check(BOOL manual);
static void offer_update(void);

enum {
	ID_IN_COMBO = 100,
	ID_OUT_COMBO,
	ID_CHANNEL_COMBO,
	ID_REFRESH,
	ID_ENABLED,
	ID_ATTEN,
	ID_ATTEN_VALUE,
	ID_POST_FILTER,
	ID_EQ_ENABLED,
	ID_EQ_LOW_CUT,
	ID_EQ_BASS,
	ID_EQ_BASS_VALUE,
	ID_EQ_LOW_MID,
	ID_EQ_LOW_MID_VALUE,
	ID_EQ_PRESENCE,
	ID_EQ_PRESENCE_VALUE,
	ID_EQ_TREBLE,
	ID_EQ_TREBLE_VALUE,
	ID_METER_IN,
	ID_METER_OUT,
	ID_AUTOSTART,
	ID_AUTO_UPDATE,
	ID_UPDATE_BUTTON,
	ID_VERSION,
	ID_STATUS,
	ID_EQ_GROUP,
	ID_TRAY_OPEN = 200,
	ID_TRAY_TOGGLE,
	ID_TRAY_EXIT,
};

#define ATTEN_MIN 6
#define ATTEN_MAX 100
#define EQ_RANGE 12

/* ------------------------------------------------------------------------- */
/* Texts (German, or English on other Windows languages)                     */
/* ------------------------------------------------------------------------- */

static BOOL g_german = TRUE;
#define TR(de, en) (g_german ? L##de : L##en)

/* ------------------------------------------------------------------------- */
/* Settings                                                                  */
/* ------------------------------------------------------------------------- */

struct settings {
	WCHAR input_id[EN_DEV_ID_LEN];
	WCHAR output_id[EN_DEV_ID_LEN];
	int input_channel;
	BOOL enabled;
	int atten;
	BOOL post_filter;
	BOOL eq_enabled;
	BOOL eq_low_cut;
	int bass, low_mid, presence, treble;
	BOOL autostart;
	BOOL auto_update;
};

static void settings_defaults(struct settings *s)
{
	memset(s, 0, sizeof(*s));
	s->input_channel = EN_CHANNEL_AUTO;
	s->enabled = TRUE;
	s->atten = ATTEN_MAX;
	s->post_filter = TRUE;
	s->eq_enabled = FALSE;
	s->eq_low_cut = TRUE;
	s->bass = 3;
	s->low_mid = -2;
	s->presence = 2;
	s->treble = 1;
	s->autostart = FALSE;
	s->auto_update = TRUE;
}

static int clamp_int(int v, int lo, int hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static void settings_path(WCHAR *path, size_t chars)
{
	swprintf_s(path, chars, L"%ls\\settings.ini", en_data_dir());
}

static void settings_load(struct settings *s)
{
	WCHAR path[MAX_PATH];
	settings_path(path, MAX_PATH);
	settings_defaults(s);

	GetPrivateProfileStringW(L"audio", L"input", L"", s->input_id, EN_DEV_ID_LEN, path);
	GetPrivateProfileStringW(L"audio", L"output", L"", s->output_id, EN_DEV_ID_LEN, path);
	s->input_channel = clamp_int((int)GetPrivateProfileIntW(L"audio", L"channel", s->input_channel, path), 0, 40);
	s->enabled = GetPrivateProfileIntW(L"filter", L"enabled", s->enabled, path) != 0;
	s->atten = clamp_int((int)GetPrivateProfileIntW(L"filter", L"strength", s->atten, path), ATTEN_MIN, ATTEN_MAX);
	s->post_filter = GetPrivateProfileIntW(L"filter", L"post_filter", s->post_filter, path) != 0;
	s->eq_enabled = GetPrivateProfileIntW(L"eq", L"enabled", s->eq_enabled, path) != 0;
	s->eq_low_cut = GetPrivateProfileIntW(L"eq", L"low_cut", s->eq_low_cut, path) != 0;
	s->bass = clamp_int((int)GetPrivateProfileIntW(L"eq", L"bass", s->bass + 100, path) - 100, -EQ_RANGE, EQ_RANGE);
	s->low_mid = clamp_int((int)GetPrivateProfileIntW(L"eq", L"low_mid", s->low_mid + 100, path) - 100, -EQ_RANGE, EQ_RANGE);
	s->presence = clamp_int((int)GetPrivateProfileIntW(L"eq", L"presence", s->presence + 100, path) - 100, -EQ_RANGE, EQ_RANGE);
	s->treble = clamp_int((int)GetPrivateProfileIntW(L"eq", L"treble", s->treble + 100, path) - 100, -EQ_RANGE, EQ_RANGE);
	s->autostart = GetPrivateProfileIntW(L"app", L"autostart", s->autostart, path) != 0;
	s->auto_update = GetPrivateProfileIntW(L"app", L"auto_update", s->auto_update, path) != 0;
}

static void ini_write_int(const WCHAR *section, const WCHAR *key, int value, const WCHAR *path)
{
	WCHAR text[32];
	swprintf_s(text, 32, L"%d", value);
	WritePrivateProfileStringW(section, key, text, path);
}

static void settings_save(const struct settings *s)
{
	WCHAR path[MAX_PATH];
	settings_path(path, MAX_PATH);

	WritePrivateProfileStringW(L"audio", L"input", s->input_id, path);
	WritePrivateProfileStringW(L"audio", L"output", s->output_id, path);
	ini_write_int(L"audio", L"channel", s->input_channel, path);
	ini_write_int(L"filter", L"enabled", s->enabled, path);
	ini_write_int(L"filter", L"strength", s->atten, path);
	ini_write_int(L"filter", L"post_filter", s->post_filter, path);
	ini_write_int(L"eq", L"enabled", s->eq_enabled, path);
	ini_write_int(L"eq", L"low_cut", s->eq_low_cut, path);
	/* Stored with an offset of 100 so the INI reader (which only handles
	 * non-negative numbers) can read them back. */
	ini_write_int(L"eq", L"bass", s->bass + 100, path);
	ini_write_int(L"eq", L"low_mid", s->low_mid + 100, path);
	ini_write_int(L"eq", L"presence", s->presence + 100, path);
	ini_write_int(L"eq", L"treble", s->treble + 100, path);
	ini_write_int(L"app", L"autostart", s->autostart, path);
	ini_write_int(L"app", L"auto_update", s->auto_update, path);
}

static void autostart_apply(BOOL on)
{
	HKEY key;
	if (RegCreateKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL) != ERROR_SUCCESS)
		return;
	if (on) {
		WCHAR exe[MAX_PATH];
		DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
		if (n > 0 && n < MAX_PATH) {
			WCHAR command[MAX_PATH + 16];
			swprintf_s(command, MAX_PATH + 16, L"\"%ls\" --tray", exe);
			RegSetValueExW(key, APP_NAME, 0, REG_SZ, (const BYTE *)command,
				       (DWORD)((wcslen(command) + 1) * sizeof(WCHAR)));
		}
	} else {
		RegDeleteValueW(key, APP_NAME);
	}
	RegCloseKey(key);
}

/* ------------------------------------------------------------------------- */
/* Application state                                                         */
/* ------------------------------------------------------------------------- */

static struct app {
	HINSTANCE instance;
	HWND hwnd;
	HFONT font;
	HICON icon_big;
	HICON icon_small;
	int dpi;
	UINT taskbar_created;
	BOOL quitting;
	BOOL start_hidden;

	struct settings cfg;

	en_core_t *core;
	HANDLE core_thread;

	en_engine_t *engine;
	ULONGLONG engine_failed_at;
	enum en_engine_state last_state;
	WCHAR engine_error[256];

	struct en_device_list inputs;
	struct en_device_list outputs;
	UINT input_channels;

	HWND in_combo, out_combo, channel_combo;
	HWND enabled_check, atten_slider, atten_value, post_check;
	HWND eq_check, low_cut_check;
	HWND eq_slider[4], eq_value[4];
	HWND meter_in, meter_out;
	HWND autostart_check, status;
	HWND auto_update_check, version_label, update_button;

	struct en_release available; /* newer release found by the last check */
	BOOL has_available;
	BOOL update_busy;
	BOOL updated_start;
	WCHAR rolled_back_from[32];

	float shown_in, shown_out;
	WCHAR status_text[512];
} A;

static int S(int v)
{
	return MulDiv(v, A.dpi, 96);
}

static void set_status(const WCHAR *text)
{
	if (wcscmp(A.status_text, text) == 0)
		return;
	wcsncpy_s(A.status_text, 512, text, _TRUNCATE);
	if (A.status)
		SetWindowTextW(A.status, text);
}

static struct en_core_params make_params(void)
{
	struct en_core_params p;
	en_core_default_params(&p);
	p.enabled = A.cfg.enabled;
	p.atten_db = (float)A.cfg.atten;
	p.post_filter = A.cfg.post_filter ? 0.02f : 0.0f;
	p.eq.enabled = A.cfg.eq_enabled;
	p.eq.low_cut = A.cfg.eq_low_cut;
	p.eq.bass_db = A.cfg.bass;
	p.eq.low_mid_db = A.cfg.low_mid;
	p.eq.presence_db = A.cfg.presence;
	p.eq.treble_db = A.cfg.treble;
	return p;
}

static void push_params(void)
{
	if (A.core) {
		struct en_core_params p = make_params();
		en_core_set_params(A.core, &p);
	}
}

static void schedule_save(void)
{
	SetTimer(A.hwnd, TIMER_SAVE, SAVE_DELAY_MS, NULL);
}

/* ------------------------------------------------------------------------- */
/* Engine control                                                            */
/* ------------------------------------------------------------------------- */

static void engine_stop_now(void)
{
	if (A.engine) {
		en_engine_stop(A.engine);
		A.engine = NULL;
	}
	A.last_state = EN_ENGINE_STARTING;
}

static const WCHAR *device_name_by_id(const struct en_device_list *list, const WCHAR *id)
{
	for (int i = 0; i < list->count; i++)
		if (wcscmp(list->dev[i].id, id) == 0)
			return list->dev[i].name;
	return NULL;
}

static void engine_restart(void)
{
	engine_stop_now();
	A.engine_error[0] = 0;

	if (!A.core) {
		set_status(TR("Lade KI-Modell ...", "Loading AI model ..."));
		return;
	}
	if (!A.cfg.input_id[0] || !A.cfg.output_id[0]) {
		set_status(TR("Bitte Mikrofon und Ausgabegerät wählen.",
			      "Please choose a microphone and an output device."));
		return;
	}
	if (wcscmp(A.cfg.input_id, A.cfg.output_id) == 0) {
		set_status(TR("Eingang und Ausgang dürfen nicht dasselbe Gerät sein.",
			      "Input and output must not be the same device."));
		return;
	}

	push_params();
	en_log(L"starting stream (input channel setting %d)", A.cfg.input_channel);
	A.engine = en_engine_start(A.core, A.cfg.input_id, A.cfg.output_id, A.cfg.input_channel);
	if (!A.engine) {
		set_status(TR("Audio konnte nicht gestartet werden.", "Could not start audio."));
		A.engine_failed_at = GetTickCount64();
		A.last_state = EN_ENGINE_FAILED;
		return;
	}
	set_status(TR("Starte ...", "Starting ..."));
}

/* ------------------------------------------------------------------------- */
/* Controls                                                                  */
/* ------------------------------------------------------------------------- */

static HWND make_control(const WCHAR *cls, const WCHAR *text, DWORD style, int x, int y, int w, int h, int id)
{
	HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), A.hwnd,
				 (HMENU)(INT_PTR)id, A.instance, NULL);
	return c;
}

static HWND make_label(const WCHAR *text, int x, int y, int w, int h)
{
	return make_control(L"STATIC", text, SS_LEFT, x, y, w, h, -1);
}

static HWND make_slider(int x, int y, int w, int id, int lo, int hi)
{
	HWND c = make_control(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, x, y, w, 26, id);
	SendMessageW(c, TBM_SETRANGE, TRUE, MAKELPARAM(lo, hi));
	SendMessageW(c, TBM_SETPAGESIZE, 0, 1);
	SendMessageW(c, TBM_SETLINESIZE, 0, 1);
	return c;
}

static void show_atten_text(void)
{
	WCHAR text[32];
	if (A.cfg.atten >= ATTEN_MAX)
		wcscpy_s(text, 32, TR("maximal", "maximum"));
	else
		swprintf_s(text, 32, L"%d dB", A.cfg.atten);
	SetWindowTextW(A.atten_value, text);
}

static int *eq_value_ptr(int index)
{
	switch (index) {
	case 0:
		return &A.cfg.bass;
	case 1:
		return &A.cfg.low_mid;
	case 2:
		return &A.cfg.presence;
	default:
		return &A.cfg.treble;
	}
}

static void show_eq_text(int index)
{
	WCHAR text[32];
	swprintf_s(text, 32, L"%+d dB", *eq_value_ptr(index));
	SetWindowTextW(A.eq_value[index], text);
}

static void enable_eq_controls(void)
{
	BOOL on = A.cfg.eq_enabled;
	EnableWindow(A.low_cut_check, on);
	for (int i = 0; i < 4; i++) {
		EnableWindow(A.eq_slider[i], on);
		EnableWindow(A.eq_value[i], on);
	}
}

static void fill_channel_combo(void)
{
	SendMessageW(A.channel_combo, CB_RESETCONTENT, 0, 0);
	SendMessageW(A.channel_combo, CB_ADDSTRING, 0, (LPARAM)TR("Automatisch", "Automatic"));
	SendMessageW(A.channel_combo, CB_ADDSTRING, 0, (LPARAM)TR("Alle Kanäle mischen", "Mix all channels"));
	UINT channels = A.input_channels > 16 ? 16 : A.input_channels;
	for (UINT c = 0; c < channels; c++) {
		WCHAR text[32];
		swprintf_s(text, 32, TR("Nur Kanal %u", "Channel %u only"), c + 1);
		SendMessageW(A.channel_combo, CB_ADDSTRING, 0, (LPARAM)text);
	}
	int count = 2 + (int)channels;
	if (A.cfg.input_channel >= count)
		A.cfg.input_channel = EN_CHANNEL_AUTO;
	SendMessageW(A.channel_combo, CB_SETCURSEL, (WPARAM)A.cfg.input_channel, 0);
}

static BOOL looks_virtual(const WCHAR *name)
{
	static const WCHAR *hints[] = {L"cable", L"virtual", L"voicemeeter", L"vb-audio", L"hi-fi", L"vac", L"loopback"};
	WCHAR lower[EN_DEV_NAME_LEN];
	wcsncpy_s(lower, EN_DEV_NAME_LEN, name, _TRUNCATE);
	_wcslwr_s(lower, EN_DEV_NAME_LEN);
	for (size_t i = 0; i < sizeof(hints) / sizeof(hints[0]); i++)
		if (wcsstr(lower, hints[i]))
			return TRUE;
	return FALSE;
}

static void fill_device_combos(void)
{
	SendMessageW(A.in_combo, CB_RESETCONTENT, 0, 0);
	SendMessageW(A.out_combo, CB_RESETCONTENT, 0, 0);

	int in_sel = -1, out_sel = -1, in_default = -1, out_virtual = -1;

	for (int i = 0; i < A.inputs.count; i++) {
		WCHAR text[EN_DEV_NAME_LEN + 32];
		swprintf_s(text, EN_DEV_NAME_LEN + 32, L"%ls%ls", A.inputs.dev[i].name,
			   A.inputs.dev[i].is_default ? TR("  (Standard)", "  (default)") : L"");
		SendMessageW(A.in_combo, CB_ADDSTRING, 0, (LPARAM)text);
		if (A.cfg.input_id[0] && wcscmp(A.cfg.input_id, A.inputs.dev[i].id) == 0)
			in_sel = i;
		if (A.inputs.dev[i].is_default)
			in_default = i;
	}
	for (int i = 0; i < A.outputs.count; i++) {
		WCHAR text[EN_DEV_NAME_LEN + 32];
		swprintf_s(text, EN_DEV_NAME_LEN + 32, L"%ls%ls", A.outputs.dev[i].name,
			   A.outputs.dev[i].is_default ? TR("  (Standard)", "  (default)") : L"");
		SendMessageW(A.out_combo, CB_ADDSTRING, 0, (LPARAM)text);
		if (A.cfg.output_id[0] && wcscmp(A.cfg.output_id, A.outputs.dev[i].id) == 0)
			out_sel = i;
		if (out_virtual < 0 && looks_virtual(A.outputs.dev[i].name))
			out_virtual = i;
	}

	/* First start: suggest the default microphone and, only if one is
	 * recognisable, a virtual cable. Never the speakers by default - that
	 * would play the microphone through them. */
	if (in_sel < 0 && !A.cfg.input_id[0] && in_default >= 0) {
		in_sel = in_default;
		wcscpy_s(A.cfg.input_id, EN_DEV_ID_LEN, A.inputs.dev[in_sel].id);
	}
	if (out_sel < 0 && !A.cfg.output_id[0] && out_virtual >= 0) {
		out_sel = out_virtual;
		wcscpy_s(A.cfg.output_id, EN_DEV_ID_LEN, A.outputs.dev[out_sel].id);
	}

	SendMessageW(A.in_combo, CB_SETCURSEL, (WPARAM)in_sel, 0);
	SendMessageW(A.out_combo, CB_SETCURSEL, (WPARAM)out_sel, 0);

	A.input_channels = A.cfg.input_id[0] ? en_device_channels(A.cfg.input_id, TRUE) : 0;
	fill_channel_combo();
}

static void refresh_devices(void)
{
	en_list_devices(TRUE, &A.inputs);
	en_list_devices(FALSE, &A.outputs);
	en_log(L"devices: %d inputs, %d outputs", A.inputs.count, A.outputs.count);
	fill_device_combos();
}

static void create_controls(void)
{
	int y = 12;
	const int left = 14, width = 452;

	make_label(TR("Mikrofon (Eingang):", "Microphone (input):"), left, y, width, 18);
	A.in_combo = make_control(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, left, y + 18, width, 240,
				  ID_IN_COMBO);
	y += 52;

	make_label(TR("Ausgabe (virtuelles Gerät, z. B. \"Cable Input\"):", "Output (virtual device, e.g. \"Cable Input\"):"),
		   left, y, width, 18);
	A.out_combo = make_control(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, left, y + 18, width,
				   240, ID_OUT_COMBO);
	y += 52;

	make_label(TR("Mikrofon-Kanal:", "Microphone channel:"), left, y + 4, 134, 18);
	A.channel_combo = make_control(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, left + 138, y, 144,
				       200, ID_CHANNEL_COMBO);
	make_control(L"BUTTON", TR("Geräte neu laden", "Reload devices"), BS_PUSHBUTTON | WS_TABSTOP, left + 296, y - 1,
		     width - 296, 26, ID_REFRESH);
	y += 40;

	A.enabled_check = make_control(L"BUTTON", TR("Rauschunterdrückung aktiv", "Noise suppression on"),
				       BS_AUTOCHECKBOX | WS_TABSTOP, left, y, width, 20, ID_ENABLED);
	y += 26;

	make_label(TR("Stärke:", "Strength:"), left + 18, y + 3, 56, 18);
	A.atten_slider = make_slider(left + 76, y, 280, ID_ATTEN, ATTEN_MIN, ATTEN_MAX);
	A.atten_value = make_label(L"", left + 364, y + 3, 90, 18);
	y += 28;

	A.post_check = make_control(L"BUTTON", TR("Nachfilter (entfernt Restrauschen)", "Post filter (removes remaining noise)"),
				    BS_AUTOCHECKBOX | WS_TABSTOP, left + 18, y, width - 18, 20, ID_POST_FILTER);
	y += 32;

	make_control(L"BUTTON", TR("Stimm-Equalizer", "Voice equalizer"), BS_GROUPBOX, left - 4, y, width + 8, 190,
		     ID_EQ_GROUP);
	y += 22;
	A.eq_check = make_control(L"BUTTON", TR("Equalizer aktiv", "Equalizer on"), BS_AUTOCHECKBOX | WS_TABSTOP,
				  left + 10, y, 200, 20, ID_EQ_ENABLED);
	A.low_cut_check = make_control(L"BUTTON", TR("Tiefenfilter (80 Hz)", "Low cut (80 Hz)"),
				       BS_AUTOCHECKBOX | WS_TABSTOP, left + 230, y, 210, 20, ID_EQ_LOW_CUT);
	y += 28;

	static const struct {
		const WCHAR *de, *en;
	} names[4] = {
		{L"Bass (180 Hz)", L"Bass (180 Hz)"},
		{L"Tiefmitten (400 Hz)", L"Low mids (400 Hz)"},
		{L"Präsenz (3,5 kHz)", L"Presence (3.5 kHz)"},
		{L"Höhen (8 kHz)", L"Treble (8 kHz)"},
	};
	const int slider_ids[4] = {ID_EQ_BASS, ID_EQ_LOW_MID, ID_EQ_PRESENCE, ID_EQ_TREBLE};
	for (int i = 0; i < 4; i++) {
		make_label(g_german ? names[i].de : names[i].en, left + 10, y + 3, 130, 18);
		A.eq_slider[i] = make_slider(left + 142, y, 230, slider_ids[i], -EQ_RANGE, EQ_RANGE);
		A.eq_value[i] = make_label(L"", left + 380, y + 3, 70, 18);
		y += 30;
	}
	y += 14;

	make_label(TR("Eingang:", "Input:"), left, y + 1, 62, 18);
	A.meter_in = make_control(PROGRESS_CLASSW, L"", PBS_SMOOTH, left + 64, y, width - 64, 14, ID_METER_IN);
	y += 20;
	make_label(TR("Ausgang:", "Output:"), left, y + 1, 62, 18);
	A.meter_out = make_control(PROGRESS_CLASSW, L"", PBS_SMOOTH, left + 64, y, width - 64, 14, ID_METER_OUT);
	y += 28;

	A.autostart_check = make_control(L"BUTTON", TR("Mit Windows starten (im Hintergrund)", "Start with Windows (in the background)"),
					 BS_AUTOCHECKBOX | WS_TABSTOP, left, y, width, 20, ID_AUTOSTART);
	y += 28;

	A.auto_update_check = make_control(L"BUTTON", TR("Automatisch nach Updates suchen", "Check for updates automatically"),
					   BS_AUTOCHECKBOX | WS_TABSTOP, left, y, width, 20, ID_AUTO_UPDATE);
	y += 28;

	WCHAR version_text[64];
	swprintf_s(version_text, 64, L"EasyNoise %ls", EN_VERSION_WSTRING);
	A.version_label = make_label(version_text, left, y + 5, 240, 18);
	A.update_button = make_control(L"BUTTON", TR("Nach Updates suchen", "Check for updates"), BS_PUSHBUTTON | WS_TABSTOP,
				       left + 250, y, width - 250, 26, ID_UPDATE_BUTTON);
	y += 38;

	A.status = make_control(L"STATIC", L"", SS_LEFT, left, y, width, 36, ID_STATUS);

	SendMessageW(A.meter_in, PBM_SETRANGE32, 0, 100);
	SendMessageW(A.meter_out, PBM_SETRANGE32, 0, 100);

	/* Font */
	NONCLIENTMETRICSW ncm;
	memset(&ncm, 0, sizeof(ncm));
	ncm.cbSize = sizeof(ncm);
	if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0))
		A.font = CreateFontIndirectW(&ncm.lfMessageFont);
	if (A.font) {
		for (HWND child = GetWindow(A.hwnd, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
			SendMessageW(child, WM_SETFONT, (WPARAM)A.font, TRUE);
	}
}

/* Shows the settings in the controls. */
static void load_controls(void)
{
	SendMessageW(A.enabled_check, BM_SETCHECK, A.cfg.enabled ? BST_CHECKED : BST_UNCHECKED, 0);
	SendMessageW(A.atten_slider, TBM_SETPOS, TRUE, A.cfg.atten);
	show_atten_text();
	SendMessageW(A.post_check, BM_SETCHECK, A.cfg.post_filter ? BST_CHECKED : BST_UNCHECKED, 0);
	SendMessageW(A.eq_check, BM_SETCHECK, A.cfg.eq_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
	SendMessageW(A.low_cut_check, BM_SETCHECK, A.cfg.eq_low_cut ? BST_CHECKED : BST_UNCHECKED, 0);
	for (int i = 0; i < 4; i++) {
		SendMessageW(A.eq_slider[i], TBM_SETPOS, TRUE, *eq_value_ptr(i));
		show_eq_text(i);
	}
	SendMessageW(A.autostart_check, BM_SETCHECK, A.cfg.autostart ? BST_CHECKED : BST_UNCHECKED, 0);
	SendMessageW(A.auto_update_check, BM_SETCHECK, A.cfg.auto_update ? BST_CHECKED : BST_UNCHECKED, 0);
	enable_eq_controls();
}

/* ------------------------------------------------------------------------- */
/* Tray icon                                                                 */
/* ------------------------------------------------------------------------- */

static void tray_update(DWORD message)
{
	NOTIFYICONDATAW nid;
	memset(&nid, 0, sizeof(nid));
	nid.cbSize = sizeof(nid);
	nid.hWnd = A.hwnd;
	nid.uID = TRAY_ID;
	nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
	nid.uCallbackMessage = WM_APP_TRAY;
	nid.hIcon = A.icon_small;
	swprintf_s(nid.szTip, ARRAYSIZE(nid.szTip), L"EasyNoise - %ls", A.cfg.enabled ? TR("an", "on") : TR("aus", "off"));
	Shell_NotifyIconW(message, &nid);
}

static void tray_remove(void)
{
	NOTIFYICONDATAW nid;
	memset(&nid, 0, sizeof(nid));
	nid.cbSize = sizeof(nid);
	nid.hWnd = A.hwnd;
	nid.uID = TRAY_ID;
	Shell_NotifyIconW(NIM_DELETE, &nid);
}

static void show_window(void)
{
	ShowWindow(A.hwnd, SW_SHOWNORMAL);
	ShowWindow(A.hwnd, SW_RESTORE);
	SetForegroundWindow(A.hwnd);
}

static void tray_menu(void)
{
	HMENU menu = CreatePopupMenu();
	if (!menu)
		return;
	AppendMenuW(menu, MF_STRING, ID_TRAY_OPEN, TR("Öffnen", "Open"));
	AppendMenuW(menu, MF_STRING | (A.cfg.enabled ? MF_CHECKED : 0), ID_TRAY_TOGGLE,
		    TR("Rauschunterdrückung aktiv", "Noise suppression on"));
	AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
	AppendMenuW(menu, MF_STRING, ID_TRAY_EXIT, TR("Beenden", "Exit"));

	POINT pt;
	GetCursorPos(&pt);
	SetForegroundWindow(A.hwnd);
	TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, A.hwnd, NULL);
	PostMessageW(A.hwnd, WM_NULL, 0, 0);
	DestroyMenu(menu);
}

/* ------------------------------------------------------------------------- */
/* Window                                                                    */
/* ------------------------------------------------------------------------- */

static DWORD WINAPI core_thread_proc(LPVOID param)
{
	(void)param;
	en_core_t *core = en_core_create();
	en_log(core ? L"AI model loaded" : L"AI model could not be loaded");
	PostMessageW(A.hwnd, WM_APP_CORE_READY, 0, (LPARAM)core);
	return 0;
}

static int level_to_percent(float peak)
{
	if (peak <= 0.00001f)
		return 0;
	float db = 20.0f * log10f(peak);
	int v = (int)((db + 60.0f) * (100.0f / 60.0f));
	return clamp_int(v, 0, 100);
}

static void on_tick(void)
{
	/* Meters */
	if (A.core && A.engine) {
		static unsigned long long logged_underruns = 0, logged_overruns = 0;
		struct en_core_stats st;
		en_core_get_stats(A.core, &st);
		if (st.underruns != logged_underruns || st.overruns != logged_overruns) {
			logged_underruns = st.underruns;
			logged_overruns = st.overruns;
			en_log(L"audio gaps so far: %llu underruns, %llu overruns", logged_underruns, logged_overruns);
		}
		A.shown_in = st.in_peak > A.shown_in * 0.85f ? st.in_peak : A.shown_in * 0.85f;
		A.shown_out = st.out_peak > A.shown_out * 0.85f ? st.out_peak : A.shown_out * 0.85f;
	} else {
		A.shown_in *= 0.7f;
		A.shown_out *= 0.7f;
	}
	if (IsWindowVisible(A.hwnd) && !IsIconic(A.hwnd)) {
		SendMessageW(A.meter_in, PBM_SETPOS, (WPARAM)level_to_percent(A.shown_in), 0);
		SendMessageW(A.meter_out, PBM_SETPOS, (WPARAM)level_to_percent(A.shown_out), 0);
	}

	/* Engine state */
	if (A.engine) {
		enum en_engine_state state = en_engine_state(A.engine);
		if (state == EN_ENGINE_RUNNING) {
			if (A.last_state != EN_ENGINE_RUNNING) {
				const WCHAR *out_name = device_name_by_id(&A.outputs, A.cfg.output_id);
				WCHAR text[512];
				swprintf_s(text, 512, TR("Läuft  →  Ausgabe: %ls", "Running  →  output: %ls"),
					   out_name ? out_name : L"?");
				set_status(text);
				en_log(L"stream running");
			}
		} else if (state == EN_ENGINE_FAILED) {
			if (A.last_state != EN_ENGINE_FAILED) {
				en_engine_error(A.engine, A.engine_error, 256);
				A.engine_failed_at = GetTickCount64();
				WCHAR text[512];
				swprintf_s(text, 512, TR("Fehler: %ls\r\nNeuer Versuch in wenigen Sekunden ...",
							 "Error: %ls\r\nRetrying in a few seconds ..."),
					   A.engine_error);
				set_status(text);
			}
			if (GetTickCount64() - A.engine_failed_at >= RETRY_MS) {
				en_log(L"retrying stream");
				en_engine_stop(A.engine);
				A.engine = NULL;
				/* Devices may have appeared or vanished. */
				refresh_devices();
				engine_restart();
				return;
			}
		}
		A.last_state = state;
	}
}

static LRESULT on_command(WPARAM wparam, LPARAM lparam)
{
	const int id = LOWORD(wparam);
	const int code = HIWORD(wparam);
	(void)lparam;

	switch (id) {
	case ID_IN_COMBO:
		if (code == CBN_SELCHANGE) {
			int sel = (int)SendMessageW(A.in_combo, CB_GETCURSEL, 0, 0);
			if (sel >= 0 && sel < A.inputs.count) {
				wcscpy_s(A.cfg.input_id, EN_DEV_ID_LEN, A.inputs.dev[sel].id);
				A.input_channels = en_device_channels(A.cfg.input_id, TRUE);
				A.cfg.input_channel = EN_CHANNEL_AUTO;
				fill_channel_combo();
				schedule_save();
				engine_restart();
			}
		}
		break;
	case ID_OUT_COMBO:
		if (code == CBN_SELCHANGE) {
			int sel = (int)SendMessageW(A.out_combo, CB_GETCURSEL, 0, 0);
			if (sel >= 0 && sel < A.outputs.count) {
				wcscpy_s(A.cfg.output_id, EN_DEV_ID_LEN, A.outputs.dev[sel].id);
				schedule_save();
				engine_restart();
			}
		}
		break;
	case ID_CHANNEL_COMBO:
		if (code == CBN_SELCHANGE) {
			int sel = (int)SendMessageW(A.channel_combo, CB_GETCURSEL, 0, 0);
			if (sel >= 0) {
				A.cfg.input_channel = sel;
				schedule_save();
				engine_restart();
			}
		}
		break;
	case ID_REFRESH:
		if (code == BN_CLICKED) {
			refresh_devices();
			engine_restart();
		}
		break;
	case ID_ENABLED:
	case ID_TRAY_TOGGLE:
		if (id == ID_TRAY_TOGGLE || code == BN_CLICKED) {
			if (id == ID_TRAY_TOGGLE)
				A.cfg.enabled = !A.cfg.enabled;
			else
				A.cfg.enabled = SendMessageW(A.enabled_check, BM_GETCHECK, 0, 0) == BST_CHECKED;
			SendMessageW(A.enabled_check, BM_SETCHECK, A.cfg.enabled ? BST_CHECKED : BST_UNCHECKED, 0);
			push_params();
			tray_update(NIM_MODIFY);
			schedule_save();
		}
		break;
	case ID_POST_FILTER:
		if (code == BN_CLICKED) {
			A.cfg.post_filter = SendMessageW(A.post_check, BM_GETCHECK, 0, 0) == BST_CHECKED;
			push_params();
			schedule_save();
		}
		break;
	case ID_EQ_ENABLED:
		if (code == BN_CLICKED) {
			A.cfg.eq_enabled = SendMessageW(A.eq_check, BM_GETCHECK, 0, 0) == BST_CHECKED;
			enable_eq_controls();
			push_params();
			schedule_save();
		}
		break;
	case ID_EQ_LOW_CUT:
		if (code == BN_CLICKED) {
			A.cfg.eq_low_cut = SendMessageW(A.low_cut_check, BM_GETCHECK, 0, 0) == BST_CHECKED;
			push_params();
			schedule_save();
		}
		break;
	case ID_AUTOSTART:
		if (code == BN_CLICKED) {
			A.cfg.autostart = SendMessageW(A.autostart_check, BM_GETCHECK, 0, 0) == BST_CHECKED;
			autostart_apply(A.cfg.autostart);
			schedule_save();
		}
		break;
	case ID_AUTO_UPDATE:
		if (code == BN_CLICKED) {
			A.cfg.auto_update = SendMessageW(A.auto_update_check, BM_GETCHECK, 0, 0) == BST_CHECKED;
			schedule_save();
		}
		break;
	case ID_UPDATE_BUTTON:
		if (code == BN_CLICKED) {
			if (A.has_available)
				offer_update();
			else
				start_update_check(TRUE);
		}
		break;
	case ID_TRAY_OPEN:
		show_window();
		break;
	case ID_TRAY_EXIT:
		A.quitting = TRUE;
		DestroyWindow(A.hwnd);
		break;
	}
	return 0;
}

static void on_hscroll(LPARAM lparam)
{
	HWND slider = (HWND)lparam;
	if (slider == A.atten_slider) {
		A.cfg.atten = clamp_int((int)SendMessageW(slider, TBM_GETPOS, 0, 0), ATTEN_MIN, ATTEN_MAX);
		show_atten_text();
	} else {
		for (int i = 0; i < 4; i++) {
			if (slider == A.eq_slider[i]) {
				*eq_value_ptr(i) = clamp_int((int)SendMessageW(slider, TBM_GETPOS, 0, 0), -EQ_RANGE, EQ_RANGE);
				show_eq_text(i);
			}
		}
	}
	push_params();
	schedule_save();
}


/* ------------------------------------------------------------------------- */
/* Updates                                                                   */
/* ------------------------------------------------------------------------- */

struct update_job {
	BOOL manual;
	BOOL ok;
	struct en_release release;
	WCHAR error[256];
};

struct download_job {
	struct en_release release;
	WCHAR path[MAX_PATH];
	BOOL ok;
	WCHAR error[256];
};

static void tray_balloon(const WCHAR *title, const WCHAR *text)
{
	NOTIFYICONDATAW nid;
	memset(&nid, 0, sizeof(nid));
	nid.cbSize = sizeof(nid);
	nid.hWnd = A.hwnd;
	nid.uID = TRAY_ID;
	nid.uFlags = NIF_INFO;
	nid.dwInfoFlags = NIIF_INFO;
	wcsncpy_s(nid.szInfoTitle, ARRAYSIZE(nid.szInfoTitle), title, _TRUNCATE);
	wcsncpy_s(nid.szInfo, ARRAYSIZE(nid.szInfo), text, _TRUNCATE);
	Shell_NotifyIconW(NIM_MODIFY, &nid);
}

static void show_version_state(void)
{
	WCHAR text[160];
	if (A.has_available)
		swprintf_s(text, 160, TR("EasyNoise %ls  -  Update %d.%d.%d verfügbar", "EasyNoise %ls  -  update %d.%d.%d available"),
			   EN_VERSION_WSTRING, A.available.major, A.available.minor, A.available.patch);
	else
		swprintf_s(text, 160, L"EasyNoise %ls", EN_VERSION_WSTRING);
	SetWindowTextW(A.version_label, text);

	if (A.update_busy) {
		EnableWindow(A.update_button, FALSE);
		return;
	}
	EnableWindow(A.update_button, TRUE);
	if (A.has_available) {
		swprintf_s(text, 160, TR("Auf %d.%d.%d aktualisieren", "Update to %d.%d.%d"), A.available.major,
			   A.available.minor, A.available.patch);
		SetWindowTextW(A.update_button, text);
	} else {
		SetWindowTextW(A.update_button, TR("Nach Updates suchen", "Check for updates"));
	}
}

static DWORD WINAPI update_check_proc(LPVOID param)
{
	struct update_job *job = param;
	job->ok = en_update_check(&job->release, job->error, ARRAYSIZE(job->error));
	if (!PostMessageW(A.hwnd, WM_APP_UPDATE_CHECKED, 0, (LPARAM)job)) {
		en_release_clear(&job->release);
		free(job);
	}
	return 0;
}

static void start_update_check(BOOL manual)
{
	if (A.update_busy)
		return;
	struct update_job *job = calloc(1, sizeof(*job));
	if (!job)
		return;
	job->manual = manual;
	A.update_busy = TRUE;
	if (manual)
		SetWindowTextW(A.update_button, TR("Suche ...", "Checking ..."));
	show_version_state();
	HANDLE thread = CreateThread(NULL, 0, update_check_proc, job, 0, NULL);
	if (!thread) {
		free(job);
		A.update_busy = FALSE;
		show_version_state();
		return;
	}
	CloseHandle(thread);
}

static DWORD WINAPI update_download_proc(LPVOID param)
{
	struct download_job *job = param;
	job->ok = en_update_download(&job->release, job->path, MAX_PATH, job->error, ARRAYSIZE(job->error));
	if (!PostMessageW(A.hwnd, WM_APP_UPDATE_DOWNLOADED, 0, (LPARAM)job)) {
		en_release_clear(&job->release);
		free(job);
	}
	return 0;
}

/* Asks whether to install the release found by the last check and starts the
 * download. */
static void offer_update(void)
{
	if (!A.has_available || A.update_busy)
		return;

	WCHAR notes[1400] = L"";
	if (A.available.notes)
		wcsncpy_s(notes, ARRAYSIZE(notes), A.available.notes, _TRUNCATE);

	WCHAR text[2400];
	swprintf_s(text, ARRAYSIZE(text),
		   TR("Version %d.%d.%d ist verfügbar (installiert: %ls).\n\n%ls\n\nJetzt aktualisieren? EasyNoise startet dabei neu.",
		      "Version %d.%d.%d is available (installed: %ls).\n\n%ls\n\nUpdate now? EasyNoise restarts.") ,
		   A.available.major, A.available.minor, A.available.patch, EN_VERSION_WSTRING, notes);
	if (MessageBoxW(A.hwnd, text, TR("EasyNoise - Update", "EasyNoise - update"), MB_YESNO | MB_ICONQUESTION) != IDYES)
		return;

	struct download_job *job = calloc(1, sizeof(*job));
	if (!job)
		return;
	job->release = A.available;
	if (A.available.notes) {
		job->release.notes = _wcsdup(A.available.notes);
	}
	A.update_busy = TRUE;
	set_status(TR("Lade Update ...", "Downloading update ..."));
	show_version_state();
	HANDLE thread = CreateThread(NULL, 0, update_download_proc, job, 0, NULL);
	if (!thread) {
		en_release_clear(&job->release);
		free(job);
		A.update_busy = FALSE;
		show_version_state();
		return;
	}
	CloseHandle(thread);
}

static void on_update_checked(struct update_job *job)
{
	A.update_busy = FALSE;

	if (!job->ok) {
		if (job->manual) {
			WCHAR text[400];
			swprintf_s(text, 400, TR("Die Suche nach Updates hat nicht geklappt:\n%ls", "Checking for updates failed:\n%ls"),
				   job->error);
			MessageBoxW(A.hwnd, text, TR("EasyNoise - Update", "EasyNoise - update"), MB_OK | MB_ICONWARNING);
		}
		show_version_state();
	} else {
		int newer = en_version_compare(job->release.major, job->release.minor, job->release.patch, EN_VERSION_MAJOR,
					       EN_VERSION_MINOR, EN_VERSION_PATCH);
		WCHAR skipped[32];
		en_update_skipped_version(skipped, 32);
		WCHAR tag[32];
		swprintf_s(tag, 32, L"%d.%d.%d", job->release.major, job->release.minor, job->release.patch);

		if (newer > 0 && (job->manual || wcscmp(skipped, tag) != 0)) {
			en_release_clear(&A.available);
			A.available = job->release;
			memset(&job->release, 0, sizeof(job->release));
			A.has_available = TRUE;
			show_version_state();
			en_log(L"update available: %ls", tag);

			if (job->manual) {
				offer_update();
			} else if (!IsWindowVisible(A.hwnd)) {
				WCHAR text[160];
				swprintf_s(text, 160, TR("Version %ls ist verfügbar. Zum Installieren hier klicken.",
							 "Version %ls is available. Click here to install."), tag);
				tray_balloon(L"EasyNoise", text);
			}
		} else {
			if (newer <= 0) {
				en_release_clear(&A.available);
				A.has_available = FALSE;
			}
			show_version_state();
			if (job->manual) {
				WCHAR text[200];
				swprintf_s(text, 200, TR("Du hast die neueste Version (%ls).", "You have the newest version (%ls)."),
					   EN_VERSION_WSTRING);
				MessageBoxW(A.hwnd, text, TR("EasyNoise - Update", "EasyNoise - update"), MB_OK | MB_ICONINFORMATION);
			}
		}
	}
	en_release_clear(&job->release);
	free(job);
}

static void on_update_downloaded(struct download_job *job)
{
	A.update_busy = FALSE;

	if (!job->ok) {
		WCHAR text[400];
		swprintf_s(text, 400, TR("Das Update konnte nicht geladen werden:\n%ls", "The update could not be downloaded:\n%ls"),
			   job->error);
		en_log(L"update download failed: %ls", job->error);
		set_status(TR("Update fehlgeschlagen.", "Update failed."));
		MessageBoxW(A.hwnd, text, TR("EasyNoise - Update", "EasyNoise - update"), MB_OK | MB_ICONWARNING);
		show_version_state();
	} else {
		WCHAR error[256] = L"";
		settings_save(&A.cfg);
		if (en_update_install(job->path, &job->release, error, ARRAYSIZE(error))) {
			/* The new version is starting; this one leaves. */
			A.quitting = TRUE;
			DestroyWindow(A.hwnd);
		} else {
			WCHAR text[400];
			swprintf_s(text, 400, TR("Das Update konnte nicht installiert werden:\n%ls", "The update could not be installed:\n%ls"),
				   error);
			en_log(L"update install failed: %ls", error);
			set_status(TR("Update fehlgeschlagen.", "Update failed."));
			MessageBoxW(A.hwnd, text, TR("EasyNoise - Update", "EasyNoise - update"), MB_OK | MB_ICONWARNING);
			DeleteFileW(job->path);
			show_version_state();
		}
	}
	en_release_clear(&job->release);
	free(job);
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
	if (message == A.taskbar_created && A.taskbar_created != 0) {
		tray_update(NIM_ADD);
		return 0;
	}

	switch (message) {
	case WM_CREATE:
		A.hwnd = hwnd;
		return 0;
	case WM_COMMAND:
		return on_command(wparam, lparam);
	case WM_HSCROLL:
		on_hscroll(lparam);
		return 0;
	case WM_TIMER:
		if (wparam == TIMER_TICK) {
			on_tick();
		} else if (wparam == TIMER_SAVE) {
			KillTimer(hwnd, TIMER_SAVE);
			settings_save(&A.cfg);
		} else if (wparam == TIMER_UPDATE_CHECK) {
			SetTimer(hwnd, TIMER_UPDATE_CHECK, UPDATE_CHECK_INTERVAL_MS, NULL);
			if (A.cfg.auto_update)
				start_update_check(FALSE);
		} else if (wparam == TIMER_HEALTHY) {
			KillTimer(hwnd, TIMER_HEALTHY);
			en_update_confirm_healthy();
		}
		return 0;
	case WM_APP_CORE_READY:
		A.core = (en_core_t *)lparam;
		if (A.core_thread) {
			WaitForSingleObject(A.core_thread, 5000);
			CloseHandle(A.core_thread);
			A.core_thread = NULL;
		}
		if (!A.core) {
			set_status(TR("Das KI-Modell konnte nicht geladen werden.", "The AI model could not be loaded."));
		} else {
			push_params();
			engine_restart();
			/* After a while without trouble the update counts as good. */
			SetTimer(hwnd, TIMER_HEALTHY, HEALTHY_AFTER_MS, NULL);
		}
		SetTimer(hwnd, TIMER_UPDATE_CHECK, FIRST_UPDATE_CHECK_MS, NULL);
		return 0;
	case WM_APP_UPDATE_CHECKED:
		on_update_checked((struct update_job *)lparam);
		return 0;
	case WM_APP_UPDATE_DOWNLOADED:
		on_update_downloaded((struct download_job *)lparam);
		return 0;
	case WM_APP_QUIT:
		A.quitting = TRUE;
		DestroyWindow(hwnd);
		return 0;
	case WM_APP_TRAY:
		if (LOWORD(lparam) == 0x405) { /* NIN_BALLOONUSERCLICK */
			show_window();
			offer_update();
		} else if (LOWORD(lparam) == WM_LBUTTONDBLCLK || LOWORD(lparam) == WM_LBUTTONUP)
			show_window();
		else if (LOWORD(lparam) == WM_RBUTTONUP || LOWORD(lparam) == WM_CONTEXTMENU)
			tray_menu();
		return 0;
	case WM_APP_SHOW:
		show_window();
		return 0;
	case WM_CLOSE:
		/* The close button only hides the window; the tray menu quits. */
		if (!A.quitting) {
			ShowWindow(hwnd, SW_HIDE);
			return 0;
		}
		break;
	case WM_QUERYENDSESSION:
		return TRUE;
	case WM_ENDSESSION:
		if (wparam) {
			settings_save(&A.cfg);
			engine_stop_now();
		}
		return 0;
	case WM_DESTROY:
		KillTimer(hwnd, TIMER_TICK);
		KillTimer(hwnd, TIMER_SAVE);
		KillTimer(hwnd, TIMER_UPDATE_CHECK);
		KillTimer(hwnd, TIMER_HEALTHY);
		settings_save(&A.cfg);
		tray_remove();
		engine_stop_now();
		PostQuitMessage(0);
		return 0;
	}
	return DefWindowProcW(hwnd, message, wparam, lparam);
}

/* ------------------------------------------------------------------------- */
/* Command line helpers                                                      */
/* ------------------------------------------------------------------------- */

static int cmd_selftest(const WCHAR *report_path)
{
	FILE *report = NULL;
	if (_wfopen_s(&report, report_path, L"w") != 0 || !report)
		return 2;
	int result = en_selftest_run(report, 1);
	fclose(report);
	return result;
}

static int cmd_list_devices(const WCHAR *report_path)
{
	FILE *report = NULL;
	if (_wfopen_s(&report, report_path, L"w, ccs=UTF-8") != 0 || !report)
		return 2;

	HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
	fwprintf(report, L"CoInitializeEx: 0x%08X\n", (unsigned)hr);
	for (int pass = 0; pass < 2; pass++) {
		struct en_device_list list;
		BOOL ok = en_list_devices(pass == 0, &list);
		fwprintf(report, L"%ls: %ls, %d device(s)\n", pass == 0 ? L"Inputs" : L"Outputs", ok ? L"ok" : L"failed",
			 list.count);
		for (int i = 0; i < list.count; i++) {
			UINT channels = en_device_channels(list.dev[i].id, pass == 0);
			fwprintf(report, L"  %ls%ls  [%u ch]  id=%ls\n", list.dev[i].name,
				 list.dev[i].is_default ? L" (default)" : L"", channels, list.dev[i].id);
		}
	}
	fclose(report);
	if (SUCCEEDED(hr))
		CoUninitialize();
	return 0;
}

/* Closes a running EasyNoise and waits until it is gone (installer, update). */
static void quit_running_instance(void)
{
	HWND other = FindWindowW(WINDOW_CLASS, NULL);
	if (!other)
		return;
	PostMessageW(other, WM_APP_QUIT, 0, 0);
	HANDLE mutex = CreateMutexW(NULL, FALSE, MUTEX_NAME);
	if (mutex) {
		DWORD w = WaitForSingleObject(mutex, 15000);
		if (w == WAIT_OBJECT_0 || w == WAIT_ABANDONED)
			ReleaseMutex(mutex);
		CloseHandle(mutex);
	}
}

/* ------------------------------------------------------------------------- */
/* Entry point                                                               */
/* ------------------------------------------------------------------------- */

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE prev, PWSTR command_line, int show)
{
	(void)prev;
	(void)command_line;

	int argc = 0;
	WCHAR **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	BOOL tray_start = FALSE;
	if (argv) {
		for (int i = 1; i < argc; i++) {
			if (wcscmp(argv[i], L"--selftest") == 0 && i + 1 < argc) {
				int r = cmd_selftest(argv[i + 1]);
				LocalFree(argv);
				return r;
			}
			if (wcscmp(argv[i], L"--list-devices") == 0 && i + 1 < argc) {
				int r = cmd_list_devices(argv[i + 1]);
				LocalFree(argv);
				return r;
			}
			if (wcscmp(argv[i], L"--tray") == 0)
				tray_start = TRUE;
			else if (wcscmp(argv[i], L"--updated") == 0)
				A.updated_start = TRUE;
			else if (wcsncmp(argv[i], L"--rolledback=", 13) == 0)
				wcsncpy_s(A.rolled_back_from, 32, argv[i] + 13, _TRUNCATE);
			else if (wcscmp(argv[i], L"--quit") == 0) {
				quit_running_instance();
				LocalFree(argv);
				return 0;
			} else if (wcscmp(argv[i], L"--uninstall") == 0) {
				quit_running_instance();
				autostart_apply(FALSE);
				LocalFree(argv);
				return 0;
			}
		}
		LocalFree(argv);
	}

	/* Only one copy at a time: bring the running one to the front. */
	HANDLE mutex = CreateMutexW(NULL, TRUE, MUTEX_NAME);
	if (mutex && GetLastError() == ERROR_ALREADY_EXISTS && (A.updated_start || A.rolled_back_from[0])) {
		/* Started by the previous version while it is still closing. */
		for (int attempt = 0; attempt < 30; attempt++) {
			CloseHandle(mutex);
			Sleep(500);
			mutex = CreateMutexW(NULL, TRUE, MUTEX_NAME);
			if (!mutex || GetLastError() != ERROR_ALREADY_EXISTS)
				break;
		}
	}
	if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
		HWND other = FindWindowW(WINDOW_CLASS, NULL);
		if (other)
			PostMessageW(other, WM_APP_SHOW, 0, 0);
		CloseHandle(mutex);
		return 0;
	}

	en_log_open();
	en_log(L"---- EasyNoise " EN_VERSION_WSTRING L" starting ----");

	/* A new version that keeps failing is replaced by the previous one. */
	if (en_update_check_pending()) {
		if (mutex)
			CloseHandle(mutex);
		return 0;
	}

	g_german = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_GERMAN;

	HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

	INITCOMMONCONTROLSEX icc = {sizeof(icc), ICC_BAR_CLASSES | ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
	InitCommonControlsEx(&icc);

	A.instance = instance;
	A.taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
	HDC screen = GetDC(NULL);
	A.dpi = screen ? GetDeviceCaps(screen, LOGPIXELSX) : 96;
	if (screen)
		ReleaseDC(NULL, screen);
	if (A.dpi < 96)
		A.dpi = 96;

	settings_load(&A.cfg);
	A.start_hidden = tray_start;

	A.icon_big = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON),
				       GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR);
	A.icon_small = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
					 GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);

	WNDCLASSEXW wc;
	memset(&wc, 0, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.lpfnWndProc = window_proc;
	wc.hInstance = instance;
	wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
	wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
	wc.lpszClassName = WINDOW_CLASS;
	wc.hIcon = A.icon_big;
	wc.hIconSm = A.icon_small;
	if (!RegisterClassExW(&wc)) {
		MessageBoxW(NULL, L"RegisterClassEx failed", APP_NAME, MB_ICONERROR);
		return 1;
	}

	const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
	RECT rect = {0, 0, S(480), S(650)};
	AdjustWindowRect(&rect, style, FALSE);
	const int win_w = rect.right - rect.left;
	const int win_h = rect.bottom - rect.top;
	const int x = (GetSystemMetrics(SM_CXSCREEN) - win_w) / 2;
	const int y = (GetSystemMetrics(SM_CYSCREEN) - win_h) / 2;

	HWND hwnd = CreateWindowExW(0, WINDOW_CLASS, TR("EasyNoise - KI-Rauschunterdrückung", "EasyNoise - AI noise suppression"),
				    style, x > 0 ? x : CW_USEDEFAULT, y > 0 ? y : CW_USEDEFAULT, win_w, win_h, NULL, NULL,
				    instance, NULL);
	if (!hwnd) {
		MessageBoxW(NULL, L"CreateWindow failed", APP_NAME, MB_ICONERROR);
		return 1;
	}

	create_controls();
	refresh_devices();
	load_controls();
	set_status(TR("Lade KI-Modell ...", "Loading AI model ..."));
	tray_update(NIM_ADD);
	SetTimer(hwnd, TIMER_TICK, TICK_MS, NULL);

	if (!A.start_hidden) {
		ShowWindow(hwnd, show);
		UpdateWindow(hwnd);
	}

	if (A.updated_start) {
		WCHAR text[120];
		swprintf_s(text, 120, TR("Auf Version %ls aktualisiert.", "Updated to version %ls."), EN_VERSION_WSTRING);
		tray_balloon(L"EasyNoise", text);
	} else if (A.rolled_back_from[0]) {
		WCHAR text[200];
		swprintf_s(text, 200, TR("Version %ls lief nicht stabil. Zurück auf %ls, die neue Version wird übersprungen.",
					 "Version %ls was not stable. Back on %ls, the new version is skipped."),
			   A.rolled_back_from, EN_VERSION_WSTRING);
		tray_balloon(L"EasyNoise", text);
	}

	/* Loading the model takes a moment; the window stays usable meanwhile. */
	A.core_thread = CreateThread(NULL, 0, core_thread_proc, NULL, 0, NULL);

	MSG msg;
	while (GetMessageW(&msg, NULL, 0, 0) > 0) {
		if (!IsDialogMessageW(hwnd, &msg)) {
			TranslateMessage(&msg);
			DispatchMessageW(&msg);
		}
	}

	if (A.core_thread) {
		WaitForSingleObject(A.core_thread, 10000);
		CloseHandle(A.core_thread);
	}
	engine_stop_now();
	en_core_free(A.core);
	if (A.font)
		DeleteObject(A.font);
	if (SUCCEEDED(com))
		CoUninitialize();
	if (mutex)
		CloseHandle(mutex);
	return (int)msg.wParam;
}
