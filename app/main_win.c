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
#include <taskschd.h>
#include <shellapi.h>

#include <stddef.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_win.h"
#include "deck_install.h"
#include "deck_files.h"
#include <dwmapi.h>
#include <wincodec.h>
#include <uxtheme.h>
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
/* Remote control (Stream Deck plugin): wparam = REMOTE_* command, the
 * answer is a combination of STATE_* bits. Part of the plugin protocol:
 * keep the numbers. */
#define WM_APP_REMOTE (WM_APP + 7)
#define WM_APP_RENDERED (WM_APP + 8)
#define WM_APP_BG_DONE (WM_APP + 9)
#define WM_APP_PROGRESS (WM_APP + 10) /* wparam = percent of the update download */

#define TIMER_TICK 1
#define TIMER_SAVE 2
#define TIMER_UPDATE_CHECK 3
#define TIMER_HEALTHY 4
#define TIMER_PTT 5
#define PTT_POLL_MS 15
#define HOTKEY_ID 1
#define TEST_SECONDS 5
#define TICK_MS 50
#define SAVE_DELAY_MS 600
#define RETRY_MS 3000
#define PTT_REMOTE_TIMEOUT_MS 2000 /* the plugin reports about four times a second */
#define FIRST_UPDATE_CHECK_MS 10000
#define UPDATE_CHECK_INTERVAL_MS (12u * 60u * 60u * 1000u)
#define HEALTHY_AFTER_MS 20000

#define TRAY_ID 1

static void start_update_check(BOOL manual);
enum { JOB_STARTUP, JOB_AUTOSTART, JOB_DECK };
static void start_bg_job(int kind, BOOL autostart, BOOL deck);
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
	ID_GATE,
	ID_GATE_DB,
	ID_COMP,
	ID_COMP_STRENGTH,
	ID_COMP_MAKEUP,
	ID_LIMITER,
	ID_AGC,
	ID_AGC_TARGET,
	ID_MUTE,
	ID_HOTKEY_MODE,
	ID_HOTKEY,
	ID_PRESET_COMBO,
	ID_PRESET_SAVE,
	ID_PRESET_DELETE,
	ID_TEST_RECORD,
	ID_TEST_ORIGINAL,
	ID_TEST_FILTERED,
	ID_TEST_STOP,
	ID_AUTO_UPDATE,
	ID_DECK_AUTO,
	ID_VFX_ENABLED,
	ID_VFX_PITCH,
	ID_VFX_EFFECT,
	ID_THEME,
	ID_MONITOR,
	ID_MONITOR_COMBO,
	ID_LOW_LATENCY,
	ID_UPDATE_BUTTON,
	ID_VERSION,
	ID_STATUS,
	ID_EQ_GROUP,
	ID_TRAY_OPEN = 200,
	ID_TRAY_TOGGLE,
	ID_TRAY_EXIT,
	ID_TRAY_MUTE,
	ID_TRAY_EQ,
	ID_TRAY_COMP,
	ID_TRAY_VFX,
	ID_TRAY_MONITOR,
	ID_TRAY_VOICE = 400, /* + voice index; ID_TRAY_VOICE - 1 = off */
	ID_TRAY_PRESET = 300, /* + preset index */
};

enum { REMOTE_QUERY, REMOTE_TOGGLE_MUTE, REMOTE_PTT_DOWN, REMOTE_PTT_UP, REMOTE_TOGGLE_FILTER, REMOTE_NEXT_PRESET, REMOTE_TOGGLE_VOICEFX };
/* Censor tone while its key is held. */
#define REMOTE_BLEEP_DOWN 9
#define REMOTE_BLEEP_UP 10
#define STATE_BLEEP 64
#define STATE_ALIVE 1
#define STATE_MUTED 2 /* nothing goes out right now */
#define STATE_FILTER 4
#define STATE_PTT_MODE 8
#define STATE_TALKING 16 /* push-to-talk held */
#define STATE_VOICEFX 32 /* voice changer on */
/* REMOTE_VOICE_FIRST + i: switch to voice i (again: voice changer off).
 * The answer carries the active voice + 1 in bits 8..15 (0: none). */
#define REMOTE_VOICE_FIRST 16
#define STATE_VOICE_SHIFT 8
/* pitch up / down by a semitone (switches the voice changer on); the answer
 * carries the pitch + 64 in bits 16..23. */
#define REMOTE_PITCH_UP 7
#define REMOTE_PITCH_DOWN 8
#define STATE_PITCH_SHIFT 16

/* Ready-made voices (Stream Deck keys, tray menu). Part of the plugin
 * protocol: only append. */
static const struct voice {
	const WCHAR *de, *en;
	int pitch;
	int effect;
} g_voices[] = {
	{L"Monster", L"Monster", -8, EN_VFX_NONE},
	{L"Tief", L"Deep", -4, EN_VFX_NONE},
	{L"Hoch", L"High", 7, EN_VFX_NONE},
	{L"Roboter", L"Robot", 0, EN_VFX_ROBOT},
	{L"Funk", L"Radio", 0, EN_VFX_RADIO},
	{L"Halle", L"Hall", 0, EN_VFX_HALL},
	{L"Echo", L"Echo", 0, EN_VFX_ECHO},
	{L"Vocoder", L"Vocoder", 0, EN_VFX_VOCODER},
	{L"Chor", L"Choir", 0, EN_VFX_CHOIR},
	{L"Geist", L"Ghost", -2, EN_VFX_GHOST},
};
#define VOICE_COUNT ((int)(sizeof(g_voices) / sizeof(g_voices[0])))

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

/* Everything that shapes the sound; a preset stores exactly this. */
struct sound {
	int enabled;
	int atten;
	int post_filter;
	int eq_enabled;
	int eq_low_cut;
	int bass, low_mid, presence, treble;
	int gate;
	int gate_db;       /* -80..-10 */
	int comp;
	int comp_strength; /* 1..10 */
	int comp_makeup;   /* 0..18 dB */
	int limiter;
	int agc;           /* automatic level instead of the compressor */
	int agc_target;    /* -30..-10 dBFS */
};

#define GATE_MIN -80
#define GATE_MAX -10
#define COMP_MIN 1
#define COMP_MAX 10
#define MAKEUP_MAX 18
#define AGC_MIN -30
#define AGC_MAX -10

enum { HOTKEY_OFF, HOTKEY_TOGGLE, HOTKEY_PTT };

struct settings {
	WCHAR input_id[EN_DEV_ID_LEN];
	WCHAR output_id[EN_DEV_ID_LEN];
	int input_channel;
	struct sound snd;
	WCHAR preset[64];
	int hotkey_mode;
	int hotkey; /* HOTKEY control value: low byte key, high byte HOTKEYF_* */
	BOOL autostart;
	BOOL auto_update;
	BOOL deck_auto; /* install / update the Stream Deck plugin by itself */
	int vfx_enabled;
	int vfx_pitch;  /* semitones */
	int vfx_effect; /* enum en_vfx_effect */
	int theme;      /* 0 = like Windows, 1 = dark, 2 = light */
	BOOL monitor;   /* listen to yourself */
	WCHAR monitor_id[EN_DEV_ID_LEN]; /* "" = Windows' default playback device */
	BOOL low_latency;
};

static void sound_defaults(struct sound *s)
{
	memset(s, 0, sizeof(*s));
	s->enabled = TRUE;
	s->atten = ATTEN_MAX;
	s->post_filter = TRUE;
	s->eq_enabled = FALSE;
	s->eq_low_cut = TRUE;
	s->bass = 3;
	s->low_mid = -2;
	s->presence = 2;
	s->treble = 1;
	s->gate = FALSE;
	s->gate_db = -50;
	s->comp = FALSE;
	s->comp_strength = 5;
	s->comp_makeup = 6;
	s->limiter = TRUE;
	s->agc = FALSE;
	s->agc_target = -18;
}

static void settings_defaults(struct settings *s)
{
	memset(s, 0, sizeof(*s));
	s->input_channel = EN_CHANNEL_AUTO;
	sound_defaults(&s->snd);
	s->hotkey_mode = HOTKEY_OFF;
	s->hotkey = 0;
	s->autostart = FALSE;
	s->auto_update = TRUE;
	s->deck_auto = TRUE;
	s->vfx_enabled = FALSE;
	s->vfx_pitch = -4;
	s->vfx_effect = EN_VFX_NONE;
	s->theme = 0;
}

static int clamp_int(int v, int lo, int hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static void settings_path(WCHAR *path, size_t chars)
{
	swprintf_s(path, chars, L"%ls\\settings.ini", en_data_dir());
}

/* Where each sound value lives in the INI: section and key of the main
 * settings, and the key inside a preset section. Values are stored with an
 * offset of 100 so the INI reader (only non-negative numbers) reads them
 * back. */
static const struct sound_field {
	const WCHAR *section, *key, *preset_key;
	size_t offset;
	int lo, hi;
} sound_fields[] = {
	{L"filter", L"enabled", L"filter", offsetof(struct sound, enabled), 0, 1},
	{L"filter", L"strength", L"strength", offsetof(struct sound, atten), ATTEN_MIN, ATTEN_MAX},
	{L"filter", L"post_filter", L"post_filter", offsetof(struct sound, post_filter), 0, 1},
	{L"eq", L"enabled", L"eq", offsetof(struct sound, eq_enabled), 0, 1},
	{L"eq", L"low_cut", L"low_cut", offsetof(struct sound, eq_low_cut), 0, 1},
	{L"eq", L"bass", L"bass", offsetof(struct sound, bass), -EQ_RANGE, EQ_RANGE},
	{L"eq", L"low_mid", L"low_mid", offsetof(struct sound, low_mid), -EQ_RANGE, EQ_RANGE},
	{L"eq", L"presence", L"presence", offsetof(struct sound, presence), -EQ_RANGE, EQ_RANGE},
	{L"eq", L"treble", L"treble", offsetof(struct sound, treble), -EQ_RANGE, EQ_RANGE},
	{L"dynamics", L"gate", L"gate", offsetof(struct sound, gate), 0, 1},
	{L"dynamics", L"gate_db", L"gate_db", offsetof(struct sound, gate_db), GATE_MIN, GATE_MAX},
	{L"dynamics", L"comp", L"comp", offsetof(struct sound, comp), 0, 1},
	{L"dynamics", L"comp_strength", L"comp_strength", offsetof(struct sound, comp_strength), COMP_MIN, COMP_MAX},
	{L"dynamics", L"comp_makeup", L"comp_makeup", offsetof(struct sound, comp_makeup), 0, MAKEUP_MAX},
	{L"dynamics", L"limiter", L"limiter", offsetof(struct sound, limiter), 0, 1},
	{L"dynamics", L"agc", L"agc", offsetof(struct sound, agc), 0, 1},
	{L"dynamics", L"agc_target", L"agc_target", offsetof(struct sound, agc_target), AGC_MIN, AGC_MAX},
};

/* Older versions stored on/off values and the filter strength without the
 * offset; a value that only makes sense without it is read that way. */
static int ini_read_value(const WCHAR *section, const WCHAR *key, int def, int lo, int hi, const WCHAR *path)
{
	int raw = (int)GetPrivateProfileIntW(section, key, def + 100, path);
	if (raw - 100 >= lo && raw - 100 <= hi)
		return raw - 100;
	if (raw >= lo && raw <= hi)
		return raw;
	return def;
}

static void ini_write_int(const WCHAR *section, const WCHAR *key, int value, const WCHAR *path)
{
	WCHAR text[32];
	swprintf_s(text, 32, L"%d", value);
	WritePrivateProfileStringW(section, key, text, path);
}

/* preset == NULL: the main settings. */
static void sound_load(struct sound *s, const WCHAR *preset_section, const WCHAR *path)
{
	for (size_t i = 0; i < ARRAYSIZE(sound_fields); i++) {
		const struct sound_field *f = &sound_fields[i];
		int *v = (int *)((char *)s + f->offset);
		*v = ini_read_value(preset_section ? preset_section : f->section, preset_section ? f->preset_key : f->key,
				    *v, f->lo, f->hi, path);
	}
}

static void sound_save(const struct sound *s, const WCHAR *preset_section, const WCHAR *path)
{
	for (size_t i = 0; i < ARRAYSIZE(sound_fields); i++) {
		const struct sound_field *f = &sound_fields[i];
		const int *v = (const int *)((const char *)s + f->offset);
		ini_write_int(preset_section ? preset_section : f->section, preset_section ? f->preset_key : f->key,
			      *v + 100, path);
	}
}

static void settings_load(struct settings *s)
{
	WCHAR path[MAX_PATH];
	settings_path(path, MAX_PATH);
	settings_defaults(s);

	GetPrivateProfileStringW(L"audio", L"input", L"", s->input_id, EN_DEV_ID_LEN, path);
	GetPrivateProfileStringW(L"audio", L"output", L"", s->output_id, EN_DEV_ID_LEN, path);
	s->input_channel = clamp_int((int)GetPrivateProfileIntW(L"audio", L"channel", s->input_channel, path), 0, 40);
	sound_load(&s->snd, NULL, path);
	GetPrivateProfileStringW(L"app", L"preset", L"", s->preset, 64, path);
	s->hotkey_mode = clamp_int((int)GetPrivateProfileIntW(L"hotkey", L"mode", s->hotkey_mode, path), HOTKEY_OFF, HOTKEY_PTT);
	s->hotkey = clamp_int((int)GetPrivateProfileIntW(L"hotkey", L"key", s->hotkey, path), 0, 0xFFFF);
	s->autostart = GetPrivateProfileIntW(L"app", L"autostart", s->autostart, path) != 0;
	s->auto_update = GetPrivateProfileIntW(L"app", L"auto_update", s->auto_update, path) != 0;
	s->deck_auto = GetPrivateProfileIntW(L"app", L"streamdeck_auto", s->deck_auto, path) != 0;
	s->vfx_enabled = ini_read_value(L"voicefx", L"enabled", s->vfx_enabled, 0, 1, path);
	s->vfx_pitch = ini_read_value(L"voicefx", L"pitch", s->vfx_pitch, -EN_VFX_PITCH_RANGE, EN_VFX_PITCH_RANGE, path);
	s->vfx_effect = ini_read_value(L"voicefx", L"effect", s->vfx_effect, 0, EN_VFX_EFFECT_COUNT - 1, path);
	s->theme = clamp_int((int)GetPrivateProfileIntW(L"app", L"theme", s->theme, path), 0, 2);
	s->monitor = GetPrivateProfileIntW(L"monitor", L"enabled", 0, path) != 0;
	GetPrivateProfileStringW(L"monitor", L"device", L"", s->monitor_id, EN_DEV_ID_LEN, path);
	s->low_latency = GetPrivateProfileIntW(L"audio", L"low_latency", 0, path) != 0;
}

static void settings_save(const struct settings *s)
{
	WCHAR path[MAX_PATH];
	settings_path(path, MAX_PATH);

	WritePrivateProfileStringW(L"audio", L"input", s->input_id, path);
	WritePrivateProfileStringW(L"audio", L"output", s->output_id, path);
	ini_write_int(L"audio", L"channel", s->input_channel, path);
	sound_save(&s->snd, NULL, path);
	WritePrivateProfileStringW(L"app", L"preset", s->preset, path);
	ini_write_int(L"hotkey", L"mode", s->hotkey_mode, path);
	ini_write_int(L"hotkey", L"key", s->hotkey, path);
	ini_write_int(L"app", L"autostart", s->autostart, path);
	ini_write_int(L"app", L"auto_update", s->auto_update, path);
	ini_write_int(L"app", L"streamdeck_auto", s->deck_auto, path);
	ini_write_int(L"voicefx", L"enabled", s->vfx_enabled + 100, path);
	ini_write_int(L"voicefx", L"pitch", s->vfx_pitch + 100, path);
	ini_write_int(L"voicefx", L"effect", s->vfx_effect + 100, path);
	ini_write_int(L"app", L"theme", s->theme, path);
	ini_write_int(L"monitor", L"enabled", s->monitor, path);
	WritePrivateProfileStringW(L"monitor", L"device", s->monitor_id, path);
	ini_write_int(L"audio", L"low_latency", s->low_latency, path);
}

/* ------------------------------------------------------------------------- */
/* Autostart                                                                 */
/* ------------------------------------------------------------------------- */

/* A task in the Windows task scheduler starts EasyNoise right at sign-in;
 * entries in the "Run" key are started noticeably later by Windows. Normal
 * rights, no administrator needed. The Run key stays as fallback. */
#define TASK_NAME L"EasyNoise Autostart"

/* The task is set up through the Task Scheduler's own COM interface (no
 * schtasks.exe in between). The GUIDs are written out here so no extra
 * library is needed. */
static const CLSID en_clsid_task_scheduler = {0x0f87369f, 0xa4e5, 0x4cfc, {0xbd, 0x3e, 0x73, 0xe6, 0x15, 0x45, 0x72, 0xdd}};
static const IID en_iid_task_service = {0x2faba4c7, 0x4da9, 0x4013, {0x96, 0x97, 0x20, 0xcc, 0x3f, 0xd4, 0x0f, 0x85}};

enum task_op { TASK_OP_QUERY, TASK_OP_CREATE, TASK_OP_DELETE };

/* Does one thing with the autostart task; S_OK if it worked (for QUERY: the
 * task exists). Any thread; sets COM up for itself. */
static HRESULT autostart_task_op(enum task_op op, const WCHAR *xml)
{
	const HRESULT init = CoInitializeEx(NULL, COINIT_MULTITHREADED);
	ITaskService *svc = NULL;
	ITaskFolder *root = NULL;
	BSTR root_path = SysAllocString(L"\\");
	BSTR name = SysAllocString(TASK_NAME);
	VARIANT none;
	VariantInit(&none);

	HRESULT hr = CoCreateInstance(&en_clsid_task_scheduler, NULL, CLSCTX_INPROC_SERVER, &en_iid_task_service, (void **)&svc);
	if (SUCCEEDED(hr))
		hr = ITaskService_Connect(svc, none, none, none, none);
	if (SUCCEEDED(hr))
		hr = ITaskService_GetFolder(svc, root_path, &root);
	if (SUCCEEDED(hr)) {
		switch (op) {
		case TASK_OP_QUERY: {
			IRegisteredTask *task = NULL;
			hr = ITaskFolder_GetTask(root, name, &task);
			if (task)
				IRegisteredTask_Release(task);
			break;
		}
		case TASK_OP_CREATE: {
			BSTR text = SysAllocString(xml);
			IRegisteredTask *task = NULL;
			hr = text ? ITaskFolder_RegisterTask(root, name, text, TASK_CREATE_OR_UPDATE, none, none,
							     TASK_LOGON_INTERACTIVE_TOKEN, none, &task)
				  : E_OUTOFMEMORY;
			if (task)
				IRegisteredTask_Release(task);
			SysFreeString(text);
			break;
		}
		case TASK_OP_DELETE:
			hr = ITaskFolder_DeleteTask(root, name, 0);
			break;
		}
	}
	if (root)
		ITaskFolder_Release(root);
	if (svc)
		ITaskService_Release(svc);
	SysFreeString(name);
	SysFreeString(root_path);
	if (SUCCEEDED(init))
		CoUninitialize();
	return hr;
}

static void xml_escape(const WCHAR *in, WCHAR *out, size_t chars)
{
	size_t n = 0;
	out[0] = 0;
	for (; *in; in++) {
		const WCHAR *piece = NULL;
		WCHAR one[2] = {*in, 0};
		switch (*in) {
		case L'&':
			piece = L"&amp;";
			break;
		case L'<':
			piece = L"&lt;";
			break;
		case L'>':
			piece = L"&gt;";
			break;
		case L'"':
			piece = L"&quot;";
			break;
		default:
			piece = one;
			break;
		}
		size_t l = wcslen(piece);
		if (n + l + 1 >= chars)
			break;
		wcscpy_s(out + n, chars - n, piece);
		n += l;
	}
}

static BOOL autostart_task_create(void)
{
	WCHAR exe[MAX_PATH], user_domain[128] = L"", user_name[128] = L"";
	DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
	if (n == 0 || n >= MAX_PATH)
		return FALSE;
	GetEnvironmentVariableW(L"USERDOMAIN", user_domain, 128);
	if (!GetEnvironmentVariableW(L"USERNAME", user_name, 128))
		return FALSE;
	WCHAR user[260], user_xml[600], exe_xml[MAX_PATH * 6];
	if (user_domain[0])
		swprintf_s(user, 260, L"%ls\\%ls", user_domain, user_name);
	else
		wcscpy_s(user, 260, user_name);
	xml_escape(user, user_xml, 600);
	xml_escape(exe, exe_xml, MAX_PATH * 6);

	WCHAR *xml = malloc(8192 * sizeof(WCHAR));
	if (!xml)
		return FALSE;
	swprintf_s(xml, 8192,
		   L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
		   L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n"
		   L"  <RegistrationInfo><Description>Starts EasyNoise when you sign in.</Description></RegistrationInfo>\r\n"
		   L"  <Triggers><LogonTrigger><Enabled>true</Enabled><UserId>%ls</UserId></LogonTrigger></Triggers>\r\n"
		   L"  <Principals><Principal id=\"Author\"><UserId>%ls</UserId><LogonType>InteractiveToken</LogonType>"
		   L"<RunLevel>LeastPrivilege</RunLevel></Principal></Principals>\r\n"
		   L"  <Settings><MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>"
		   L"<DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>"
		   L"<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries><AllowHardTerminate>true</AllowHardTerminate>"
		   L"<StartWhenAvailable>false</StartWhenAvailable><ExecutionTimeLimit>PT0S</ExecutionTimeLimit>"
		   L"<Priority>4</Priority><Enabled>true</Enabled></Settings>\r\n"
		   L"  <Actions Context=\"Author\"><Exec><Command>%ls</Command><Arguments>--tray</Arguments></Exec></Actions>\r\n"
		   L"</Task>\r\n",
		   user_xml, user_xml, exe_xml);

	const HRESULT hr = autostart_task_op(TASK_OP_CREATE, xml);
	free(xml);
	if (FAILED(hr))
		en_log(L"autostart task could not be created (0x%08lx)", (unsigned long)hr);
	return SUCCEEDED(hr);
}

static void run_key_set(BOOL on)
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

static BOOL run_key_exists(void)
{
	return RegGetValueW(HKEY_CURRENT_USER, RUN_KEY, APP_NAME, RRF_RT_REG_SZ, NULL, NULL, NULL) == ERROR_SUCCESS;
}

static BOOL autostart_task_exists(void)
{
	return autostart_task_op(TASK_OP_QUERY, NULL) == S_OK;
}

/* Switches the autostart on (task, or the Run key if the task is not
 * possible) or off (both). Returns TRUE if the fast task is used. Takes a
 * moment: call it off the window thread. */
static BOOL autostart_apply(BOOL on)
{
	if (on) {
		if (autostart_task_create()) {
			run_key_set(FALSE);
			en_log(L"autostart: scheduled task");
			return TRUE;
		}
		run_key_set(TRUE);
		en_log(L"autostart: Run key (fallback)");
		return FALSE;
	}
	if (autostart_task_exists())
		autostart_task_op(TASK_OP_DELETE, NULL);
	run_key_set(FALSE);
	en_log(L"autostart: off");
	return FALSE;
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
	en_monitor_t *monitor;
	BOOL monitor_failed;
	ULONGLONG monitor_failed_at;
	BOOL monitor_complained; /* the failure has been shown */
	HWND monitor_check, monitor_combo, latency_label, low_latency_check;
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
	HWND gate_check, gate_slider, gate_value;
	HWND comp_check, comp_slider, comp_value, makeup_slider, makeup_value;
	HWND limiter_check;
	HWND agc_check, agc_slider, agc_value;
	HWND vfx_check, vfx_slider, vfx_value, vfx_combo;
	HWND theme_combo;
	HWND mute_button, hotkey_mode_combo, hotkey_ctrl, hotkey_label;
	HWND preset_combo, preset_delete;
	HWND test_record, test_original, test_filtered, test_stop, test_label;
	HICON icon_muted;

	BOOL muted;           /* switched off by the user (button, hotkey, Stream Deck) */
	BOOL ptt_key;         /* push-to-talk hotkey held */
	BOOL ptt_remote;      /* push-to-talk key on the Stream Deck held */
	BOOL bleep;           /* censor key on the Stream Deck held */
	BOOL ptt_restore_mute;
	ULONGLONG remote_seen_at; /* last sign of life of the Stream Deck plugin */
	BOOL hotkey_failed;
	BOOL sent_muted;      /* last mute state given to the core */

	float *test_samples;  /* recorded microphone, TEST_SECONDS long */
	size_t test_frames;
	BOOL test_recording;
	BOOL test_rendering;
	HWND auto_update_check, version_label, update_button, deck_check, progress;

	struct en_release available; /* newer release found by the last check */
	BOOL has_available;
	BOOL update_busy;
	BOOL updated_start;
	int start_page;  /* --page=N (screenshots) */
	BOOL start_mini; /* --mini (screenshots) */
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
	p.enabled = A.cfg.snd.enabled;
	p.atten_db = (float)A.cfg.snd.atten;
	p.post_filter = A.cfg.snd.post_filter ? 0.02f : 0.0f;
	p.eq.enabled = A.cfg.snd.eq_enabled;
	p.eq.low_cut = A.cfg.snd.eq_low_cut;
	p.eq.bass_db = A.cfg.snd.bass;
	p.eq.low_mid_db = A.cfg.snd.low_mid;
	p.eq.presence_db = A.cfg.snd.presence;
	p.eq.treble_db = A.cfg.snd.treble;
	p.dyn.gate = A.cfg.snd.gate;
	p.dyn.gate_threshold_db = (float)A.cfg.snd.gate_db;
	p.dyn.comp = A.cfg.snd.comp;
	/* One "strength" knob: lower threshold and higher ratio together. */
	p.dyn.comp_threshold_db = -12.0f - 2.4f * (float)A.cfg.snd.comp_strength;
	p.dyn.comp_ratio = 1.5f + 0.45f * (float)A.cfg.snd.comp_strength;
	p.dyn.comp_makeup_db = (float)A.cfg.snd.comp_makeup;
	p.dyn.limiter = A.cfg.snd.limiter;
	/* Either the compressor or the automatic level, never both. */
	p.dyn.agc = A.cfg.snd.agc;
	p.dyn.agc_target_db = (float)A.cfg.snd.agc_target;
	if (p.dyn.agc)
		p.dyn.comp = false;
	p.vfx.enabled = A.cfg.vfx_enabled != 0;
	p.vfx.pitch = A.cfg.vfx_pitch;
	p.vfx.effect = A.cfg.vfx_effect;
	p.muted = A.sent_muted;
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
	en_core_set_low_latency(A.core, A.cfg.low_latency);
	A.engine = en_engine_start(A.core, A.cfg.input_id, A.cfg.output_id, A.cfg.input_channel);
	if (A.engine)
		en_engine_set_low_latency(A.engine, A.cfg.low_latency);
	if (!A.engine) {
		set_status(TR("Audio konnte nicht gestartet werden.", "Could not start audio."));
		A.engine_failed_at = GetTickCount64();
		A.last_state = EN_ENGINE_FAILED;
		return;
	}
	set_status(TR("Starte ...", "Starting ..."));
}

/* Starts or stops listening to yourself as the settings say. */
static void monitor_apply(void)
{
	if (A.monitor) {
		en_monitor_stop(A.monitor);
		A.monitor = NULL;
	}
	A.monitor_failed = FALSE;
	if (A.cfg.monitor && A.core) {
		A.monitor = en_monitor_start(A.core, A.cfg.monitor_id);
		if (!A.monitor_complained)
			en_log(L"monitor on (%ls)", A.cfg.monitor_id[0] ? A.cfg.monitor_id : L"default device");
		if (!A.monitor) {
			A.monitor_failed = TRUE;
			A.monitor_failed_at = GetTickCount64();
		}
	}
}

/* ------------------------------------------------------------------------- */
/* Controls                                                                  */
/* ------------------------------------------------------------------------- */

/* ------------------------------------------------------------------------- */
/* Look: colours, fonts, pages                                               */
/* ------------------------------------------------------------------------- */

static struct {
	BOOL dark;
} T;

/* Pages of the main window (0: always visible). */
enum { PAGE_ALL, PAGE_OVERVIEW, PAGE_SOUND, PAGE_VOICE, PAGE_MUTE, PAGE_PRESETS, PAGE_SETTINGS, PAGE_COUNT };

/* What a custom-drawn button is (window property "EN.kind"). */
enum { KIND_NONE, KIND_NAV, KIND_TILE, KIND_VOICE, KIND_CHIP, KIND_BIGMUTE };

struct palette {
	COLORREF bg, side, card, ctl, ctl_hot, ctl_down, border, frame, text, dim;
	COLORREF accent, accent_soft, accent_text, voice, voice_soft, voice_text, mute, mute_soft, mute_text, meter;
};

static const struct palette PAL_DARK = {
	RGB(23, 24, 27), RGB(27, 28, 32), RGB(32, 34, 38), RGB(42, 45, 50), RGB(51, 54, 60), RGB(61, 64, 70),
	RGB(58, 61, 68), RGB(44, 47, 52), RGB(236, 236, 238), RGB(154, 158, 166),
	RGB(59, 130, 246), RGB(29, 43, 68), RGB(219, 234, 254), RGB(139, 92, 246), RGB(59, 42, 99), RGB(237, 233, 254),
	RGB(239, 68, 68), RGB(42, 27, 29), RGB(254, 202, 202), RGB(52, 211, 153)};

static const struct palette PAL_LIGHT = {
	RGB(243, 244, 246), RGB(233, 235, 239), RGB(255, 255, 255), RGB(241, 243, 245), RGB(230, 233, 238), RGB(221, 225, 231),
	RGB(207, 212, 219), RGB(224, 227, 232), RGB(29, 31, 35), RGB(96, 102, 112),
	RGB(37, 99, 235), RGB(224, 234, 255), RGB(30, 58, 138), RGB(124, 58, 237), RGB(239, 231, 255), RGB(76, 29, 149),
	RGB(220, 38, 38), RGB(253, 236, 236), RGB(153, 27, 27), RGB(22, 163, 74)};

static struct {
	BOOL dark;
	struct palette p;
	HBRUSH bg, side, card;
	HFONT ui, bold, tiny, h1, icons;  /* "small" is a macro in the Windows headers */
	int page;
	int create_page; /* page of the controls being created */
	HWND parent;     /* parent of the controls being created */
	HWND nav[PAGE_COUNT];
	HWND tiles[4];
	HWND voice_tiles[16];
	HWND mute_big;
	HBITMAP voice_img[16][2]; /* [voice][active] */
	int voice_img_size;
	/* mini window */
	HWND mini, mini_meter, mini_mute, mini_tiles[4], mini_chips[16], mini_preset;
	ULONGLONG mini_hidden_at;
} UI;

struct card {
	int page;
	int x, y, w, h;
	const WCHAR *de, *en;
};

static const struct card g_cards[] = {
	{PAGE_OVERVIEW, 224, 64, 752, 180, L"Signalweg", L"Signal path"},
	{PAGE_OVERVIEW, 500, 372, 476, 84, L"Vorher / Nachher", L"Before / after"},
	{PAGE_SOUND, 224, 64, 752, 64, NULL, NULL},
	{PAGE_SOUND, 224, 144, 420, 370, L"Stimm-Equalizer", L"Voice equalizer"},
	{PAGE_SOUND, 660, 144, 316, 370, L"Dynamik", L"Dynamics"},
	{PAGE_SOUND, 224, 528, 752, 84, NULL, NULL},
	{PAGE_VOICE, 224, 340, 752, 140, L"Feinabstimmung", L"Fine tuning"},
	{PAGE_MUTE, 224, 64, 752, 210, L"Stummschalten", L"Mute"},
	{PAGE_PRESETS, 224, 64, 752, 130, L"Presets", L"Presets"},
	{PAGE_OVERVIEW, 224, 472, 752, 112, L"Mithören", L"Listen to yourself"},
	{PAGE_SETTINGS, 224, 64, 752, 312, L"Allgemein", L"General"},
	{PAGE_SETTINGS, 224, 392, 752, 92, L"Version", L"Version"},
};

static const struct {
	const WCHAR *de, *en;
	WCHAR glyph; /* Segoe MDL2 Assets / Fluent Icons */
} g_pages[PAGE_COUNT] = {
	{L"", L"", 0},
	{L"Übersicht", L"Overview", 0xE80F},
	{L"Klang", L"Sound", 0xE9E9},
	{L"Stimme", L"Voice", 0xE720},
	{L"Stumm & Hotkeys", L"Mute & hotkeys", 0xE765},
	{L"Presets", L"Presets", 0xE728},
	{L"Einstellungen", L"Settings", 0xE713},
};

static HWND make_control(const WCHAR *cls, const WCHAR *text, DWORD style, int x, int y, int w, int h, int id)
{
	HWND parent = UI.parent ? UI.parent : A.hwnd;
	HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), parent,
				 (HMENU)(INT_PTR)id, A.instance, NULL);
	if (c) {
		SetPropW(c, L"EN.page", (HANDLE)(INT_PTR)UI.create_page);
		SendMessageW(c, WM_SETFONT, (WPARAM)UI.ui, FALSE);
	}
	return c;
}

static void set_kind(HWND c, int kind, int index)
{
	SetPropW(c, L"EN.kind", (HANDLE)(INT_PTR)kind);
	SetPropW(c, L"EN.idx", (HANDLE)(INT_PTR)(index + 1));
}

static int kind_of(HWND c, int *index)
{
	if (index)
		*index = (int)(INT_PTR)GetPropW(c, L"EN.idx") - 1;
	return (int)(INT_PTR)GetPropW(c, L"EN.kind");
}

/* A value label shown grey while its setting is off. (Disabled static
 * controls are drawn embossed, which looks wrong on a dark background.) */
static void set_dim(HWND label, BOOL dim)
{
	if (dim)
		SetPropW(label, L"EN.dim", (HANDLE)1);
	else
		RemovePropW(label, L"EN.dim");
	InvalidateRect(label, NULL, TRUE);
}

static HWND make_label(const WCHAR *text, int x, int y, int w, int h)
{
	return make_control(L"STATIC", text, SS_LEFT | SS_NOPREFIX, x, y, w, h, -1);
}

/* Small grey text, optionally centred. */
static HWND make_note(const WCHAR *text, int x, int y, int w, int h, BOOL center)
{
	HWND c = make_control(L"STATIC", text, (center ? SS_CENTER : SS_LEFT) | SS_NOPREFIX, x, y, w, h, -1);
	SendMessageW(c, WM_SETFONT, (WPARAM)UI.tiny, FALSE);
	SetPropW(c, L"EN.note", (HANDLE)1);
	return c;
}

static HWND make_slider(int x, int y, int w, int id, int lo, int hi)
{
	HWND c = make_control(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, x, y, w, 28, id);
	SendMessageW(c, TBM_SETRANGE, TRUE, MAKELPARAM(lo, hi));
	SendMessageW(c, TBM_SETPAGESIZE, 0, 1);
	SendMessageW(c, TBM_SETLINESIZE, 0, 1);
	return c;
}

/* Upright slider, mixing-desk style: top is the highest value (stored
 * negated, the trackbar has its minimum at the top). */
static HWND make_vslider(int x, int y, int h, int id, int lo, int hi)
{
	HWND c = make_control(TRACKBAR_CLASSW, L"", TBS_VERT | TBS_NOTICKS | TBS_BOTH | WS_TABSTOP, x, y, 32, h, id);
	SendMessageW(c, TBM_SETRANGEMIN, FALSE, -hi);
	SendMessageW(c, TBM_SETRANGEMAX, TRUE, -lo);
	SendMessageW(c, TBM_SETPAGESIZE, 0, 1);
	SendMessageW(c, TBM_SETLINESIZE, 0, 1);
	SetPropW(c, L"EN.vert", (HANDLE)1);
	return c;
}

static void slider_set(HWND c, int value)
{
	SendMessageW(c, TBM_SETPOS, TRUE, GetPropW(c, L"EN.vert") ? -value : value);
}

static int slider_pos(HWND c)
{
	int v = (int)SendMessageW(c, TBM_GETPOS, 0, 0);
	return GetPropW(c, L"EN.vert") ? -v : v;
}

static HWND make_switch(const WCHAR *text, int x, int y, int w, int id)
{
	return make_control(L"BUTTON", text, BS_AUTOCHECKBOX | WS_TABSTOP, x, y, w, 24, id);
}

static HWND make_button(const WCHAR *text, int x, int y, int w, int h, int id)
{
	return make_control(L"BUTTON", text, BS_PUSHBUTTON | WS_TABSTOP, x, y, w, h, id);
}

static BOOL windows_prefers_dark(void)
{
	DWORD light = 1, size = sizeof(light);
	if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
			 L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &light, &size) != ERROR_SUCCESS)
		return FALSE;
	return light == 0;
}

/* Dark context menus (tray). Uses uxtheme's unnamed SetPreferredAppMode
 * (Windows 10 1903 and later); quietly does nothing elsewhere. */
static void dark_menus(BOOL dark)
{
	typedef int(WINAPI * set_mode_fn)(int);
	typedef void(WINAPI * flush_fn)(void);
	HMODULE ux = GetModuleHandleW(L"uxtheme.dll");
	if (!ux)
		ux = LoadLibraryExW(L"uxtheme.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (!ux)
		return;
	OSVERSIONINFOEXW vi;
	memset(&vi, 0, sizeof(vi));
	vi.dwOSVersionInfoSize = sizeof(vi);
	typedef LONG(WINAPI * rtl_fn)(OSVERSIONINFOEXW *);
	rtl_fn rtl = (rtl_fn)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
	if (!rtl || rtl(&vi) != 0 || vi.dwBuildNumber < 18362)
		return;
	set_mode_fn set_mode = (set_mode_fn)(void *)GetProcAddress(ux, MAKEINTRESOURCEA(135));
	flush_fn flush = (flush_fn)(void *)GetProcAddress(ux, MAKEINTRESOURCEA(136));
	if (set_mode)
		set_mode(dark ? 2 /* ForceDark */ : 3 /* ForceLight */);
	if (flush)
		flush();
}

static HFONT make_font(int px, int weight, const WCHAR *face)
{
	return CreateFontW(-S(px), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
			   CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
}

static int CALLBACK font_exists_proc(const LOGFONTW *lf, const TEXTMETRICW *tm, DWORD type, LPARAM found)
{
	(void)lf;
	(void)tm;
	(void)type;
	*(BOOL *)found = TRUE;
	return 0;
}

static BOOL font_exists(const WCHAR *face)
{
	LOGFONTW lf;
	memset(&lf, 0, sizeof(lf));
	lf.lfCharSet = DEFAULT_CHARSET;
	wcsncpy_s(lf.lfFaceName, LF_FACESIZE, face, _TRUNCATE);
	BOOL found = FALSE;
	HDC dc = GetDC(NULL);
	EnumFontFamiliesExW(dc, &lf, font_exists_proc, (LPARAM)&found, 0);
	ReleaseDC(NULL, dc);
	return found;
}

static void ui_fonts(void)
{
	const WCHAR *face = font_exists(L"Segoe UI Variable Text") ? L"Segoe UI Variable Text" : L"Segoe UI";
	const WCHAR *display = font_exists(L"Segoe UI Variable Display") ? L"Segoe UI Variable Display" : L"Segoe UI";
	UI.ui = make_font(13, FW_NORMAL, face);
	UI.bold = make_font(13, FW_SEMIBOLD, face);
	UI.tiny = make_font(11, FW_NORMAL, face);
	UI.h1 = make_font(21, FW_BOLD, display);
	UI.icons = make_font(16, FW_NORMAL, font_exists(L"Segoe Fluent Icons") ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets");
	A.font = UI.ui;
}

static void ui_refresh(void);

static void theme_apply(void)
{
	T.dark = A.cfg.theme == 1 || (A.cfg.theme == 0 && windows_prefers_dark());
	UI.dark = T.dark;
	UI.p = T.dark ? PAL_DARK : PAL_LIGHT;
	if (UI.bg)
		DeleteObject(UI.bg);
	if (UI.side)
		DeleteObject(UI.side);
	if (UI.card)
		DeleteObject(UI.card);
	UI.bg = CreateSolidBrush(UI.p.bg);
	UI.side = CreateSolidBrush(UI.p.side);
	UI.card = CreateSolidBrush(UI.p.card);

	HWND windows[2] = {A.hwnd, UI.mini};
	for (int w = 0; w < 2; w++) {
		if (!windows[w])
			continue;
		/* Title bar: attribute 20 since Windows 10 20H1, 19 before. */
		BOOL on = T.dark;
		if (FAILED(DwmSetWindowAttribute(windows[w], 20, &on, sizeof(on))))
			DwmSetWindowAttribute(windows[w], 19, &on, sizeof(on));
		for (HWND c = GetWindow(windows[w], GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
			WCHAR cls[32];
			GetClassNameW(c, cls, 32);
			if (_wcsicmp(cls, L"ComboBox") == 0) {
				SetWindowTheme(c, T.dark ? L"DarkMode_CFD" : NULL, NULL);
			} else if (_wcsicmp(cls, PROGRESS_CLASSW) == 0) {
				SetWindowTheme(c, L"", L"");
				SendMessageW(c, PBM_SETBKCOLOR, 0, (LPARAM)UI.p.ctl);
				SendMessageW(c, PBM_SETBARCOLOR, 0, (LPARAM)UI.p.meter);
			}
		}
		RedrawWindow(windows[w], NULL, NULL, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_FRAME);
	}
	dark_menus(T.dark);
}

/* Which page area a point of the main window lies in, for its colour. */
static HBRUSH area_brush(HWND parent, const RECT *r, COLORREF *color)
{
	if (parent == UI.mini) {
		*color = UI.p.card;
		return UI.card;
	}
	const int cx = (r->left + r->right) / 2, cy = (r->top + r->bottom) / 2;
	if (cx < S(200)) {
		*color = UI.p.side;
		return UI.side;
	}
	for (size_t i = 0; i < ARRAYSIZE(g_cards); i++) {
		const struct card *k = &g_cards[i];
		if (k->page == UI.page && cx >= S(k->x) && cx < S(k->x + k->w) && cy >= S(k->y) && cy < S(k->y + k->h)) {
			*color = UI.p.card;
			return UI.card;
		}
	}
	*color = UI.p.bg;
	return UI.bg;
}

static HBRUSH control_brush(HWND ctl, COLORREF *color)
{
	RECT r;
	HWND parent = GetParent(ctl);
	GetWindowRect(ctl, &r);
	MapWindowPoints(NULL, parent, (POINT *)&r, 2);
	return area_brush(parent, &r, color);
}

static LRESULT theme_ctlcolor(UINT message, HDC dc, HWND ctl)
{
	if (message == WM_CTLCOLOREDIT || message == WM_CTLCOLORLISTBOX) {
		if (!T.dark)
			return 0;
		SetTextColor(dc, UI.p.text);
		SetBkColor(dc, UI.p.ctl);
		static HBRUSH ctl_brush;
		static COLORREF ctl_color = (COLORREF)-1;
		if (ctl_color != UI.p.ctl) {
			if (ctl_brush)
				DeleteObject(ctl_brush);
			ctl_brush = CreateSolidBrush(UI.p.ctl);
			ctl_color = UI.p.ctl;
		}
		return (LRESULT)ctl_brush;
	}
	COLORREF back;
	HBRUSH brush = control_brush(ctl, &back);
	const BOOL dim = GetPropW(ctl, L"EN.dim") != NULL || GetPropW(ctl, L"EN.note") != NULL;
	SetTextColor(dc, dim ? UI.p.dim : UI.p.text);
	SetBkColor(dc, back);
	return (LRESULT)brush;
}

static void fill_round(HDC dc, const RECT *r, COLORREF fill, COLORREF border, int radius)
{
	HBRUSH b = CreateSolidBrush(fill);
	HPEN p = CreatePen(PS_SOLID, 1, border);
	HBRUSH ob = (HBRUSH)SelectObject(dc, b);
	HPEN op = (HPEN)SelectObject(dc, p);
	RoundRect(dc, r->left, r->top, r->right, r->bottom, radius, radius);
	SelectObject(dc, ob);
	SelectObject(dc, op);
	DeleteObject(b);
	DeleteObject(p);
}

static void draw_text(HDC dc, HFONT font, COLORREF color, const WCHAR *text, RECT r, UINT flags)
{
	HFONT old = (HFONT)SelectObject(dc, font);
	SetBkMode(dc, TRANSPARENT);
	SetTextColor(dc, color);
	DrawTextW(dc, text, -1, &r, flags | DT_NOPREFIX);
	SelectObject(dc, old);
}

/* A pill switch with its knob left (off) or right (on). */
static void draw_switch(HDC dc, int x, int cy, BOOL on, BOOL enabled, COLORREF on_color)
{
	RECT r = {x, cy - S(10), x + S(36), cy + S(10)};
	COLORREF fill = on ? (enabled ? on_color : UI.p.border) : UI.p.ctl_down;
	fill_round(dc, &r, fill, on ? fill : UI.p.border, S(20));
	const int k = S(14);
	RECT knob = {on ? r.right - S(3) - k : r.left + S(3), cy - k / 2, 0, 0};
	knob.right = knob.left + k;
	knob.bottom = knob.top + k;
	HBRUSH b = CreateSolidBrush(on ? RGB(255, 255, 255) : (T.dark ? RGB(170, 174, 182) : RGB(255, 255, 255)));
	HPEN p = CreatePen(PS_SOLID, 1, on ? RGB(255, 255, 255) : UI.p.border);
	HBRUSH ob = (HBRUSH)SelectObject(dc, b);
	HPEN op = (HPEN)SelectObject(dc, p);
	Ellipse(dc, knob.left, knob.top, knob.right, knob.bottom);
	SelectObject(dc, ob);
	SelectObject(dc, op);
	DeleteObject(b);
	DeleteObject(p);
}

static void draw_card(HDC dc, int x, int y, int w, int h, const WCHAR *title)
{
	RECT r = {S(x), S(y), S(x + w), S(y + h)};
	fill_round(dc, &r, UI.p.card, UI.p.frame, S(14));
	if (title) {
		RECT t = {r.left + S(16), r.top + S(10), r.right - S(16), r.top + S(30)};
		draw_text(dc, UI.bold, UI.p.text, title, t, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
	}
}

/* Pictures of the Stream Deck keys (built into the exe), for the voice
 * tiles. Decoded with WIC. */
static const GUID EN_CLSID_WICImagingFactory = {0xcacaf262, 0x9370, 0x4615, {0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a}};
static const GUID EN_IID_IWICImagingFactory = {0xec5ec8a9, 0xc395, 0x4314, {0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70}};
static const GUID EN_GUID_WICPixelFormat32bppPBGRA = {0x6fddc324, 0x4e03, 0x4bfe, {0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x10}};

static HBITMAP png_resource(const WCHAR *name, int size)
{
	int id = 0;
	for (size_t i = 0; i < sizeof(en_deck_files) / sizeof(en_deck_files[0]); i++)
		if (_wcsicmp(en_deck_files[i].name, name) == 0)
			id = en_deck_files[i].id;
	if (!id)
		return NULL;
	HRSRC res = FindResourceW(NULL, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10));
	HGLOBAL g = res ? LoadResource(NULL, res) : NULL;
	BYTE *data = g ? (BYTE *)LockResource(g) : NULL;
	DWORD len = res ? SizeofResource(NULL, res) : 0;
	if (!data || !len)
		return NULL;

	HBITMAP result = NULL;
	IWICImagingFactory *f = NULL;
	IWICStream *st = NULL;
	IWICBitmapDecoder *dec = NULL;
	IWICBitmapFrameDecode *frame = NULL;
	IWICBitmapScaler *sc = NULL;
	IWICFormatConverter *cv = NULL;
	if (FAILED(CoCreateInstance(&EN_CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &EN_IID_IWICImagingFactory,
				    (void **)&f)))
		goto done;
	if (FAILED(f->lpVtbl->CreateStream(f, &st)) || FAILED(st->lpVtbl->InitializeFromMemory(st, data, len)))
		goto done;
	if (FAILED(f->lpVtbl->CreateDecoderFromStream(f, (IStream *)st, NULL, WICDecodeMetadataCacheOnDemand, &dec)) ||
	    FAILED(dec->lpVtbl->GetFrame(dec, 0, &frame)))
		goto done;
	if (FAILED(f->lpVtbl->CreateBitmapScaler(f, &sc)) ||
	    FAILED(sc->lpVtbl->Initialize(sc, (IWICBitmapSource *)frame, (UINT)size, (UINT)size,
					   WICBitmapInterpolationModeHighQualityCubic)))
		goto done;
	if (FAILED(f->lpVtbl->CreateFormatConverter(f, &cv)) ||
	    FAILED(cv->lpVtbl->Initialize(cv, (IWICBitmapSource *)sc, &EN_GUID_WICPixelFormat32bppPBGRA,
					   WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom)))
		goto done;
	BITMAPINFO bi;
	memset(&bi, 0, sizeof(bi));
	bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
	bi.bmiHeader.biWidth = size;
	bi.bmiHeader.biHeight = -size;
	bi.bmiHeader.biPlanes = 1;
	bi.bmiHeader.biBitCount = 32;
	bi.bmiHeader.biCompression = BI_RGB;
	void *bits = NULL;
	result = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
	if (result && FAILED(cv->lpVtbl->CopyPixels(cv, NULL, (UINT)size * 4, (UINT)(size * size * 4), (BYTE *)bits))) {
		DeleteObject(result);
		result = NULL;
	}
done:
	if (cv)
		cv->lpVtbl->Release(cv);
	if (sc)
		sc->lpVtbl->Release(sc);
	if (frame)
		frame->lpVtbl->Release(frame);
	if (dec)
		dec->lpVtbl->Release(dec);
	if (st)
		st->lpVtbl->Release(st);
	if (f)
		f->lpVtbl->Release(f);
	return result;
}

static void draw_bitmap(HDC dc, HBITMAP bmp, int x, int y, int size)
{
	if (!bmp)
		return;
	HDC mem = CreateCompatibleDC(dc);
	HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
	BLENDFUNCTION bf = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
	AlphaBlend(dc, x, y, size, size, mem, 0, 0, size, size, bf);
	SelectObject(mem, old);
	DeleteDC(mem);
}


/* Order of g_voices; names of the Stream Deck key pictures. */
static const WCHAR *const g_voice_img_ids[] = {L"monster", L"deep", L"high", L"robot", L"radio", L"hall", L"echo", L"vocoder", L"choir", L"ghost"};

static void load_voice_images(void)
{
	const int size = S(56);
	if (UI.voice_img_size == size)
		return;
	for (int i = 0; i < 16; i++)
		for (int a = 0; a < 2; a++)
			if (UI.voice_img[i][a]) {
				DeleteObject(UI.voice_img[i][a]);
				UI.voice_img[i][a] = NULL;
			}
	for (int i = 0; i < (int)ARRAYSIZE(g_voice_img_ids); i++) {
		for (int a = 0; a < 2; a++) {
			WCHAR name[96];
			swprintf_s(name, 96, L"app\\voice_%ls_%ls.png", g_voice_img_ids[i], a ? L"on" : L"off");
			UI.voice_img[i][a] = png_resource(name, size);
		}
	}
	UI.voice_img_size = size;
}

/* ------------------------------------------------------------------------- */
/* Drawing the controls                                                      */
/* ------------------------------------------------------------------------- */

static int active_voice(void);

static void tile_texts(int index, const WCHAR **name, BOOL *on, WCHAR *detail, size_t chars)
{
	const struct sound *s = &A.cfg.snd;
	detail[0] = 0;
	switch (index) {
	case 0:
		*name = TR("Rauschfilter", "Noise filter");
		*on = s->enabled;
		if (s->atten >= ATTEN_MAX)
			swprintf_s(detail, chars, TR("Stärke maximal · Nachfilter %ls", "Strength max · post filter %ls"),
				   s->post_filter ? TR("an", "on") : TR("aus", "off"));
		else
			swprintf_s(detail, chars, TR("Stärke %d dB · Nachfilter %ls", "Strength %d dB · post filter %ls"), s->atten,
				   s->post_filter ? TR("an", "on") : TR("aus", "off"));
		break;
	case 1:
		*name = TR("Equalizer", "Equalizer");
		*on = s->eq_enabled;
		swprintf_s(detail, chars, TR("Bass %+d · Mitten %+d · Präsenz %+d · Höhen %+d", "Bass %+d · mids %+d · presence %+d · treble %+d"),
			   s->bass, s->low_mid, s->presence, s->treble);
		break;
	case 2:
		if (s->agc) {
			*name = TR("Auto-Lautstärke", "Auto level");
			*on = TRUE;
			swprintf_s(detail, chars, TR("Ziel %d dBFS · Limiter %ls", "Target %d dBFS · limiter %ls"), s->agc_target,
				   s->limiter ? TR("an", "on") : TR("aus", "off"));
			break;
		}
		*name = TR("Kompressor", "Compressor");
		*on = s->comp;
		swprintf_s(detail, chars, TR("Stärke %d · %+d dB · Limiter %ls", "Strength %d · %+d dB · limiter %ls"), s->comp_strength,
			   s->comp_makeup, s->limiter ? TR("an", "on") : TR("aus", "off"));
		break;
	default: {
		*name = TR("Stimme", "Voice");
		*on = A.cfg.vfx_enabled;
		int v = active_voice();
		if (!A.cfg.vfx_enabled)
			wcscpy_s(detail, chars, TR("Normal – Stimmverzerrer aus", "Normal – voice changer off"));
		else if (v >= 0)
			swprintf_s(detail, chars, L"%ls", g_german ? g_voices[v].de : g_voices[v].en);
		else
			swprintf_s(detail, chars, TR("Tonhöhe %+d · eigener Effekt", "Pitch %+d · custom effect"), A.cfg.vfx_pitch);
		break;
	}
	}
}

static LRESULT draw_trackbar(NMCUSTOMDRAW *cd, HWND tb)
{
	if (cd->dwDrawStage == CDDS_PREPAINT)
		return CDRF_NOTIFYITEMDRAW;
	if (cd->dwDrawStage != CDDS_ITEMPREPAINT)
		return CDRF_DODEFAULT;
	const BOOL enabled = IsWindowEnabled(tb);
	const BOOL vert = GetPropW(tb, L"EN.vert") != NULL;
	const BOOL voice = GetDlgCtrlID(tb) == ID_VFX_PITCH;
	const COLORREF accent = enabled ? (voice ? UI.p.voice : UI.p.accent) : UI.p.border;
	if (cd->dwItemSpec == TBCD_CHANNEL) {
		RECT thumb;
		SendMessageW(tb, TBM_GETTHUMBRECT, 0, (LPARAM)&thumb);
		RECT r = cd->rc, fill;
		if (vert) {
			const int mid = (r.left + r.right) / 2;
			r.left = mid - S(3);
			r.right = mid + S(3);
			fill = r;
			fill.top = (thumb.top + thumb.bottom) / 2;
		} else {
			const int mid = (r.top + r.bottom) / 2;
			r.top = mid - S(3);
			r.bottom = mid + S(3);
			fill = r;
			fill.right = (thumb.left + thumb.right) / 2;
		}
		fill_round(cd->hdc, &r, UI.p.ctl_down, UI.p.ctl_down, S(6));
		if ((vert ? fill.bottom - fill.top : fill.right - fill.left) > 0)
			fill_round(cd->hdc, &fill, accent, accent, S(6));
		return CDRF_SKIPDEFAULT;
	}
	if (cd->dwItemSpec == TBCD_THUMB) {
		RECT r = cd->rc;
		const int d = S(18);
		const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
		RECT k = {cx - d / 2, cy - d / 2, cx + d / 2, cy + d / 2};
		fill_round(cd->hdc, &k, enabled ? RGB(255, 255, 255) : UI.p.ctl_hot, (cd->uItemState & CDIS_SELECTED) ? accent : UI.p.border, d);
		return CDRF_SKIPDEFAULT;
	}
	return CDRF_SKIPDEFAULT; /* tics */
}

static LRESULT theme_custom_draw(NMHDR *hdr)
{
	NMCUSTOMDRAW *cd = (NMCUSTOMDRAW *)hdr;
	WCHAR cls[32];
	GetClassNameW(hdr->hwndFrom, cls, 32);
	if (_wcsicmp(cls, TRACKBAR_CLASSW) == 0)
		return draw_trackbar(cd, hdr->hwndFrom);
	if (_wcsicmp(cls, L"Button") != 0 || cd->dwDrawStage != CDDS_PREPAINT)
		return CDRF_DODEFAULT;

	HWND btn = hdr->hwndFrom;
	const LONG style = GetWindowLongW(btn, GWL_STYLE);
	const LONG type = style & BS_TYPEMASK;
	const BOOL disabled = (cd->uItemState & CDIS_DISABLED) != 0;
	const BOOL hot = (cd->uItemState & CDIS_HOT) != 0;
	const BOOL pressed = (cd->uItemState & CDIS_SELECTED) != 0;
	int idx;
	const int kind = kind_of(btn, &idx);
	WCHAR text[160];
	GetWindowTextW(btn, text, 160);
	HDC dc = cd->hdc;
	RECT r = cd->rc;
	COLORREF back;
	FillRect(dc, &r, control_brush(btn, &back));
	const COLORREF text_color = disabled ? UI.p.dim : UI.p.text;

	if (kind == KIND_NAV) {
		const BOOL sel = UI.page == idx;
		if (sel || hot)
			fill_round(dc, &r, sel ? UI.p.accent_soft : UI.p.ctl, sel ? UI.p.accent_soft : UI.p.ctl, S(8));
		WCHAR glyph[2] = {g_pages[idx].glyph, 0};
		RECT ir = {r.left + S(12), r.top, r.left + S(36), r.bottom};
		draw_text(dc, UI.icons, sel ? (T.dark ? RGB(147, 197, 253) : UI.p.accent) : UI.p.dim, glyph, ir, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
		RECT tr = {r.left + S(44), r.top, r.right - S(8), r.bottom};
		draw_text(dc, sel ? UI.bold : UI.ui, sel ? (T.dark ? RGB(255, 255, 255) : UI.p.accent_text) : UI.p.text, text, tr,
			  DT_LEFT | DT_VCENTER | DT_SINGLELINE);
	} else if (kind == KIND_TILE) {
		const WCHAR *name;
		BOOL on;
		WCHAR detail[160];
		tile_texts(idx, &name, &on, detail, 160);
		const COLORREF color = idx == 3 ? UI.p.voice : UI.p.accent;
		fill_round(dc, &r, hot ? UI.p.ctl : UI.p.card, on ? (idx == 3 ? UI.p.voice : UI.p.accent) : UI.p.frame, S(14));
		if (r.bottom - r.top > S(70)) {
			RECT nr = {r.left + S(14), r.top + S(10), r.right - S(56), r.top + S(32)};
			draw_text(dc, UI.bold, UI.p.text, name, nr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
			draw_switch(dc, r.right - S(50), r.top + S(21), on, TRUE, color);
			RECT dr = {r.left + S(14), r.top + S(38), r.right - S(12), r.bottom - S(8)};
			draw_text(dc, UI.tiny, UI.p.dim, detail, dr, DT_LEFT | DT_WORDBREAK | DT_END_ELLIPSIS);
		} else {
			/* small tile (mini window): name on top, state and switch below */
			RECT nr = {r.left + S(12), r.top + S(6), r.right - S(8), r.top + S(26)};
			draw_text(dc, UI.bold, UI.p.text, name, nr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
			RECT dr = {r.left + S(12), r.top + S(28), r.right - S(52), r.bottom - S(4)};
			draw_text(dc, UI.tiny, UI.p.dim, on ? TR("An", "On") : TR("Aus", "Off"), dr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
			draw_switch(dc, r.right - S(48), r.top + S(37), on, TRUE, color);
		}
	} else if (kind == KIND_VOICE) {
		const BOOL on = active_voice() == idx;
		fill_round(dc, &r, on ? UI.p.voice_soft : (hot ? UI.p.ctl : UI.p.card), on ? UI.p.voice : UI.p.frame, S(14));
		load_voice_images();
		const int size = UI.voice_img_size;
		draw_bitmap(dc, UI.voice_img[idx][on ? 1 : 0], (r.left + r.right - size) / 2, r.top + S(12), size);
		RECT nr = {r.left + S(4), r.top + S(12) + size + S(6), r.right - S(4), r.top + S(12) + size + S(24)};
		draw_text(dc, UI.bold, on ? UI.p.voice_text : UI.p.text, g_german ? g_voices[idx].de : g_voices[idx].en, nr,
			  DT_CENTER | DT_SINGLELINE | DT_VCENTER);
	} else if (kind == KIND_CHIP) {
		const BOOL on = idx == 0 ? !A.cfg.vfx_enabled : active_voice() == idx - 1;
		fill_round(dc, &r, on ? UI.p.voice_soft : (hot ? UI.p.ctl_hot : UI.p.ctl), on ? UI.p.voice : UI.p.frame, S(8));
		draw_text(dc, UI.tiny, on ? UI.p.voice_text : UI.p.text, text, r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
	} else if (kind == KIND_BIGMUTE) {
		const BOOL on = A.muted;
		fill_round(dc, &r, on ? UI.p.mute : (pressed ? UI.p.ctl_down : (hot ? UI.p.ctl_hot : UI.p.mute_soft)),
			   UI.p.mute, S(14));
		WCHAR glyph[2] = {0xF781, 0}; /* MicOff */
		if (!font_exists(L"Segoe Fluent Icons"))
			glyph[0] = 0xEC54;
		RECT ir = {r.left + S(14), r.top, r.left + S(44), r.bottom};
		draw_text(dc, UI.icons, on ? RGB(255, 255, 255) : UI.p.mute, glyph, ir, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
		RECT tr = {r.left + S(50), r.top, r.right - S(10), r.bottom};
		draw_text(dc, UI.bold, on ? RGB(255, 255, 255) : UI.p.mute_text,
			  on ? TR("Stumm – Klick schaltet frei", "Muted – click to unmute") : TR("Stummschalten", "Mute"), tr,
			  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
	} else if (type == BS_PUSHBUTTON || type == BS_DEFPUSHBUTTON || (style & BS_PUSHLIKE)) {
		COLORREF fill = pressed ? UI.p.ctl_down : (hot ? UI.p.ctl_hot : UI.p.ctl);
		if (disabled)
			fill = back;
		fill_round(dc, &r, fill, UI.p.border, S(8));
		draw_text(dc, UI.ui, text_color, text, r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
	} else {
		/* check boxes are switches */
		const BOOL checked = SendMessageW(btn, BM_GETCHECK, 0, 0) == BST_CHECKED;
		const BOOL voice = GetDlgCtrlID(btn) == ID_VFX_ENABLED;
		draw_switch(dc, r.left + S(1), (r.top + r.bottom) / 2, checked, !disabled, voice ? UI.p.voice : UI.p.accent);
		RECT tr = r;
		tr.left += S(46);
		draw_text(dc, UI.ui, text_color, text, tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
	}
	if ((cd->uItemState & CDIS_FOCUS) && !(SendMessageW(btn, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
		RECT f = r;
		InflateRect(&f, -S(2), -S(2));
		SetTextColor(dc, UI.p.text);
		DrawFocusRect(dc, &f);
	}
	return CDRF_SKIPDEFAULT;
}

/* Sidebar, page title and cards of the main window. */
static void paint_main(HDC dc, const RECT *client)
{
	FillRect(dc, client, UI.bg);
	RECT side = {0, 0, S(200), client->bottom};
	FillRect(dc, &side, UI.side);
	RECT line = {S(200) - 1, 0, S(200), client->bottom};
	HBRUSH lb = CreateSolidBrush(UI.p.frame);
	FillRect(dc, &line, lb);
	DeleteObject(lb);

	DrawIconEx(dc, S(18), S(18), A.icon_small, S(22), S(22), 0, NULL, DI_NORMAL);
	RECT name = {S(48), S(14), S(196), S(44)};
	draw_text(dc, UI.bold, UI.p.text, L"EasyNoise", name, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

	WCHAR ver[96];
	if (A.has_available)
		swprintf_s(ver, 96, TR("Update %d.%d.%d verfügbar", "Update %d.%d.%d available"), A.available.major,
			   A.available.minor, A.available.patch);
	else
		swprintf_s(ver, 96, L"Version %ls", EN_VERSION_WSTRING);
	RECT vr = {S(20), client->bottom - S(34), S(196), client->bottom - S(12)};
	draw_text(dc, UI.tiny, A.has_available ? UI.p.accent : UI.p.dim, ver, vr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

	RECT title = {S(224), S(14), S(760), S(48)};
	draw_text(dc, UI.h1, UI.p.text, g_german ? g_pages[UI.page].de : g_pages[UI.page].en, title,
		  DT_LEFT | DT_VCENTER | DT_SINGLELINE);

	for (size_t i = 0; i < ARRAYSIZE(g_cards); i++) {
		const struct card *k = &g_cards[i];
		if (k->page == UI.page)
			draw_card(dc, k->x, k->y, k->w, k->h, k->de ? (g_german ? k->de : k->en) : NULL);
	}

	if (UI.page == PAGE_OVERVIEW) {
		/* microphone → AI filter → output */
		RECT chip = {S(552), S(118), S(648), S(144)};
		fill_round(dc, &chip, UI.p.accent, UI.p.accent, S(26));
		draw_text(dc, UI.bold, RGB(255, 255, 255), TR("KI-Filter", "AI filter"), chip, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
		RECT a1 = {S(536), S(118), S(552), S(144)}, a2 = {S(648), S(118), S(664), S(144)};
		draw_text(dc, UI.ui, UI.p.dim, L"›", a1, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
		draw_text(dc, UI.ui, UI.p.dim, L"›", a2, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
	}
}

static void show_page(int page)
{
	if (page <= PAGE_ALL || page >= PAGE_COUNT)
		page = PAGE_OVERVIEW;
	UI.page = page;
	/* WM_SETREDRAW TRUE also makes a window visible: only use it on one
	 * that is (a tray start keeps the window hidden). */
	const BOOL visible = IsWindowVisible(A.hwnd);
	if (visible)
		SendMessageW(A.hwnd, WM_SETREDRAW, FALSE, 0);
	for (HWND c = GetWindow(A.hwnd, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
		const int p = (int)(INT_PTR)GetPropW(c, L"EN.page");
		ShowWindow(c, p == PAGE_ALL || p == page ? SW_SHOWNA : SW_HIDE);
	}
	if (visible)
		SendMessageW(A.hwnd, WM_SETREDRAW, TRUE, 0);
	RedrawWindow(A.hwnd, NULL, NULL, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN);
}

/* Repaints everything that shows settings (tiles, voice keys, mini window). */
static void ui_refresh(void)
{
	for (int i = 0; i < 4; i++) {
		if (UI.tiles[i])
			InvalidateRect(UI.tiles[i], NULL, FALSE);
		if (UI.mini_tiles[i])
			InvalidateRect(UI.mini_tiles[i], NULL, FALSE);
	}
	for (int i = 0; i < 16; i++) {
		if (UI.voice_tiles[i])
			InvalidateRect(UI.voice_tiles[i], NULL, FALSE);
		if (UI.mini_chips[i])
			InvalidateRect(UI.mini_chips[i], NULL, FALSE);
	}
	if (UI.mute_big)
		InvalidateRect(UI.mute_big, NULL, FALSE);
	if (A.mute_button)
		InvalidateRect(A.mute_button, NULL, FALSE);
	if (UI.mini_mute)
		InvalidateRect(UI.mini_mute, NULL, FALSE);
	if (UI.mini && IsWindowVisible(UI.mini))
		InvalidateRect(UI.mini, NULL, TRUE);
}

static void show_atten_text(void)
{
	WCHAR text[32];
	if (A.cfg.snd.atten >= ATTEN_MAX)
		wcscpy_s(text, 32, TR("maximal", "maximum"));
	else
		swprintf_s(text, 32, L"%d dB", A.cfg.snd.atten);
	SetWindowTextW(A.atten_value, text);
}

static int *eq_value_ptr(int index)
{
	switch (index) {
	case 0:
		return &A.cfg.snd.bass;
	case 1:
		return &A.cfg.snd.low_mid;
	case 2:
		return &A.cfg.snd.presence;
	default:
		return &A.cfg.snd.treble;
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
	BOOL on = A.cfg.snd.eq_enabled;
	EnableWindow(A.low_cut_check, on);
	for (int i = 0; i < 4; i++) {
		EnableWindow(A.eq_slider[i], on);
		set_dim(A.eq_value[i], !(on));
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
	if (A.cfg.input_channel >= count && channels == 0) {
		/* The microphone is not there right now (unplugged, or its
		 * driver is still starting): keep the choice for later. */
		WCHAR text[32];
		swprintf_s(text, 32, TR("Nur Kanal %u", "Channel %u only"), (unsigned)(A.cfg.input_channel - EN_CHANNEL_FIRST + 1));
		SendMessageW(A.channel_combo, CB_ADDSTRING, 0, (LPARAM)text);
		SendMessageW(A.channel_combo, CB_SETCURSEL, (WPARAM)(count), 0);
		return;
	}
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

	/* Monitor: Windows' default first, then every playback device. */
	SendMessageW(A.monitor_combo, CB_RESETCONTENT, 0, 0);
	SendMessageW(A.monitor_combo, CB_ADDSTRING, 0, (LPARAM)TR("Windows-Standard (Lautsprecher/Kopfhörer)", "Windows default (speakers/headphones)"));
	int mon_sel = 0;
	for (int i = 0; i < A.outputs.count; i++) {
		SendMessageW(A.monitor_combo, CB_ADDSTRING, 0, (LPARAM)A.outputs.dev[i].name);
		if (A.cfg.monitor_id[0] && wcscmp(A.cfg.monitor_id, A.outputs.dev[i].id) == 0)
			mon_sel = i + 1;
	}
	SendMessageW(A.monitor_combo, CB_SETCURSEL, (WPARAM)mon_sel, 0);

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

static BOOL same_devices(const struct en_device_list *a, const struct en_device_list *b)
{
	if (a->count != b->count)
		return FALSE;
	for (int i = 0; i < a->count; i++)
		if (wcscmp(a->dev[i].id, b->dev[i].id) != 0 || wcscmp(a->dev[i].name, b->dev[i].name) != 0 ||
		    !a->dev[i].is_default != !b->dev[i].is_default)
			return FALSE;
	return TRUE;
}

/* Like refresh_devices(), but leaves the lists alone if nothing changed (an
 * open list would close). */
static void refresh_devices_if_changed(void)
{
	static struct en_device_list inputs, outputs;
	if (!en_list_devices(TRUE, &inputs) || !en_list_devices(FALSE, &outputs))
		return;
	const BOOL channels_unknown = A.cfg.input_id[0] && A.input_channels == 0 && device_name_by_id(&inputs, A.cfg.input_id);
	if (same_devices(&inputs, &A.inputs) && same_devices(&outputs, &A.outputs) && !channels_unknown)
		return;
	A.inputs = inputs;
	A.outputs = outputs;
	en_log(L"devices changed: %d inputs, %d outputs", A.inputs.count, A.outputs.count);
	fill_device_combos();
}

static void show_dyn_text(void)
{
	WCHAR text[32];
	swprintf_s(text, 32, L"%d dB", A.cfg.snd.gate_db);
	SetWindowTextW(A.gate_value, text);
	swprintf_s(text, 32, L"%d / %d", A.cfg.snd.comp_strength, COMP_MAX);
	SetWindowTextW(A.comp_value, text);
	swprintf_s(text, 32, L"%+d dB", A.cfg.snd.comp_makeup);
	SetWindowTextW(A.makeup_value, text);
	swprintf_s(text, 32, L"%d dBFS", A.cfg.snd.agc_target);
	SetWindowTextW(A.agc_value, text);
}

static void show_vfx_state(void)
{
	WCHAR text[32];
	if (A.cfg.vfx_pitch == 0)
		wcscpy_s(text, 32, TR("normal", "normal"));
	else
		swprintf_s(text, 32, TR("%+d HT", "%+d st"), A.cfg.vfx_pitch);
	SetWindowTextW(A.vfx_value, text);
	EnableWindow(A.vfx_slider, A.cfg.vfx_enabled);
	set_dim(A.vfx_value, !(A.cfg.vfx_enabled));
	EnableWindow(A.vfx_combo, A.cfg.vfx_enabled);
}

static void show_vfx_controls(void)
{
	SendMessageW(A.vfx_check, BM_SETCHECK, A.cfg.vfx_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
	slider_set(A.vfx_slider, A.cfg.vfx_pitch);
	SendMessageW(A.vfx_combo, CB_SETCURSEL, (WPARAM)A.cfg.vfx_effect, 0);
	show_vfx_state();
}

/* Index of the ready-made voice that is on right now, -1 if none. */
static int active_voice(void)
{
	if (!A.cfg.vfx_enabled)
		return -1;
	for (int i = 0; i < VOICE_COUNT; i++)
		if (g_voices[i].pitch == A.cfg.vfx_pitch && g_voices[i].effect == A.cfg.vfx_effect)
			return i;
	return -1;
}

static void sound_changed(void);

/* + / - keys: one semitone; also switches the voice changer on. */
static void pitch_step(int delta)
{
	if (!A.cfg.vfx_enabled)
		A.cfg.vfx_enabled = TRUE;
	A.cfg.vfx_pitch = clamp_int(A.cfg.vfx_pitch + delta, -EN_VFX_PITCH_RANGE, EN_VFX_PITCH_RANGE);
	show_vfx_controls();
	sound_changed();
	WCHAR text[80];
	swprintf_s(text, 80, TR("Tonhöhe: %+d Halbtöne", "Pitch: %+d semitones"), A.cfg.vfx_pitch);
	set_status(text);
}

/* Switches to a voice; the active one again (or -1) switches it off. */
static void select_voice(int i)
{
	if (i < 0 || i >= VOICE_COUNT || active_voice() == i) {
		A.cfg.vfx_enabled = FALSE;
	} else {
		A.cfg.vfx_enabled = TRUE;
		A.cfg.vfx_pitch = g_voices[i].pitch;
		A.cfg.vfx_effect = g_voices[i].effect;
	}
	show_vfx_controls();
	sound_changed();
	WCHAR text[120];
	int a = active_voice();
	if (a >= 0)
		swprintf_s(text, 120, TR("Stimme: %ls", "Voice: %ls"), g_german ? g_voices[a].de : g_voices[a].en);
	else
		wcscpy_s(text, 120, A.cfg.vfx_enabled ? TR("Stimmverzerrer an", "Voice changer on") : TR("Stimmverzerrer aus", "Voice changer off"));
	set_status(text);
}

static void enable_dyn_controls(void)
{
	EnableWindow(A.gate_slider, A.cfg.snd.gate);
	set_dim(A.gate_value, !(A.cfg.snd.gate));
	EnableWindow(A.comp_slider, A.cfg.snd.comp);
	set_dim(A.comp_value, !(A.cfg.snd.comp));
	EnableWindow(A.makeup_slider, A.cfg.snd.comp);
	set_dim(A.makeup_value, !(A.cfg.snd.comp));
	EnableWindow(A.agc_slider, A.cfg.snd.agc);
	set_dim(A.agc_value, !(A.cfg.snd.agc));
}

static int A_content_height;

#define ID_NAV 600         /* + page */
#define ID_TILE 620        /* + tile */
#define ID_VOICE_TILE 640  /* + voice */
#define ID_MUTE_BIG 660
#define ID_PITCH_MINUS 661
#define ID_PITCH_PLUS 662
#define ID_MINI_MUTE 670
#define ID_MINI_TILE 680   /* + tile */
#define ID_MINI_CHIP 690   /* + 0 = off, 1.. voices */
#define ID_MINI_PRESET 710
#define ID_MINI_OPEN 711
#define ID_MINI_EXIT 712

#define WINDOW_W 1000
#define WINDOW_H 680
#define MINI_W 340
#define MINI_H 476
#define MINI_CLASS L"EasyNoiseMini"

/* Bar at the bottom of every page while an update downloads; -1 hides it. */
static void show_progress(int percent)
{
	SetPropW(A.progress, L"EN.page", (HANDLE)(INT_PTR)(percent < 0 ? PAGE_COUNT : PAGE_ALL));
	ShowWindow(A.progress, percent < 0 ? SW_HIDE : SW_SHOWNA);
	SendMessageW(A.progress, PBM_SETPOS, (WPARAM)(percent < 0 ? 0 : clamp_int(percent, 0, 100)), 0);
}

static void create_controls(void)
{
	UI.parent = A.hwnd;

	/* Sidebar */
	UI.create_page = PAGE_ALL;
	for (int p = PAGE_OVERVIEW; p < PAGE_COUNT; p++) {
		UI.nav[p] = make_button(g_german ? g_pages[p].de : g_pages[p].en, 10, 64 + (p - 1) * 44, 180, 40, ID_NAV + p);
		set_kind(UI.nav[p], KIND_NAV, p);
	}
	A.status = make_control(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, 224, 626, 752, 40, ID_STATUS);
	SetPropW(A.status, L"EN.note", (HANDLE)1);
	A.progress = make_control(PROGRESS_CLASSW, L"", PBS_SMOOTH, 224, 664, 752, 6, 0);
	SendMessageW(A.progress, PBM_SETRANGE32, 0, 100);
	show_progress(-1);

	/* Overview */
	UI.create_page = PAGE_OVERVIEW;
	make_note(TR("Mikrofon", "Microphone"), 240, 98, 290, 16, FALSE);
	A.in_combo = make_control(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 240, 116, 290, 300, ID_IN_COMBO);
	make_note(TR("Ausgabe (z. B. „CABLE Input“ für Discord)", "Output (e.g. \"CABLE Input\" for Discord)"), 670, 98, 290, 16, FALSE);
	A.out_combo = make_control(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 670, 116, 290, 300, ID_OUT_COMBO);
	make_note(TR("Kanal", "Channel"), 240, 162, 60, 16, FALSE);
	A.channel_combo = make_control(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 300, 158, 190, 200, ID_CHANNEL_COMBO);
	make_button(TR("Geräte neu laden", "Reload devices"), 500, 157, 160, 28, ID_REFRESH);
	make_note(TR("Eingang", "Input"), 240, 200, 200, 16, FALSE);
	A.meter_in = make_control(PROGRESS_CLASSW, L"", PBS_SMOOTH, 240, 218, 330, 10, ID_METER_IN);
	make_note(TR("Ausgang (gefiltert)", "Output (filtered)"), 630, 200, 200, 16, FALSE);
	A.meter_out = make_control(PROGRESS_CLASSW, L"", PBS_SMOOTH, 630, 218, 330, 10, ID_METER_OUT);
	for (int i = 0; i < 4; i++) {
		UI.tiles[i] = make_button(L"", 224 + i * 191, 260, 179, 96, ID_TILE + i);
		set_kind(UI.tiles[i], KIND_TILE, i);
	}
	UI.mute_big = make_button(TR("Stummschalten", "Mute"), 224, 372, 260, 84, ID_MUTE_BIG);
	set_kind(UI.mute_big, KIND_BIGMUTE, 0);
	A.test_record = make_button(TR("5 s aufnehmen", "Record 5 s"), 516, 402, 112, 28, ID_TEST_RECORD);
	A.test_original = make_button(TR("Original", "Original"), 634, 402, 100, 28, ID_TEST_ORIGINAL);
	A.test_filtered = make_button(TR("Gefiltert", "Filtered"), 740, 402, 100, 28, ID_TEST_FILTERED);
	A.test_stop = make_button(L"Stop", 846, 402, 114, 28, ID_TEST_STOP);
	A.test_label = make_note(TR("Aufnehmen, dann vergleichen (über den Standard-Lautsprecher).",
				    "Record, then compare (plays on the default speakers)."), 516, 434, 444, 16, FALSE);
	A.latency_label = make_control(L"STATIC", L"", SS_RIGHT | SS_NOPREFIX, 560, 76, 400, 18, -1);
	SendMessageW(A.latency_label, WM_SETFONT, (WPARAM)UI.tiny, FALSE);
	SetPropW(A.latency_label, L"EN.note", (HANDLE)1);
	A.monitor_check = make_switch(TR("Mithören – live und gefiltert", "Listen – live and filtered"), 240, 508, 260, ID_MONITOR);
	make_note(TR("Wiedergabe über", "Play on"), 520, 492, 200, 16, FALSE);
	A.monitor_combo = make_control(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 520, 508, 440, 300, ID_MONITOR_COMBO);
	make_note(TR("Nur mit Kopfhörern – über Lautsprecher landet der Ton wieder im Mikrofon (Rückkopplung).",
		     "Headphones only – on speakers the sound goes back into the microphone (feedback)."), 240, 548, 720, 16, FALSE);

	/* Sound */
	UI.create_page = PAGE_SOUND;
	A.enabled_check = make_switch(TR("Rauschfilter", "Noise filter"), 240, 84, 170, ID_ENABLED);
	make_label(TR("Stärke", "Strength"), 420, 88, 60, 18);
	A.atten_slider = make_slider(480, 82, 270, ID_ATTEN, ATTEN_MIN, ATTEN_MAX);
	A.atten_value = make_label(L"", 756, 88, 80, 18);
	A.post_check = make_switch(TR("Nachfilter", "Post filter"), 836, 84, 128, ID_POST_FILTER);

	A.eq_check = make_switch(TR("Aktiv", "On"), 240, 178, 110, ID_EQ_ENABLED);
	A.low_cut_check = make_switch(TR("Tiefenfilter 80 Hz", "Low cut 80 Hz"), 380, 178, 250, ID_EQ_LOW_CUT);
	static const struct {
		const WCHAR *de, *en, *hz;
	} eq_names[4] = {
		{L"Bass", L"Bass", L"180 Hz"},
		{L"Tiefmitten", L"Low mids", L"400 Hz"},
		{L"Präsenz", L"Presence", L"3,5 kHz"},
		{L"Höhen", L"Treble", L"8 kHz"},
	};
	const int eq_ids[4] = {ID_EQ_BASS, ID_EQ_LOW_MID, ID_EQ_PRESENCE, ID_EQ_TREBLE};
	for (int i = 0; i < 4; i++) {
		const int x0 = 240 + i * 97;
		A.eq_value[i] = make_control(L"STATIC", L"", SS_CENTER | SS_NOPREFIX, x0, 214, 97, 18, -1);
		SendMessageW(A.eq_value[i], WM_SETFONT, (WPARAM)UI.bold, FALSE);
		A.eq_slider[i] = make_vslider(x0 + 32, 236, 220, eq_ids[i], -EQ_RANGE, EQ_RANGE);
		make_control(L"STATIC", g_german ? eq_names[i].de : eq_names[i].en, SS_CENTER | SS_NOPREFIX, x0, 462, 97, 18, -1);
		make_note(eq_names[i].hz, x0, 480, 97, 16, TRUE);
	}

	A.gate_check = make_switch(L"Gate", 676, 178, 80, ID_GATE);
	A.comp_check = make_switch(TR("Kompressor", "Compressor"), 760, 178, 120, ID_COMP);
	A.limiter_check = make_switch(L"Limiter", 884, 178, 90, ID_LIMITER);
	static const struct {
		const WCHAR *de, *en, *sub_de, *sub_en;
	} dyn_names[3] = {
		{L"Gate", L"Gate", L"Schwelle", L"threshold"},
		{L"Kompressor", L"Compressor", L"Stärke", L"strength"},
		{L"Lauter", L"Louder", L"Aufholen", L"make-up"},
	};
	HWND *dyn_values[3] = {&A.gate_value, &A.comp_value, &A.makeup_value};
	HWND *dyn_sliders[3] = {&A.gate_slider, &A.comp_slider, &A.makeup_slider};
	const int dyn_ids[3] = {ID_GATE_DB, ID_COMP_STRENGTH, ID_COMP_MAKEUP};
	const int dyn_lo[3] = {GATE_MIN, COMP_MIN, 0}, dyn_hi[3] = {GATE_MAX, COMP_MAX, MAKEUP_MAX};
	for (int i = 0; i < 3; i++) {
		const int x0 = 676 + i * 96;
		*dyn_values[i] = make_control(L"STATIC", L"", SS_CENTER | SS_NOPREFIX, x0, 214, 96, 18, -1);
		SendMessageW(*dyn_values[i], WM_SETFONT, (WPARAM)UI.bold, FALSE);
		*dyn_sliders[i] = make_vslider(x0 + 32, 236, 220, dyn_ids[i], dyn_lo[i], dyn_hi[i]);
		make_control(L"STATIC", g_german ? dyn_names[i].de : dyn_names[i].en, SS_CENTER | SS_NOPREFIX, x0, 462, 96, 18, -1);
		make_note(g_german ? dyn_names[i].sub_de : dyn_names[i].sub_en, x0, 480, 96, 16, TRUE);
	}

	A.agc_check = make_switch(TR("Automatische Lautstärke", "Automatic level"), 240, 544, 250, ID_AGC);
	make_label(TR("Ziel", "Target"), 520, 548, 50, 18);
	A.agc_slider = make_slider(570, 542, 280, ID_AGC_TARGET, AGC_MIN, AGC_MAX);
	A.agc_value = make_label(L"", 856, 548, 100, 18);
	make_note(TR("Gleicht leises und lautes Sprechen von selbst an – statt des Kompressors. In Pausen bleibt die Lautstärke stehen.",
		     "Evens out quiet and loud speech by itself – instead of the compressor. In pauses the level is held."),
		  240, 584, 720, 16, FALSE);

	/* Voice */
	UI.create_page = PAGE_VOICE;
	A.vfx_check = make_switch(TR("Stimmverzerrer", "Voice changer"), 806, 20, 170, ID_VFX_ENABLED);
	for (int i = 0; i < VOICE_COUNT && i < 10; i++) {
		UI.voice_tiles[i] = make_button(g_german ? g_voices[i].de : g_voices[i].en, 224 + (i % 5) * 153, 64 + (i / 5) * 134,
						140, 122, ID_VOICE_TILE + i);
		set_kind(UI.voice_tiles[i], KIND_VOICE, i);
	}
	make_label(TR("Tonhöhe", "Pitch"), 240, 384, 90, 18);
	make_button(L"−", 334, 378, 36, 32, ID_PITCH_MINUS);
	A.vfx_slider = make_slider(376, 380, 440, ID_VFX_PITCH, -EN_VFX_PITCH_RANGE, EN_VFX_PITCH_RANGE);
	make_button(L"+", 822, 378, 36, 32, ID_PITCH_PLUS);
	A.vfx_value = make_label(L"", 868, 384, 96, 18);
	make_label(TR("Effekt", "Effect"), 240, 434, 90, 18);
	A.vfx_combo = make_control(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 334, 430, 300, 300, ID_VFX_EFFECT);
	make_note(TR("Jede Stimme gibt es auch als Stream-Deck-Taste – mit demselben Bild.",
		     "Every voice is also a Stream Deck key – with the same picture."), 224, 496, 752, 18, FALSE);

	/* Mute & hotkeys */
	UI.create_page = PAGE_MUTE;
	A.mute_button = make_button(TR("Stummschalten", "Mute"), 240, 104, 260, 72, ID_MUTE);
	set_kind(A.mute_button, KIND_BIGMUTE, 0);
	make_label(TR("Hotkey", "Hotkey"), 530, 108, 70, 18);
	A.hotkey_mode_combo = make_control(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 600, 104, 360, 120, ID_HOTKEY_MODE);
	make_label(TR("Taste", "Key"), 530, 148, 70, 18);
	A.hotkey_ctrl = make_control(HOTKEY_CLASSW, L"", WS_BORDER | WS_TABSTOP, 600, 144, 360, 26, ID_HOTKEY);
	A.hotkey_label = make_label(L"", 600, 180, 360, 18);
	make_note(TR("Push-to-Talk: Das Mikrofon ist stumm, solange die Taste nicht gedrückt ist. Hotkeys funktionieren auch im Spiel.",
		     "Push-to-talk: the microphone is muted while the key is not held. Hotkeys work in games too."),
		  240, 222, 720, 36, FALSE);

	/* Presets */
	UI.create_page = PAGE_PRESETS;
	A.preset_combo = make_control(L"COMBOBOX", L"", CBS_DROPDOWN | CBS_AUTOHSCROLL | WS_VSCROLL | WS_TABSTOP, 240, 104, 340, 300,
				      ID_PRESET_COMBO);
	make_button(TR("Speichern", "Save"), 592, 103, 120, 28, ID_PRESET_SAVE);
	A.preset_delete = make_button(TR("Löschen", "Delete"), 720, 103, 120, 28, ID_PRESET_DELETE);
	make_note(TR("Preset wählen oder einen neuen Namen eintippen und speichern. Mitgeliefert: Standard, Natürlich, Warm, Klar, Podcast.",
		     "Pick a preset, or type a new name and save. Built in: Standard, Natural, Warm, Clear, Podcast."),
		  240, 146, 720, 36, FALSE);

	/* Settings */
	UI.create_page = PAGE_SETTINGS;
	make_label(TR("Design", "Theme"), 240, 106, 80, 18);
	A.theme_combo = make_control(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 330, 102, 220, 120, ID_THEME);
	A.autostart_check = make_switch(TR("Mit Windows starten (im Hintergrund)", "Start with Windows (in the background)"), 240, 146, 700, ID_AUTOSTART);
	A.auto_update_check = make_switch(TR("Automatisch nach Updates suchen", "Check for updates automatically"), 240, 180, 700, ID_AUTO_UPDATE);
	A.deck_check = make_switch(TR("Stream-Deck-Plugin automatisch installieren und aktuell halten",
				      "Install the Stream Deck plugin and keep it up to date"), 240, 214, 700, ID_DECK_AUTO);
	A.low_latency_check = make_switch(TR("Niedrige Latenz – weniger Verzögerung (bei Knacksern wieder ausschalten)",
					     "Low latency – less delay (switch off again if it crackles)"), 240, 258, 700, ID_LOW_LATENCY);
	make_note(TR("Die aktuelle Verzögerung und die CPU-Last stehen in der Übersicht oben rechts.",
		     "The current delay and CPU load are shown top right on the overview."), 286, 290, 660, 16, FALSE);
	WCHAR version_text[64];
	swprintf_s(version_text, 64, L"EasyNoise %ls", EN_VERSION_WSTRING);
	A.version_label = make_label(version_text, 240, 436, 400, 18);
	A.update_button = make_button(TR("Nach Updates suchen", "Check for updates"), 700, 430, 260, 30, ID_UPDATE_BUTTON);

	UI.create_page = PAGE_ALL;
	A_content_height = WINDOW_H;

	SendMessageW(A.meter_in, PBM_SETRANGE32, 0, 100);
	SendMessageW(A.meter_out, PBM_SETRANGE32, 0, 100);
	SendMessageW(A.hotkey_mode_combo, CB_ADDSTRING, 0, (LPARAM)TR("Aus", "Off"));
	SendMessageW(A.hotkey_mode_combo, CB_ADDSTRING, 0, (LPARAM)TR("Stumm an/aus", "Toggle mute"));
	SendMessageW(A.hotkey_mode_combo, CB_ADDSTRING, 0, (LPARAM)TR("Push-to-Talk (gedrückt halten)", "Push-to-talk (hold)"));
	SendMessageW(A.preset_combo, CB_LIMITTEXT, 40, 0);
	SendMessageW(A.theme_combo, CB_ADDSTRING, 0, (LPARAM)TR("Wie Windows", "Like Windows"));
	SendMessageW(A.theme_combo, CB_ADDSTRING, 0, (LPARAM)TR("Dunkel", "Dark"));
	SendMessageW(A.theme_combo, CB_ADDSTRING, 0, (LPARAM)TR("Hell", "Light"));
	{
		static const WCHAR *de[EN_VFX_EFFECT_COUNT] = {L"Keiner (nur Tonhöhe)", L"Roboter", L"Funk / Radio", L"Halle",
							      L"Echo", L"Vocoder (Tonhöhe = Ton)", L"Chor", L"Geist"};
		static const WCHAR *en[EN_VFX_EFFECT_COUNT] = {L"None (pitch only)", L"Robot", L"Radio", L"Hall", L"Echo",
							      L"Vocoder (pitch = note)", L"Choir", L"Ghost"};
		for (int i = 0; i < EN_VFX_EFFECT_COUNT; i++)
			SendMessageW(A.vfx_combo, CB_ADDSTRING, 0, (LPARAM)(g_german ? de[i] : en[i]));
	}
	UI.parent = NULL;
}


static void show_test_state(void);
static void fill_preset_combo(void);

/* Shows the settings in the controls. */
static void load_controls(void)
{
	const struct sound *snd = &A.cfg.snd;
	SendMessageW(A.enabled_check, BM_SETCHECK, snd->enabled ? BST_CHECKED : BST_UNCHECKED, 0);
	slider_set(A.atten_slider, snd->atten);
	show_atten_text();
	SendMessageW(A.post_check, BM_SETCHECK, snd->post_filter ? BST_CHECKED : BST_UNCHECKED, 0);
	SendMessageW(A.eq_check, BM_SETCHECK, snd->eq_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
	SendMessageW(A.low_cut_check, BM_SETCHECK, snd->eq_low_cut ? BST_CHECKED : BST_UNCHECKED, 0);
	for (int i = 0; i < 4; i++) {
		slider_set(A.eq_slider[i], *eq_value_ptr(i));
		show_eq_text(i);
	}
	SendMessageW(A.gate_check, BM_SETCHECK, snd->gate ? BST_CHECKED : BST_UNCHECKED, 0);
	slider_set(A.gate_slider, snd->gate_db);
	SendMessageW(A.comp_check, BM_SETCHECK, snd->comp ? BST_CHECKED : BST_UNCHECKED, 0);
	slider_set(A.comp_slider, snd->comp_strength);
	slider_set(A.makeup_slider, snd->comp_makeup);
	SendMessageW(A.limiter_check, BM_SETCHECK, snd->limiter ? BST_CHECKED : BST_UNCHECKED, 0);
	SendMessageW(A.agc_check, BM_SETCHECK, snd->agc ? BST_CHECKED : BST_UNCHECKED, 0);
	slider_set(A.agc_slider, snd->agc_target);
	show_dyn_text();

	show_vfx_controls();

	SendMessageW(A.hotkey_mode_combo, CB_SETCURSEL, (WPARAM)A.cfg.hotkey_mode, 0);
	SendMessageW(A.hotkey_ctrl, HKM_SETHOTKEY, (WPARAM)A.cfg.hotkey, 0);
	EnableWindow(A.hotkey_ctrl, A.cfg.hotkey_mode != HOTKEY_OFF);

	SendMessageW(A.autostart_check, BM_SETCHECK, A.cfg.autostart ? BST_CHECKED : BST_UNCHECKED, 0);
	SendMessageW(A.auto_update_check, BM_SETCHECK, A.cfg.auto_update ? BST_CHECKED : BST_UNCHECKED, 0);
	SendMessageW(A.deck_check, BM_SETCHECK, A.cfg.deck_auto ? BST_CHECKED : BST_UNCHECKED, 0);
	SendMessageW(A.theme_combo, CB_SETCURSEL, (WPARAM)A.cfg.theme, 0);
	SendMessageW(A.monitor_check, BM_SETCHECK, A.cfg.monitor ? BST_CHECKED : BST_UNCHECKED, 0);
	SendMessageW(A.low_latency_check, BM_SETCHECK, A.cfg.low_latency ? BST_CHECKED : BST_UNCHECKED, 0);
	enable_eq_controls();
	enable_dyn_controls();
	fill_preset_combo();
	show_test_state();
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
	nid.hIcon = A.sent_muted && A.icon_muted ? A.icon_muted : A.icon_small;
	swprintf_s(nid.szTip, ARRAYSIZE(nid.szTip), L"EasyNoise - %ls%ls", A.cfg.snd.enabled ? TR("an", "on") : TR("aus", "off"),
		   A.sent_muted ? TR(", stumm", ", muted") : L"");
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

/* ------------------------------------------------------------------------- */
/* Presets                                                                   */
/* ------------------------------------------------------------------------- */

#define MAX_PRESETS 40
#define BUILTIN_PRESETS 5
#define PRESET_PREFIX L"preset:"

static const WCHAR *builtin_name(int i)
{
	static const WCHAR *de[BUILTIN_PRESETS] = {L"Standard", L"Natürlich", L"Warm", L"Klar", L"Podcast"};
	static const WCHAR *en[BUILTIN_PRESETS] = {L"Standard", L"Natural", L"Warm", L"Clear", L"Podcast"};
	return g_german ? de[i] : en[i];
}

static void builtin_sound(int i, struct sound *s)
{
	sound_defaults(s);
	switch (i) {
	case 1: /* gentle filter, nothing else */
		s->atten = 24;
		s->post_filter = FALSE;
		break;
	case 2: /* fuller voice */
		s->eq_enabled = TRUE;
		s->bass = 4;
		s->low_mid = -1;
		s->presence = 1;
		s->treble = 0;
		s->comp = TRUE;
		s->comp_strength = 4;
		s->comp_makeup = 5;
		break;
	case 3: /* clear, present voice */
		s->eq_enabled = TRUE;
		s->bass = 0;
		s->low_mid = -3;
		s->presence = 4;
		s->treble = 3;
		s->comp = TRUE;
		s->comp_strength = 4;
		s->comp_makeup = 5;
		break;
	case 4: /* broadcast style: strong compression, gate */
		s->eq_enabled = TRUE;
		s->bass = 3;
		s->low_mid = -3;
		s->presence = 3;
		s->treble = 2;
		s->gate = TRUE;
		s->gate_db = -50;
		s->comp = TRUE;
		s->comp_strength = 7;
		s->comp_makeup = 8;
		break;
	default:
		break;
	}
}

/* Names of all presets: the built-in ones first, then the user's. */
static int preset_names(WCHAR names[][64], int max)
{
	int n = 0;
	for (int i = 0; i < BUILTIN_PRESETS && n < max; i++)
		wcscpy_s(names[n++], 64, builtin_name(i));

	WCHAR path[MAX_PATH];
	settings_path(path, MAX_PATH);
	WCHAR *buf = calloc(16384, sizeof(WCHAR));
	if (!buf)
		return n;
	DWORD len = GetPrivateProfileSectionNamesW(buf, 16384, path);
	const size_t plen = wcslen(PRESET_PREFIX);
	for (WCHAR *p = buf; len && *p && n < max; p += wcslen(p) + 1)
		if (wcsncmp(p, PRESET_PREFIX, plen) == 0 && p[plen])
			wcsncpy_s(names[n++], 64, p + plen, _TRUNCATE);
	free(buf);
	return n;
}

static int builtin_index(const WCHAR *name)
{
	for (int i = 0; i < BUILTIN_PRESETS; i++)
		if (_wcsicmp(name, builtin_name(i)) == 0)
			return i;
	return -1;
}

static BOOL preset_get(const WCHAR *name, struct sound *s)
{
	int b = builtin_index(name);
	if (b >= 0) {
		builtin_sound(b, s);
		return TRUE;
	}
	WCHAR path[MAX_PATH], section[96], probe[8];
	settings_path(path, MAX_PATH);
	swprintf_s(section, 96, PRESET_PREFIX L"%ls", name);
	if (GetPrivateProfileStringW(section, L"filter", L"", probe, 8, path) == 0)
		return FALSE;
	sound_defaults(s);
	sound_load(s, section, path);
	return TRUE;
}

static void fill_preset_combo(void)
{
	static WCHAR names[MAX_PRESETS][64];
	int n = preset_names(names, MAX_PRESETS);
	SendMessageW(A.preset_combo, CB_RESETCONTENT, 0, 0);
	for (int i = 0; i < n; i++)
		SendMessageW(A.preset_combo, CB_ADDSTRING, 0, (LPARAM)names[i]);
	SetWindowTextW(A.preset_combo, A.cfg.preset);
	EnableWindow(A.preset_delete, A.cfg.preset[0] && builtin_index(A.cfg.preset) < 0);
}

static void sound_changed(void);
static LRESULT on_command(WPARAM wparam, LPARAM lparam);

static void apply_preset(const WCHAR *name)
{
	struct sound snd;
	if (!preset_get(name, &snd))
		return;
	A.cfg.snd = snd;
	wcsncpy_s(A.cfg.preset, 64, name, _TRUNCATE);
	load_controls();
	sound_changed();
	en_log(L"preset: %ls", name);
}

static void preset_save_current(void)
{
	WCHAR name[64];
	GetWindowTextW(A.preset_combo, name, 64);
	/* No brackets or line breaks in INI section names. */
	for (WCHAR *c = name; *c; c++)
		if (*c == L'[' || *c == L']' || *c < 32)
			*c = L' ';
	WCHAR *start = name;
	while (*start == L' ')
		start++;
	size_t len = wcslen(start);
	while (len && start[len - 1] == L' ')
		start[--len] = 0;
	if (!*start) {
		MessageBoxW(A.hwnd, TR("Bitte erst oben einen Namen für das Preset eintippen.", "Type a name for the preset first."),
			    L"EasyNoise", MB_OK | MB_ICONINFORMATION);
		SetFocus(A.preset_combo);
		return;
	}
	if (builtin_index(start) >= 0) {
		MessageBoxW(A.hwnd, TR("Die mitgelieferten Presets können nicht überschrieben werden. Bitte einen anderen Namen wählen.",
				       "Built-in presets cannot be overwritten. Please choose another name."),
			    L"EasyNoise", MB_OK | MB_ICONINFORMATION);
		return;
	}
	WCHAR path[MAX_PATH], section[96];
	settings_path(path, MAX_PATH);
	swprintf_s(section, 96, PRESET_PREFIX L"%ls", start);
	sound_save(&A.cfg.snd, section, path);
	wcsncpy_s(A.cfg.preset, 64, start, _TRUNCATE);
	schedule_save();
	fill_preset_combo();
	WCHAR text[160];
	swprintf_s(text, 160, TR("Preset \"%ls\" gespeichert.", "Preset \"%ls\" saved."), start);
	set_status(text);
}

static void preset_delete_current(void)
{
	WCHAR name[64];
	GetWindowTextW(A.preset_combo, name, 64);
	if (!name[0] || builtin_index(name) >= 0)
		return;
	WCHAR text[200];
	swprintf_s(text, 200, TR("Preset \"%ls\" löschen?", "Delete preset \"%ls\"?"), name);
	if (MessageBoxW(A.hwnd, text, L"EasyNoise", MB_YESNO | MB_ICONQUESTION) != IDYES)
		return;
	WCHAR path[MAX_PATH], section[96];
	settings_path(path, MAX_PATH);
	swprintf_s(section, 96, PRESET_PREFIX L"%ls", name);
	WritePrivateProfileStringW(section, NULL, NULL, path);
	if (_wcsicmp(A.cfg.preset, name) == 0)
		A.cfg.preset[0] = 0;
	schedule_save();
	fill_preset_combo();
}

/* Stream Deck "next preset": cycles through all presets. */
static void next_preset(void)
{
	static WCHAR names[MAX_PRESETS][64];
	int n = preset_names(names, MAX_PRESETS);
	if (n <= 0)
		return;
	int cur = -1;
	for (int i = 0; i < n; i++)
		if (_wcsicmp(names[i], A.cfg.preset) == 0)
			cur = i;
	apply_preset(names[(cur + 1) % n]);
	WCHAR text[120];
	swprintf_s(text, 120, L"Preset: %ls", A.cfg.preset);
	set_status(text);
}

/* ------------------------------------------------------------------------- */
/* Mute, hotkey, push-to-talk                                                */
/* ------------------------------------------------------------------------- */

static BOOL effective_muted(void)
{
	if (A.muted)
		return TRUE;
	if (A.cfg.hotkey_mode == HOTKEY_PTT)
		return !(A.ptt_key || A.ptt_remote);
	return FALSE;
}

/* Brings the core, the button and the tray icon in line with the state. */
static void update_mute(void)
{
	BOOL m = effective_muted();
	ui_refresh();
	if (m == A.sent_muted)
		return;
	A.sent_muted = m;
	push_params();
	tray_update(NIM_MODIFY);
	en_log(m ? L"muted" : L"unmuted");
}

static void set_muted(BOOL m)
{
	A.muted = m;
	update_mute();
}

static UINT hotkey_modifiers(int hk)
{
	BYTE f = HIBYTE((WORD)hk);
	UINT m = 0;
	if (f & HOTKEYF_ALT)
		m |= MOD_ALT;
	if (f & HOTKEYF_CONTROL)
		m |= MOD_CONTROL;
	if (f & HOTKEYF_SHIFT)
		m |= MOD_SHIFT;
	return m;
}

static void show_hotkey_state(void)
{
	const WCHAR *text = L"";
	if (A.cfg.hotkey_mode != HOTKEY_OFF && !LOBYTE((WORD)A.cfg.hotkey))
		text = TR("Taste wählen →", "Pick a key →");
	else if (A.hotkey_failed)
		text = TR("Taste schon belegt!", "Key already in use!");
	else if (A.cfg.hotkey_mode == HOTKEY_PTT)
		text = A.ptt_key ? TR("Sprechen ...", "Talking ...") : TR("Taste halten", "Hold the key");
	SetWindowTextW(A.hotkey_label, text);
}

/* Registers the hotkey for the current mode. */
static void hotkey_apply(void)
{
	UnregisterHotKey(A.hwnd, HOTKEY_ID);
	KillTimer(A.hwnd, TIMER_PTT);
	A.hotkey_failed = FALSE;
	A.ptt_key = FALSE;
	const UINT vk = LOBYTE((WORD)A.cfg.hotkey);
	if (vk && A.cfg.hotkey_mode == HOTKEY_TOGGLE) {
		if (!RegisterHotKey(A.hwnd, HOTKEY_ID, hotkey_modifiers(A.cfg.hotkey) | MOD_NOREPEAT, vk)) {
			A.hotkey_failed = TRUE;
			en_log(L"hotkey could not be registered (%lu)", GetLastError());
		}
	} else if (A.cfg.hotkey_mode == HOTKEY_PTT) {
		/* Held keys are watched directly; works in games too. */
		SetTimer(A.hwnd, TIMER_PTT, PTT_POLL_MS, NULL);
	}
	show_hotkey_state();
	update_mute();
}

/* The hotkey field reports changes with EN_CHANGE; this also catches a
 * change that came without it. */
static void check_hotkey_ctrl(void)
{
	int hk = (int)(WORD)SendMessageW(A.hotkey_ctrl, HKM_GETHOTKEY, 0, 0);
	if (hk != A.cfg.hotkey && GetFocus() != A.hotkey_ctrl) {
		A.cfg.hotkey = hk;
		hotkey_apply();
		schedule_save();
	}
}

static BOOL key_down(int vk)
{
	return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

static void poll_ptt(void)
{
	const int vk = LOBYTE((WORD)A.cfg.hotkey);
	BOOL held = FALSE;
	if (vk) {
		const UINT mods = hotkey_modifiers(A.cfg.hotkey);
		held = key_down(vk) && (!(mods & MOD_CONTROL) || key_down(VK_CONTROL)) &&
		       (!(mods & MOD_ALT) || key_down(VK_MENU)) && (!(mods & MOD_SHIFT) || key_down(VK_SHIFT));
	}
	if (held != A.ptt_key) {
		A.ptt_key = held;
		update_mute();
		show_hotkey_state();
	}
}

/* Remote control by the Stream Deck plugin. */
static LRESULT on_remote(WPARAM command)
{
	A.remote_seen_at = GetTickCount64();
	switch (command) {
	case REMOTE_TOGGLE_MUTE:
		set_muted(!A.muted);
		break;
	case REMOTE_PTT_DOWN:
		/* Talk while the key is held; outside the push-to-talk mode the
		 * key lifts a mute for as long as it is held. */
		A.ptt_remote = TRUE;
		if (A.cfg.hotkey_mode != HOTKEY_PTT) {
			A.ptt_restore_mute = TRUE;
			A.muted = FALSE;
		}
		update_mute();
		break;
	case REMOTE_PTT_UP:
		A.ptt_remote = FALSE;
		if (A.ptt_restore_mute && A.cfg.hotkey_mode != HOTKEY_PTT)
			A.muted = TRUE;
		A.ptt_restore_mute = FALSE;
		update_mute();
		break;
	case REMOTE_BLEEP_DOWN:
	case REMOTE_BLEEP_UP:
		if (A.bleep != (command == REMOTE_BLEEP_DOWN)) {
			A.bleep = command == REMOTE_BLEEP_DOWN;
			push_params();
		}
		break;
	case REMOTE_TOGGLE_FILTER:
		on_command(MAKEWPARAM(ID_TRAY_TOGGLE, 0), 0);
		break;
	case REMOTE_NEXT_PRESET:
		next_preset();
		break;
	case REMOTE_TOGGLE_VOICEFX:
		on_command(MAKEWPARAM(ID_TRAY_VFX, 0), 0);
		break;
	case REMOTE_PITCH_UP:
	case REMOTE_PITCH_DOWN:
		pitch_step(command == REMOTE_PITCH_UP ? 1 : -1);
		break;
	default:
		if (command >= REMOTE_VOICE_FIRST && command < (WPARAM)(REMOTE_VOICE_FIRST + VOICE_COUNT))
			select_voice((int)(command - REMOTE_VOICE_FIRST));
		break;
	}
	LRESULT state = STATE_ALIVE;
	if (effective_muted())
		state |= STATE_MUTED;
	if (A.cfg.snd.enabled)
		state |= STATE_FILTER;
	if (A.cfg.hotkey_mode == HOTKEY_PTT)
		state |= STATE_PTT_MODE;
	if (A.ptt_key || A.ptt_remote)
		state |= STATE_TALKING;
	if (A.cfg.vfx_enabled)
		state |= STATE_VOICEFX;
	if (A.bleep)
		state |= STATE_BLEEP;
	state |= (LRESULT)(active_voice() + 1) << STATE_VOICE_SHIFT;
	state |= (LRESULT)(A.cfg.vfx_pitch + 64) << STATE_PITCH_SHIFT;
	return state;
}

/* So the Stream Deck plugin can start EasyNoise when it is not running. */
static void register_path(void)
{
	HKEY key;
	if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Easywipe91\\EasyNoise", 0, NULL, 0, KEY_SET_VALUE, NULL, &key,
			    NULL) != ERROR_SUCCESS)
		return;
	WCHAR exe[MAX_PATH];
	DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
	if (n > 0 && n < MAX_PATH)
		RegSetValueExW(key, L"Path", 0, REG_SZ, (const BYTE *)exe, (DWORD)((wcslen(exe) + 1) * sizeof(WCHAR)));
	RegCloseKey(key);
}

/* ------------------------------------------------------------------------- */
/* Before/after test                                                         */
/* ------------------------------------------------------------------------- */

struct render_job {
	struct en_core_params params;
	float *in;
	float *out;
	size_t frames;
	BOOL ok;
};

static void show_test_state(void)
{
	const BOOL busy = A.test_recording || A.test_rendering;
	EnableWindow(A.test_record, !busy);
	EnableWindow(A.test_original, !busy && A.test_samples);
	EnableWindow(A.test_filtered, !busy && A.test_samples);
	EnableWindow(A.test_stop, en_play_active());
}

static void test_record(void)
{
	if (!A.core || !A.engine || en_engine_state(A.engine) != EN_ENGINE_RUNNING) {
		MessageBoxW(A.hwnd, TR("Der Test braucht ein laufendes Mikrofon. Bitte oben Mikrofon und Ausgabe wählen.",
				       "The test needs a running microphone. Please choose microphone and output above."),
			    L"EasyNoise", MB_OK | MB_ICONINFORMATION);
		return;
	}
	en_play_stop();
	if (!en_core_record_start(A.core, TEST_SECONDS * en_core_sample_rate(A.core)))
		return;
	A.test_recording = TRUE;
	SetWindowTextW(A.test_label, TR("Aufnahme läuft - sprich jetzt normal ...", "Recording - talk normally now ..."));
	show_test_state();
}

/* Called by the tick: progress of a running recording. */
static void test_tick(void)
{
	if (A.test_recording && A.core) {
		bool done = false;
		size_t got = en_core_record_progress(A.core, &done);
		if (done) {
			size_t n = 0;
			float *rec = en_core_record_take(A.core, &n);
			A.test_recording = FALSE;
			if (rec) {
				free(A.test_samples);
				A.test_samples = rec;
				A.test_frames = n;
				SetWindowTextW(A.test_label, TR("Fertig. Jetzt \"Original\" und \"Gefiltert\" vergleichen.",
								"Done. Now compare \"Original\" and \"Filtered\"."));
			}
			show_test_state();
		} else {
			WCHAR text[120];
			size_t rate = en_core_sample_rate(A.core);
			swprintf_s(text, 120, TR("Aufnahme läuft - sprich jetzt normal ... %zu s", "Recording - talk normally now ... %zu s"),
				   TEST_SECONDS - (rate ? got / rate : 0));
			SetWindowTextW(A.test_label, text);
		}
		if (!A.engine && A.test_recording) {
			en_core_record_cancel(A.core);
			A.test_recording = FALSE;
			show_test_state();
		}
	}
	if (IsWindowEnabled(A.test_stop) != en_play_active())
		show_test_state();
}

static DWORD WINAPI render_proc(LPVOID param)
{
	struct render_job *job = param;
	job->ok = en_core_render(&job->params, job->in, job->out, job->frames);
	if (!PostMessageW(A.hwnd, WM_APP_RENDERED, 0, (LPARAM)job)) {
		free(job->in);
		free(job->out);
		free(job);
	}
	return 0;
}

static void test_play(BOOL filtered)
{
	if (!A.test_samples || A.test_rendering)
		return;
	const size_t rate = A.core ? en_core_sample_rate(A.core) : 48000;
	if (!filtered) {
		en_play_start(A.test_samples, A.test_frames, rate);
		SetWindowTextW(A.test_label, TR("Spiele das Original ...", "Playing the original ..."));
		show_test_state();
		return;
	}
	struct render_job *job = calloc(1, sizeof(*job));
	if (!job)
		return;
	job->params = make_params();
	job->frames = A.test_frames;
	job->in = malloc(A.test_frames * sizeof(float));
	job->out = malloc(A.test_frames * sizeof(float));
	if (!job->in || !job->out) {
		free(job->in);
		free(job->out);
		free(job);
		return;
	}
	memcpy(job->in, A.test_samples, A.test_frames * sizeof(float));
	en_play_stop();
	A.test_rendering = TRUE;
	SetWindowTextW(A.test_label, TR("Berechne die gefilterte Version ...", "Filtering the recording ..."));
	show_test_state();
	HANDLE t = CreateThread(NULL, 0, render_proc, job, 0, NULL);
	if (!t) {
		A.test_rendering = FALSE;
		free(job->in);
		free(job->out);
		free(job);
		show_test_state();
		return;
	}
	CloseHandle(t);
}

static void on_rendered(struct render_job *job)
{
	A.test_rendering = FALSE;
	if (job->ok) {
		en_play_start(job->out, job->frames, A.core ? en_core_sample_rate(A.core) : 48000);
		SetWindowTextW(A.test_label, TR("Spiele die gefilterte Version (aktuelle Einstellungen) ...",
						"Playing the filtered version (current settings) ..."));
	} else {
		SetWindowTextW(A.test_label, TR("Filtern fehlgeschlagen.", "Filtering failed."));
	}
	free(job->in);
	free(job->out);
	free(job);
	show_test_state();
}

/* ------------------------------------------------------------------------- */
/* Tray menu                                                                 */
/* ------------------------------------------------------------------------- */

static WCHAR g_tray_presets[MAX_PRESETS][64];
static int g_tray_preset_count;

static void tray_menu(void)
{
	HMENU menu = CreatePopupMenu();
	HMENU presets = CreatePopupMenu();
	HMENU voices = CreatePopupMenu();
	if (!menu || !presets || !voices) {
		if (menu)
			DestroyMenu(menu);
		if (presets)
			DestroyMenu(presets);
		if (voices)
			DestroyMenu(voices);
		return;
	}
	const int av = active_voice();
	AppendMenuW(voices, MF_STRING | (!A.cfg.vfx_enabled ? MF_CHECKED : 0), ID_TRAY_VOICE - 1, TR("Normal (aus)", "Normal (off)"));
	for (int i = 0; i < VOICE_COUNT; i++)
		AppendMenuW(voices, MF_STRING | (av == i ? MF_CHECKED : 0), ID_TRAY_VOICE + i, g_german ? g_voices[i].de : g_voices[i].en);
	g_tray_preset_count = preset_names(g_tray_presets, MAX_PRESETS);
	for (int i = 0; i < g_tray_preset_count; i++)
		AppendMenuW(presets, MF_STRING | (_wcsicmp(g_tray_presets[i], A.cfg.preset) == 0 ? MF_CHECKED : 0),
			    ID_TRAY_PRESET + i, g_tray_presets[i]);

	AppendMenuW(menu, MF_STRING, ID_TRAY_OPEN, TR("Öffnen", "Open"));
	AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
	AppendMenuW(menu, MF_STRING | (A.muted ? MF_CHECKED : 0), ID_TRAY_MUTE, TR("Stumm", "Mute"));
	AppendMenuW(menu, MF_STRING | (A.cfg.snd.enabled ? MF_CHECKED : 0), ID_TRAY_TOGGLE,
		    TR("Rauschunterdrückung", "Noise suppression"));
	AppendMenuW(menu, MF_STRING | (A.cfg.snd.eq_enabled ? MF_CHECKED : 0), ID_TRAY_EQ, TR("Equalizer", "Equalizer"));
	AppendMenuW(menu, MF_STRING | (A.cfg.snd.comp || A.cfg.snd.agc ? MF_CHECKED : 0), ID_TRAY_COMP,
		    A.cfg.snd.agc ? TR("Automatische Lautstärke", "Automatic level") : TR("Kompressor", "Compressor"));
	AppendMenuW(menu, MF_POPUP, (UINT_PTR)voices, TR("Stimme", "Voice"));
	AppendMenuW(menu, MF_STRING | (A.cfg.monitor ? MF_CHECKED : 0), ID_TRAY_MONITOR, TR("Mithören", "Listen to yourself"));
	AppendMenuW(menu, MF_POPUP, (UINT_PTR)presets, TR("Preset", "Preset"));
	AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
	AppendMenuW(menu, MF_STRING, ID_TRAY_EXIT, TR("Beenden", "Exit"));

	POINT pt;
	GetCursorPos(&pt);
	SetForegroundWindow(A.hwnd);
	TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, A.hwnd, NULL);
	PostMessageW(A.hwnd, WM_NULL, 0, 0);
	DestroyMenu(menu); /* also destroys the submenus */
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
	if (UI.mini && IsWindowVisible(UI.mini)) {
		static int header_tick;
		SendMessageW(UI.mini_meter, PBM_SETPOS, (WPARAM)level_to_percent(A.shown_out), 0);
		if (++header_tick % 10 == 0) {
			RECT hr = {0, 0, S(MINI_W), S(48)};
			InvalidateRect(UI.mini, &hr, FALSE);
		}
	}

	/* Delay and CPU load, once a second */
	{
		static ULONGLONG last_ms;
		static ULONGLONG last_cpu;
		ULONGLONG now = GetTickCount64();
		if (now - last_ms >= 1000) {
			FILETIME c, x, k, u;
			ULONGLONG cpu = 0;
			if (GetProcessTimes(GetCurrentProcess(), &c, &x, &k, &u))
				cpu = (((ULONGLONG)k.dwHighDateTime << 32) | k.dwLowDateTime) +
				      (((ULONGLONG)u.dwHighDateTime << 32) | u.dwLowDateTime);
			SYSTEM_INFO si;
			GetSystemInfo(&si);
			double load = 0.0;
			if (last_ms && now > last_ms)
				load = (double)(cpu - last_cpu) / 10000.0 / (double)(now - last_ms) / (double)si.dwNumberOfProcessors * 100.0;
			last_ms = now;
			last_cpu = cpu;
			WCHAR text[128];
			if (A.core && A.engine && en_engine_state(A.engine) == EN_ENGINE_RUNNING) {
				struct en_core_stats st;
				en_core_get_stats(A.core, &st);
				const int ms = (int)(st.latency * 1000 / en_core_sample_rate(A.core)) + en_engine_device_latency_ms(A.engine);
				swprintf_s(text, 128, TR("Verzögerung ≈ %d ms · CPU %.1f %%", "Delay ≈ %d ms · CPU %.1f %%"), ms, load);
			} else {
				swprintf_s(text, 128, TR("CPU %.1f %%", "CPU %.1f %%"), load);
			}
			SetWindowTextW(A.latency_label, text);
		}
	}

	/* Monitor */
	if (A.monitor && !A.monitor_failed) {
		const enum en_engine_state ms = en_monitor_state(A.monitor);
		if (ms == EN_ENGINE_FAILED) {
			A.monitor_failed = TRUE;
			A.monitor_failed_at = GetTickCount64();
			if (!A.monitor_complained) { /* once, not at every try */
				WCHAR err[256], text[400];
				en_monitor_error(A.monitor, err, 256);
				swprintf_s(text, 400, TR("Mithören geht gerade nicht: %ls\r\nStartet von selbst wieder, sobald das Gerät da ist.",
							 "Listening does not work right now: %ls\r\nStarts again by itself once the device is there."), err);
				set_status(text);
				A.monitor_complained = TRUE;
			}
		} else if (ms == EN_ENGINE_RUNNING && A.monitor_complained) {
			A.monitor_complained = FALSE;
			set_status(TR("Mithören läuft wieder.", "Listening works again."));
			en_log(L"monitor running again");
		}
	}
	if (A.monitor_failed && A.cfg.monitor && GetTickCount64() - A.monitor_failed_at >= RETRY_MS)
		monitor_apply();

	/* The Stream Deck (plugin) vanished while its push-to-talk key was
	 * held: its release never arrives, so do not leave the mic open. */
	if (A.ptt_remote && GetTickCount64() - A.remote_seen_at >= PTT_REMOTE_TIMEOUT_MS) {
		en_log(L"Stream Deck plugin silent, push-to-talk released");
		on_remote(REMOTE_PTT_UP);
	}

	if (A.bleep && GetTickCount64() - A.remote_seen_at >= PTT_REMOTE_TIMEOUT_MS) {
		en_log(L"Stream Deck plugin silent, censor tone off");
		on_remote(REMOTE_BLEEP_UP);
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
				refresh_devices_if_changed();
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
			if (sel >= 0 && (sel < EN_CHANNEL_FIRST || A.input_channels > 0)) {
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
				A.cfg.snd.enabled = !A.cfg.snd.enabled;
			else
				A.cfg.snd.enabled = SendMessageW(A.enabled_check, BM_GETCHECK, 0, 0) == BST_CHECKED;
			SendMessageW(A.enabled_check, BM_SETCHECK, A.cfg.snd.enabled ? BST_CHECKED : BST_UNCHECKED, 0);
			push_params();
			tray_update(NIM_MODIFY);
			schedule_save();
		}
		break;
	case ID_POST_FILTER:
		if (code == BN_CLICKED) {
			A.cfg.snd.post_filter = SendMessageW(A.post_check, BM_GETCHECK, 0, 0) == BST_CHECKED;
			push_params();
			schedule_save();
		}
		break;
	case ID_EQ_ENABLED:
		if (code == BN_CLICKED) {
			A.cfg.snd.eq_enabled = SendMessageW(A.eq_check, BM_GETCHECK, 0, 0) == BST_CHECKED;
			enable_eq_controls();
			push_params();
			schedule_save();
		}
		break;
	case ID_EQ_LOW_CUT:
		if (code == BN_CLICKED) {
			A.cfg.snd.eq_low_cut = SendMessageW(A.low_cut_check, BM_GETCHECK, 0, 0) == BST_CHECKED;
			push_params();
			schedule_save();
		}
		break;
	case ID_GATE:
		if (code == BN_CLICKED) {
			A.cfg.snd.gate = SendMessageW(A.gate_check, BM_GETCHECK, 0, 0) == BST_CHECKED;
			enable_dyn_controls();
			sound_changed();
		}
		break;
	case ID_COMP:
	case ID_TRAY_COMP:
		if (id == ID_TRAY_COMP || code == BN_CLICKED) {
			if (id == ID_TRAY_COMP && A.cfg.snd.agc)
				A.cfg.snd.agc = FALSE; /* the level tile: switches off whichever is on */
			else if (id == ID_TRAY_COMP)
				A.cfg.snd.comp = !A.cfg.snd.comp;
			else
				A.cfg.snd.comp = SendMessageW(A.comp_check, BM_GETCHECK, 0, 0) == BST_CHECKED;
			if (A.cfg.snd.comp)
				A.cfg.snd.agc = FALSE;
			SendMessageW(A.comp_check, BM_SETCHECK, A.cfg.snd.comp ? BST_CHECKED : BST_UNCHECKED, 0);
			SendMessageW(A.agc_check, BM_SETCHECK, A.cfg.snd.agc ? BST_CHECKED : BST_UNCHECKED, 0);
			enable_dyn_controls();
			sound_changed();
		}
		break;
	case ID_AGC:
		if (code == BN_CLICKED) {
			A.cfg.snd.agc = SendMessageW(A.agc_check, BM_GETCHECK, 0, 0) == BST_CHECKED;
			if (A.cfg.snd.agc)
				A.cfg.snd.comp = FALSE; /* one or the other */
			SendMessageW(A.comp_check, BM_SETCHECK, A.cfg.snd.comp ? BST_CHECKED : BST_UNCHECKED, 0);
			enable_dyn_controls();
			sound_changed();
			set_status(A.cfg.snd.agc ? TR("Automatische Lautstärke an (Kompressor aus).", "Automatic level on (compressor off).")
						 : TR("Automatische Lautstärke aus.", "Automatic level off."));
		}
		break;
	case ID_LIMITER:
		if (code == BN_CLICKED) {
			A.cfg.snd.limiter = SendMessageW(A.limiter_check, BM_GETCHECK, 0, 0) == BST_CHECKED;
			sound_changed();
		}
		break;
	case ID_VFX_ENABLED:
	case ID_TRAY_VFX:
		if (id == ID_TRAY_VFX || code == BN_CLICKED) {
			if (id == ID_TRAY_VFX)
				A.cfg.vfx_enabled = !A.cfg.vfx_enabled;
			else
				A.cfg.vfx_enabled = SendMessageW(A.vfx_check, BM_GETCHECK, 0, 0) == BST_CHECKED;
			SendMessageW(A.vfx_check, BM_SETCHECK, A.cfg.vfx_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
			show_vfx_state();
			sound_changed();
		}
		break;
	case ID_MONITOR:
	case ID_TRAY_MONITOR:
		if (id == ID_TRAY_MONITOR || code == BN_CLICKED) {
			A.cfg.monitor = id == ID_TRAY_MONITOR ? !A.cfg.monitor
							       : SendMessageW(A.monitor_check, BM_GETCHECK, 0, 0) == BST_CHECKED;
			SendMessageW(A.monitor_check, BM_SETCHECK, A.cfg.monitor ? BST_CHECKED : BST_UNCHECKED, 0);
			A.monitor_complained = FALSE;
			monitor_apply();
			schedule_save();
		}
		break;
	case ID_MONITOR_COMBO:
		if (code == CBN_SELCHANGE) {
			int sel = (int)SendMessageW(A.monitor_combo, CB_GETCURSEL, 0, 0);
			if (sel <= 0 || sel > A.outputs.count)
				A.cfg.monitor_id[0] = 0;
			else
				wcscpy_s(A.cfg.monitor_id, EN_DEV_ID_LEN, A.outputs.dev[sel - 1].id);
			A.monitor_complained = FALSE;
			if (A.cfg.monitor)
				monitor_apply();
			schedule_save();
		}
		break;
	case ID_LOW_LATENCY:
		if (code == BN_CLICKED) {
			A.cfg.low_latency = SendMessageW(A.low_latency_check, BM_GETCHECK, 0, 0) == BST_CHECKED;
			en_core_set_low_latency(A.core, A.cfg.low_latency);
			en_engine_set_low_latency(A.engine, A.cfg.low_latency);
			en_log(L"low latency %ls", A.cfg.low_latency ? L"on" : L"off");
			schedule_save();
		}
		break;
	case ID_THEME:
		if (code == CBN_SELCHANGE) {
			A.cfg.theme = clamp_int((int)SendMessageW(A.theme_combo, CB_GETCURSEL, 0, 0), 0, 2);
			theme_apply();
			schedule_save();
		}
		break;
	case ID_VFX_EFFECT:
		if (code == CBN_SELCHANGE) {
			int sel = (int)SendMessageW(A.vfx_combo, CB_GETCURSEL, 0, 0);
			A.cfg.vfx_effect = clamp_int(sel, 0, EN_VFX_EFFECT_COUNT - 1);
			sound_changed();
		}
		break;
	case ID_TRAY_EQ:
		A.cfg.snd.eq_enabled = !A.cfg.snd.eq_enabled;
		SendMessageW(A.eq_check, BM_SETCHECK, A.cfg.snd.eq_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
		enable_eq_controls();
		sound_changed();
		break;
	case ID_MUTE:
	case ID_TRAY_MUTE:
		if (id == ID_TRAY_MUTE || code == BN_CLICKED)
			set_muted(!A.muted);
		break;
	case ID_HOTKEY_MODE:
		if (code == CBN_SELCHANGE) {
			int sel = (int)SendMessageW(A.hotkey_mode_combo, CB_GETCURSEL, 0, 0);
			A.cfg.hotkey_mode = clamp_int(sel, HOTKEY_OFF, HOTKEY_PTT);
			EnableWindow(A.hotkey_ctrl, A.cfg.hotkey_mode != HOTKEY_OFF);
			hotkey_apply();
			schedule_save();
		}
		break;
	case ID_HOTKEY:
		if (code == EN_CHANGE) {
			A.cfg.hotkey = (int)(WORD)SendMessageW(A.hotkey_ctrl, HKM_GETHOTKEY, 0, 0);
			hotkey_apply();
			schedule_save();
		}
		break;
	case ID_PRESET_COMBO:
		if (code == CBN_SELCHANGE) {
			int sel = (int)SendMessageW(A.preset_combo, CB_GETCURSEL, 0, 0);
			WCHAR name[64] = L"";
			if (sel >= 0 && SendMessageW(A.preset_combo, CB_GETLBTEXTLEN, (WPARAM)sel, 0) < 64)
				SendMessageW(A.preset_combo, CB_GETLBTEXT, (WPARAM)sel, (LPARAM)name);
			if (name[0])
				apply_preset(name);
		}
		break;
	case ID_PRESET_SAVE:
		if (code == BN_CLICKED)
			preset_save_current();
		break;
	case ID_PRESET_DELETE:
		if (code == BN_CLICKED)
			preset_delete_current();
		break;
	case ID_TEST_RECORD:
		if (code == BN_CLICKED)
			test_record();
		break;
	case ID_TEST_ORIGINAL:
	case ID_TEST_FILTERED:
		if (code == BN_CLICKED)
			test_play(id == ID_TEST_FILTERED);
		break;
	case ID_TEST_STOP:
		if (code == BN_CLICKED) {
			en_play_stop();
			show_test_state();
		}
		break;
	case ID_AUTOSTART:
		if (code == BN_CLICKED) {
			A.cfg.autostart = SendMessageW(A.autostart_check, BM_GETCHECK, 0, 0) == BST_CHECKED;
			start_bg_job(JOB_AUTOSTART, A.cfg.autostart, FALSE);
			schedule_save();
		}
		break;
	case ID_DECK_AUTO:
		if (code == BN_CLICKED) {
			A.cfg.deck_auto = SendMessageW(A.deck_check, BM_GETCHECK, 0, 0) == BST_CHECKED;
			schedule_save();
			if (A.cfg.deck_auto)
				start_bg_job(JOB_DECK, FALSE, TRUE);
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
	case ID_MUTE_BIG:
		set_muted(!A.muted);
		break;
	case ID_PITCH_MINUS:
	case ID_PITCH_PLUS:
		pitch_step(id == ID_PITCH_PLUS ? 1 : -1);
		break;
	default:
		if (id > ID_NAV && id < ID_NAV + PAGE_COUNT) {
			show_page(id - ID_NAV);
		} else if (id >= ID_TILE && id < ID_TILE + 4) {
			static const int cmds[4] = {ID_TRAY_TOGGLE, ID_TRAY_EQ, ID_TRAY_COMP, ID_TRAY_VFX};
			on_command(MAKEWPARAM(cmds[id - ID_TILE], 0), 0);
		} else if (id >= ID_VOICE_TILE && id < ID_VOICE_TILE + VOICE_COUNT) {
			select_voice(id - ID_VOICE_TILE);
		} else if (id >= ID_TRAY_PRESET && id < ID_TRAY_PRESET + g_tray_preset_count)
			apply_preset(g_tray_presets[id - ID_TRAY_PRESET]);
		else if (id >= ID_TRAY_VOICE - 1 && id < ID_TRAY_VOICE + VOICE_COUNT)
			select_voice(id - ID_TRAY_VOICE);
		break;
	}
	ui_refresh();
	return 0;
}

static void sound_changed(void)
{
	push_params();
	tray_update(NIM_MODIFY);
	schedule_save();
}

static void on_hscroll(LPARAM lparam)
{
	HWND slider = (HWND)lparam;
	if (slider == A.atten_slider) {
		A.cfg.snd.atten = clamp_int(slider_pos(slider), ATTEN_MIN, ATTEN_MAX);
		show_atten_text();
	} else if (slider == A.vfx_slider) {
		A.cfg.vfx_pitch = clamp_int(slider_pos(slider), -EN_VFX_PITCH_RANGE, EN_VFX_PITCH_RANGE);
		show_vfx_state();
	} else if (slider == A.gate_slider) {
		A.cfg.snd.gate_db = clamp_int(slider_pos(slider), GATE_MIN, GATE_MAX);
		show_dyn_text();
	} else if (slider == A.comp_slider) {
		A.cfg.snd.comp_strength = clamp_int(slider_pos(slider), COMP_MIN, COMP_MAX);
		show_dyn_text();
	} else if (slider == A.makeup_slider) {
		A.cfg.snd.comp_makeup = clamp_int(slider_pos(slider), 0, MAKEUP_MAX);
		show_dyn_text();
	} else if (slider == A.agc_slider) {
		A.cfg.snd.agc_target = clamp_int(slider_pos(slider), AGC_MIN, AGC_MAX);
		show_dyn_text();
	} else {
		for (int i = 0; i < 4; i++) {
			if (slider == A.eq_slider[i]) {
				*eq_value_ptr(i) = clamp_int(slider_pos(slider), -EQ_RANGE, EQ_RANGE);
				show_eq_text(i);
			}
		}
	}
	push_params();
	schedule_save();
}


/* ------------------------------------------------------------------------- */
/* Background jobs: autostart, Stream Deck plugin                            */
/* ------------------------------------------------------------------------- */

struct bg_job {
	int kind;
	BOOL autostart;        /* in: wanted (JOB_AUTOSTART, JOB_STARTUP: as configured) */
	BOOL deck;             /* in: also look after the Stream Deck plugin */
	BOOL autostart_result; /* out: autostart is on */
	BOOL autostart_fast;   /* out: by the scheduled task */
	enum en_deck_result deck_result;
	BOOL deck_restart;                /* out: Stream Deck must restart for new keys */
	WCHAR deck_error[256];
};

static DWORD WINAPI bg_job_proc(LPVOID param)
{
	struct bg_job *job = param;
	HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
	if (job->kind == JOB_STARTUP) {
		/* Also picks up the Run entry the installer writes, and moves an
		 * older autostart over to the faster task. Keeps the task's path
		 * current if EasyNoise was moved. */
		BOOL on = job->autostart || run_key_exists();
		if (!on)
			on = autostart_task_exists();
		if (on) {
			job->autostart_fast = autostart_apply(TRUE);
			job->autostart_result = TRUE;
		}
	} else if (job->kind == JOB_AUTOSTART) {
		job->autostart_fast = autostart_apply(job->autostart);
		job->autostart_result = job->autostart;
	}
	job->deck_result = EN_DECK_UP_TO_DATE;
	if (job->deck) {
		job->deck_result = en_deck_install(FALSE, job->deck_error, ARRAYSIZE(job->deck_error));
		job->deck_restart = en_deck_restart_hint();
	}
	if (SUCCEEDED(com))
		CoUninitialize();
	if (!PostMessageW(A.hwnd, WM_APP_BG_DONE, 0, (LPARAM)job))
		free(job);
	return 0;
}

static void start_bg_job(int kind, BOOL autostart, BOOL deck)
{
	struct bg_job *job = calloc(1, sizeof(*job));
	if (!job)
		return;
	job->kind = kind;
	job->autostart = autostart;
	job->deck = deck;
	HANDLE t = CreateThread(NULL, 0, bg_job_proc, job, 0, NULL);
	if (t)
		CloseHandle(t);
	else
		free(job);
}

static void tray_balloon(const WCHAR *title, const WCHAR *text);

static void on_bg_done(struct bg_job *job)
{
	if (job->kind != JOB_DECK && job->autostart_result != A.cfg.autostart) {
		A.cfg.autostart = job->autostart_result;
		SendMessageW(A.autostart_check, BM_SETCHECK, A.cfg.autostart ? BST_CHECKED : BST_UNCHECKED, 0);
		schedule_save();
	}
	if (job->deck_result == EN_DECK_INSTALLED && job->deck_restart) {
		tray_balloon(L"EasyNoise", TR("Stream-Deck-Plugin aktualisiert. Starte Stream Deck einmal neu, damit neue Tasten erscheinen.",
					      "Stream Deck plugin updated. Restart Stream Deck once to see new keys."));
		set_status(TR("Stream-Deck-Plugin aktualisiert – Stream Deck einmal neu starten.",
			      "Stream Deck plugin updated – restart Stream Deck once."));
	} else if (job->deck_result == EN_DECK_INSTALLED) {
		tray_balloon(L"EasyNoise", TR("Stream-Deck-Plugin installiert. Die EasyNoise-Tasten findest du in Stream Deck rechts in der Liste.",
					      "Stream Deck plugin installed. The EasyNoise keys are in Stream Deck's action list."));
		set_status(TR("Stream-Deck-Plugin installiert.", "Stream Deck plugin installed."));
	} else if (job->deck_result == EN_DECK_FAILED) {
		WCHAR text[400];
		swprintf_s(text, 400, TR("Stream-Deck-Plugin: %ls", "Stream Deck plugin: %ls"), job->deck_error);
		set_status(text);
	} else if (job->deck_result == EN_DECK_NO_STREAMDECK && job->kind == JOB_DECK) {
		set_status(TR("Die Stream-Deck-Software ist nicht installiert.", "The Stream Deck software is not installed."));
	}
	free(job);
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
	InvalidateRect(A.hwnd, NULL, FALSE); /* sidebar */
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

static void download_progress(int percent, void *context)
{
	(void)context;
	PostMessageW(A.hwnd, WM_APP_PROGRESS, (WPARAM)percent, 0);
}

static void on_progress(int percent)
{
	WCHAR text[80];
	percent = clamp_int(percent, 0, 100);
	show_progress(percent);
	swprintf_s(text, 80, percent >= 100 ? TR("Update geladen, wird geprüft ... %d %%", "Update downloaded, checking it ... %d %%")
					    : TR("Lade Update ... %d %%", "Downloading update ... %d %%"), percent);
	set_status(text);
}

static DWORD WINAPI update_download_proc(LPVOID param)
{
	struct download_job *job = param;
	job->ok = en_update_download(&job->release, job->path, MAX_PATH, job->error, ARRAYSIZE(job->error),
				     download_progress, NULL);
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
	on_progress(0);
	show_version_state();
	HANDLE thread = CreateThread(NULL, 0, update_download_proc, job, 0, NULL);
	if (!thread) {
		en_release_clear(&job->release);
		free(job);
		A.update_busy = FALSE;
		show_progress(-1);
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
	show_progress(-1);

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

/* ------------------------------------------------------------------------- */
/* Mini window at the tray                                                   */
/* ------------------------------------------------------------------------- */


static void fill_mini_presets(void);

static void create_mini_controls(void)
{
	UI.parent = UI.mini;
	UI.create_page = PAGE_ALL;
	UI.mini_meter = make_control(PROGRESS_CLASSW, L"", PBS_SMOOTH, 16, 56, 308, 8, -1);
	SendMessageW(UI.mini_meter, PBM_SETRANGE32, 0, 100);
	UI.mini_mute = make_button(TR("Stummschalten", "Mute"), 16, 76, 308, 52, ID_MINI_MUTE);
	set_kind(UI.mini_mute, KIND_BIGMUTE, 0);
	for (int i = 0; i < 4; i++) {
		UI.mini_tiles[i] = make_button(L"", 16 + (i % 2) * 158, 140 + (i / 2) * 60, 150, 52, ID_MINI_TILE + i);
		set_kind(UI.mini_tiles[i], KIND_TILE, i);
	}
	for (int i = 0; i <= VOICE_COUNT && i < 12; i++) {
		const WCHAR *name = i == 0 ? TR("Normal", "Normal") : (g_german ? g_voices[i - 1].de : g_voices[i - 1].en);
		UI.mini_chips[i] = make_button(name, 16 + (i % 4) * 78, 290 + (i / 4) * 36, 72, 30, ID_MINI_CHIP + i);
		set_kind(UI.mini_chips[i], KIND_CHIP, i);
	}
	UI.mini_preset = make_control(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 80, 400, 244, 300, ID_MINI_PRESET);
	make_button(TR("Großes Fenster", "Open window"), 16, 436, 150, 28, ID_MINI_OPEN);
	make_button(TR("Beenden", "Exit"), 174, 436, 150, 28, ID_MINI_EXIT);
	UI.parent = NULL;
}

static void paint_mini(HDC dc, const RECT *client)
{
	fill_round(dc, client, UI.p.card, UI.p.border, S(2));
	DrawIconEx(dc, S(16), S(16), A.icon_small, S(20), S(20), 0, NULL, DI_NORMAL);
	RECT name = {S(44), S(12), S(200), S(40)};
	draw_text(dc, UI.bold, UI.p.text, L"EasyNoise", name, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
	const BOOL running = A.engine && en_engine_state(A.engine) == EN_ENGINE_RUNNING;
	RECT st = {S(180), S(12), S(324), S(40)};
	draw_text(dc, UI.tiny, A.sent_muted ? UI.p.mute : (running ? UI.p.meter : UI.p.dim),
		  A.sent_muted ? TR("● Stumm", "● Muted") : (running ? TR("● Läuft", "● Running") : TR("○ Wartet", "○ Waiting")), st,
		  DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
	RECT vl = {S(16), S(266), S(324), S(286)};
	draw_text(dc, UI.tiny, UI.p.dim, TR("Stimme", "Voice"), vl, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
	RECT pl = {S(16), S(400), S(80), S(426)};
	draw_text(dc, UI.tiny, UI.p.dim, L"Preset", pl, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
}

static void hide_mini(void)
{
	if (UI.mini && IsWindowVisible(UI.mini)) {
		ShowWindow(UI.mini, SW_HIDE);
		UI.mini_hidden_at = GetTickCount64();
	}
}

static void show_mini(void)
{
	if (!UI.mini)
		return;
	if (IsWindowVisible(UI.mini)) {
		hide_mini();
		return;
	}
	/* The click that closed it (by taking the focus) must not reopen it. */
	if (GetTickCount64() - UI.mini_hidden_at < 300)
		return;
	fill_mini_presets();
	const int w = S(MINI_W), h = S(MINI_H);
	RECT icon = {0};
	NOTIFYICONIDENTIFIER nii;
	memset(&nii, 0, sizeof(nii));
	nii.cbSize = sizeof(nii);
	nii.hWnd = A.hwnd;
	nii.uID = TRAY_ID;
	POINT anchor;
	if (SUCCEEDED(Shell_NotifyIconGetRect(&nii, &icon))) {
		anchor.x = (icon.left + icon.right) / 2;
		anchor.y = icon.top;
	} else {
		GetCursorPos(&anchor);
	}
	MONITORINFO mi;
	mi.cbSize = sizeof(mi);
	GetMonitorInfoW(MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST), &mi);
	const RECT work = mi.rcWork;
	int x = anchor.x - w / 2, y = work.bottom - h - S(12);
	if (anchor.y < work.top + (work.bottom - work.top) / 2) /* taskbar at the top */
		y = work.top + S(12);
	if (x + w > work.right - S(12))
		x = work.right - S(12) - w;
	if (x < work.left + S(12))
		x = work.left + S(12);
	SetWindowPos(UI.mini, HWND_TOPMOST, x, y, w, h, SWP_SHOWWINDOW);
	SendMessageW(UI.mini_meter, PBM_SETPOS, 0, 0);
	ui_refresh();
	SetForegroundWindow(UI.mini);
}

static void fill_mini_presets(void)
{
	static WCHAR names[MAX_PRESETS][64];
	int n = preset_names(names, MAX_PRESETS);
	SendMessageW(UI.mini_preset, CB_RESETCONTENT, 0, 0);
	int sel = -1;
	for (int i = 0; i < n; i++) {
		SendMessageW(UI.mini_preset, CB_ADDSTRING, 0, (LPARAM)names[i]);
		if (_wcsicmp(names[i], A.cfg.preset) == 0)
			sel = i;
	}
	SendMessageW(UI.mini_preset, CB_SETCURSEL, (WPARAM)sel, 0);
}

static void select_voice(int i);
static void set_muted(BOOL m);
static void apply_preset(const WCHAR *name);

static LRESULT CALLBACK mini_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
	switch (message) {
	case WM_ACTIVATE:
		if (LOWORD(wparam) == WA_INACTIVE)
			hide_mini();
		return 0;
	case WM_ERASEBKGND:
		return 1;
	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC dc = BeginPaint(hwnd, &ps);
		RECT rc;
		GetClientRect(hwnd, &rc);
		paint_mini(dc, &rc);
		EndPaint(hwnd, &ps);
		return 0;
	}
	case WM_CTLCOLORSTATIC:
	case WM_CTLCOLORBTN:
	case WM_CTLCOLOREDIT:
	case WM_CTLCOLORLISTBOX: {
		LRESULT r = theme_ctlcolor(message, (HDC)wparam, (HWND)lparam);
		if (r)
			return r;
		break;
	}
	case WM_NOTIFY:
		if (((NMHDR *)lparam)->code == NM_CUSTOMDRAW)
			return theme_custom_draw((NMHDR *)lparam);
		break;
	case WM_KEYDOWN:
		if (wparam == VK_ESCAPE)
			hide_mini();
		return 0;
	case WM_COMMAND: {
		const int id = LOWORD(wparam), code = HIWORD(wparam);
		if (id == ID_MINI_MUTE) {
			set_muted(!A.muted);
		} else if (id >= ID_MINI_TILE && id < ID_MINI_TILE + 4) {
			static const int cmds[4] = {ID_TRAY_TOGGLE, ID_TRAY_EQ, ID_TRAY_COMP, ID_TRAY_VFX};
			on_command(MAKEWPARAM(cmds[id - ID_MINI_TILE], 0), 0);
		} else if (id >= ID_MINI_CHIP && id < ID_MINI_CHIP + 12) {
			const int i = id - ID_MINI_CHIP;
			if (i == 0) {
				if (A.cfg.vfx_enabled)
					on_command(MAKEWPARAM(ID_TRAY_VFX, 0), 0);
			} else {
				select_voice(i - 1);
			}
		} else if (id == ID_MINI_PRESET && code == CBN_SELCHANGE) {
			int sel = (int)SendMessageW(UI.mini_preset, CB_GETCURSEL, 0, 0);
			WCHAR name[64] = L"";
			if (sel >= 0 && SendMessageW(UI.mini_preset, CB_GETLBTEXTLEN, (WPARAM)sel, 0) < 64)
				SendMessageW(UI.mini_preset, CB_GETLBTEXT, (WPARAM)sel, (LPARAM)name);
			if (name[0])
				apply_preset(name);
		} else if (id == ID_MINI_OPEN) {
			hide_mini();
			show_window();
		} else if (id == ID_MINI_EXIT) {
			hide_mini();
			PostMessageW(A.hwnd, WM_COMMAND, MAKEWPARAM(ID_TRAY_EXIT, 0), 0);
		}
		ui_refresh();
		return 0;
	}
	default:
		break;
	}
	return DefWindowProcW(hwnd, message, wparam, lparam);
}

static void create_mini(void)
{
	WNDCLASSEXW wc;
	memset(&wc, 0, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.lpfnWndProc = mini_proc;
	wc.hInstance = A.instance;
	wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
	wc.lpszClassName = MINI_CLASS;
	if (!RegisterClassExW(&wc))
		return;
	UI.mini = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, MINI_CLASS, L"EasyNoise", WS_POPUP | WS_CLIPCHILDREN, 0, 0,
				  S(MINI_W), S(MINI_H), A.hwnd, NULL, A.instance, NULL);
	if (!UI.mini)
		return;
	/* Rounded corners and a shadow on Windows 11 (33 = corner preference). */
	int round = 2;
	DwmSetWindowAttribute(UI.mini, 33, &round, sizeof(round));
	create_mini_controls();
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
	case WM_CTLCOLORSTATIC:
	case WM_CTLCOLORBTN:
	case WM_CTLCOLOREDIT:
	case WM_CTLCOLORLISTBOX: {
		LRESULT r = theme_ctlcolor(message, (HDC)wparam, (HWND)lparam);
		if (r)
			return r;
		break;
	}
	case WM_ERASEBKGND:
		return 1;
	case WM_PAINT: {
		/* drawn off-screen first: no flicker */
		PAINTSTRUCT ps;
		HDC dc = BeginPaint(hwnd, &ps);
		RECT rc;
		GetClientRect(hwnd, &rc);
		HDC mem = CreateCompatibleDC(dc);
		HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
		HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
		paint_main(mem, &rc);
		BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
		SelectObject(mem, old);
		DeleteObject(bmp);
		DeleteDC(mem);
		EndPaint(hwnd, &ps);
		return 0;
	}
	case WM_VSCROLL:
		on_hscroll(lparam);
		ui_refresh();
		return 0;
	case WM_NOTIFY:
		if (((NMHDR *)lparam)->code == NM_CUSTOMDRAW)
			return theme_custom_draw((NMHDR *)lparam);
		break;
	case WM_SETTINGCHANGE:
		if (A.cfg.theme == 0 && lparam && wcscmp((const WCHAR *)lparam, L"ImmersiveColorSet") == 0)
			theme_apply();
		break;
	case WM_HSCROLL:
		on_hscroll(lparam);
		ui_refresh();
		return 0;
	case WM_TIMER:
		if (wparam == TIMER_TICK) {
			on_tick();
			test_tick();
			check_hotkey_ctrl();
		} else if (wparam == TIMER_PTT) {
			poll_ptt();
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
			monitor_apply();
			/* After a while without trouble the update counts as good. */
			SetTimer(hwnd, TIMER_HEALTHY, HEALTHY_AFTER_MS, NULL);
		}
		SetTimer(hwnd, TIMER_UPDATE_CHECK, FIRST_UPDATE_CHECK_MS, NULL);
		return 0;
	case WM_APP_PROGRESS:
		on_progress((int)wparam);
		return 0;
	case WM_APP_UPDATE_CHECKED:
		on_update_checked((struct update_job *)lparam);
		return 0;
	case WM_APP_UPDATE_DOWNLOADED:
		on_update_downloaded((struct download_job *)lparam);
		return 0;
	case WM_HOTKEY:
		if (wparam == HOTKEY_ID && A.cfg.hotkey_mode == HOTKEY_TOGGLE)
			set_muted(!A.muted);
		return 0;
	case WM_APP_REMOTE:
		return on_remote(wparam);
	case WM_APP_BG_DONE:
		on_bg_done((struct bg_job *)lparam);
		return 0;
	case WM_APP_RENDERED:
		on_rendered((struct render_job *)lparam);
		return 0;
	case WM_APP_QUIT:
		A.quitting = TRUE;
		DestroyWindow(hwnd);
		return 0;
	case WM_APP_TRAY:
		if (LOWORD(lparam) == 0x405) { /* NIN_BALLOONUSERCLICK */
			show_window();
			offer_update();
		} else if (LOWORD(lparam) == WM_LBUTTONUP) {
			show_mini();
		} else if (LOWORD(lparam) == WM_LBUTTONDBLCLK) {
			hide_mini();
			show_window();
		}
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
		KillTimer(hwnd, TIMER_PTT);
		UnregisterHotKey(hwnd, HOTKEY_ID);
		en_play_stop();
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
			else if (wcsncmp(argv[i], L"--page=", 7) == 0)
				A.start_page = _wtoi(argv[i] + 7);
			else if (wcscmp(argv[i], L"--mini") == 0)
				A.start_mini = TRUE;
			else if (wcscmp(argv[i], L"--updated") == 0)
				A.updated_start = TRUE;
			else if (wcsncmp(argv[i], L"--rolledback=", 13) == 0)
				wcsncpy_s(A.rolled_back_from, 32, argv[i] + 13, _TRUNCATE);
			else if (wcscmp(argv[i], L"--install-streamdeck") == 0) {
				/* Used by the installer: always copies the plugin. */
				en_log_open();
				WCHAR error[256];
				enum en_deck_result r = en_deck_install(TRUE, error, 256);
				LocalFree(argv);
				return r == EN_DECK_INSTALLED || r == EN_DECK_UP_TO_DATE ? 0 : (r == EN_DECK_NO_STREAMDECK ? 2 : 1);
			} else if (wcscmp(argv[i], L"--quit") == 0) {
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

	INITCOMMONCONTROLSEX icc = {sizeof(icc), ICC_BAR_CLASSES | ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES | ICC_HOTKEY_CLASS};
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
	A.icon_muted = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(2), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
					 GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);

	WNDCLASSEXW wc;
	memset(&wc, 0, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.lpfnWndProc = window_proc;
	wc.hInstance = instance;
	wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
	wc.hbrBackground = NULL; /* WM_ERASEBKGND, light or dark */
	wc.lpszClassName = WINDOW_CLASS;
	wc.hIcon = A.icon_big;
	wc.hIconSm = A.icon_small;
	if (!RegisterClassExW(&wc)) {
		MessageBoxW(NULL, L"RegisterClassEx failed", APP_NAME, MB_ICONERROR);
		return 1;
	}

	const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
	RECT rect = {0, 0, S(WINDOW_W), S(WINDOW_H)};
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

	ui_fonts();
	create_controls();
	create_mini();
	{
		/* Fit the window to the controls. */
		RECT fit = {0, 0, S(WINDOW_W), S(A_content_height)};
		AdjustWindowRect(&fit, style, FALSE);
		const int fw = fit.right - fit.left, fh = fit.bottom - fit.top;
		const int fx = (GetSystemMetrics(SM_CXSCREEN) - fw) / 2, fy = (GetSystemMetrics(SM_CYSCREEN) - fh) / 2;
		SetWindowPos(hwnd, NULL, fx > 0 ? fx : 0, fy > 0 ? fy : 0, fw, fh, SWP_NOZORDER | SWP_NOACTIVATE);
	}
	refresh_devices();
	load_controls();
	theme_apply();
	show_page(A.start_page);
	hotkey_apply();
	register_path();
	/* Autostart check/migration and the Stream Deck plugin, in the
	 * background (they start other programs). */
	start_bg_job(JOB_STARTUP, A.cfg.autostart, A.cfg.deck_auto);
	set_status(TR("Lade KI-Modell ...", "Loading AI model ..."));
	tray_update(NIM_ADD);
	SetTimer(hwnd, TIMER_TICK, TICK_MS, NULL);

	if (!A.start_hidden) {
		ShowWindow(hwnd, show);
		UpdateWindow(hwnd);
	}
	if (A.start_mini)
		show_mini();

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
	if (A.monitor)
		en_monitor_stop(A.monitor);
	A.monitor = NULL;
	en_play_stop();
	if (!en_audio_abandoned())
		en_core_free(A.core);
	free(A.test_samples);
	if (A.font)
		DeleteObject(A.font);
	if (SUCCEEDED(com))
		CoUninitialize();
	if (mutex)
		CloseHandle(mutex);
	return (int)msg.wParam;
}
