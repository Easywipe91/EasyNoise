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

#include <stddef.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_win.h"
#include "deck_install.h"
#include <dwmapi.h>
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
	ID_TRAY_VOICE = 400, /* + voice index; ID_TRAY_VOICE - 1 = off */
	ID_TRAY_PRESET = 300, /* + preset index */
};

enum { REMOTE_QUERY, REMOTE_TOGGLE_MUTE, REMOTE_PTT_DOWN, REMOTE_PTT_UP, REMOTE_TOGGLE_FILTER, REMOTE_NEXT_PRESET, REMOTE_TOGGLE_VOICEFX };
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
};

#define GATE_MIN -80
#define GATE_MAX -10
#define COMP_MIN 1
#define COMP_MAX 10
#define MAKEUP_MAX 18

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
}

/* ------------------------------------------------------------------------- */
/* Autostart                                                                 */
/* ------------------------------------------------------------------------- */

/* A task in the Windows task scheduler starts EasyNoise right at sign-in;
 * entries in the "Run" key are started noticeably later by Windows. Normal
 * rights, no administrator needed. The Run key stays as fallback. */
#define TASK_NAME L"EasyNoise Autostart"

/* Runs schtasks.exe hidden; returns its exit code (-1 if it did not run). */
static int run_schtasks(const WCHAR *args)
{
	WCHAR sys[MAX_PATH];
	if (!GetSystemDirectoryW(sys, MAX_PATH))
		return -1;
	WCHAR cmd[2048];
	swprintf_s(cmd, 2048, L"\"%ls\\schtasks.exe\" %ls", sys, args);
	STARTUPINFOW si;
	PROCESS_INFORMATION pi;
	memset(&si, 0, sizeof(si));
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_HIDE;
	if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi))
		return -1;
	DWORD code = (DWORD)-1;
	if (WaitForSingleObject(pi.hProcess, 15000) == WAIT_OBJECT_0)
		GetExitCodeProcess(pi.hProcess, &code);
	else
		TerminateProcess(pi.hProcess, 1);
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return (int)code;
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

	/* schtasks reads the task definition from a UTF-16 file. */
	WCHAR path[MAX_PATH];
	swprintf_s(path, MAX_PATH, L"%ls\\autostart-task.xml", en_data_dir());
	BOOL ok = FALSE;
	HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (f != INVALID_HANDLE_VALUE) {
		const WCHAR bom = 0xFEFF;
		DWORD w = 0;
		ok = WriteFile(f, &bom, sizeof(bom), &w, NULL) &&
		     WriteFile(f, xml, (DWORD)(wcslen(xml) * sizeof(WCHAR)), &w, NULL);
		CloseHandle(f);
	}
	free(xml);
	if (ok) {
		WCHAR args[MAX_PATH + 64];
		swprintf_s(args, MAX_PATH + 64, L"/Create /TN \"" TASK_NAME L"\" /XML \"%ls\" /F", path);
		int code = run_schtasks(args);
		ok = code == 0;
		if (!ok)
			en_log(L"autostart task could not be created (schtasks %d)", code);
	}
	DeleteFileW(path);
	return ok;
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
	return run_schtasks(L"/Query /TN \"" TASK_NAME L"\"") == 0;
}

/* Switches the autostart on (task, or the Run key if the task is not
 * possible) or off (both). Returns TRUE if the fast task is used. Takes a
 * moment (schtasks): call it off the window thread. */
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
		run_schtasks(L"/Delete /TN \"" TASK_NAME L"\" /F");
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
	HWND vfx_check, vfx_slider, vfx_value, vfx_combo;
	HWND theme_combo;
	HWND mute_button, hotkey_mode_combo, hotkey_ctrl, hotkey_label;
	HWND preset_combo, preset_delete;
	HWND test_record, test_original, test_filtered, test_stop, test_label;
	HICON icon_muted;

	BOOL muted;           /* switched off by the user (button, hotkey, Stream Deck) */
	BOOL ptt_key;         /* push-to-talk hotkey held */
	BOOL ptt_remote;      /* push-to-talk key on the Stream Deck held */
	BOOL ptt_restore_mute;
	BOOL hotkey_failed;
	BOOL sent_muted;      /* last mute state given to the core */

	float *test_samples;  /* recorded microphone, TEST_SECONDS long */
	size_t test_frames;
	BOOL test_recording;
	BOOL test_rendering;
	HWND auto_update_check, version_label, update_button, deck_check;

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

#define MAX_GROUPS 16
static HWND g_groups[MAX_GROUPS];
static int g_group_count;

static HWND make_control(const WCHAR *cls, const WCHAR *text, DWORD style, int x, int y, int w, int h, int id)
{
	HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), A.hwnd,
				 (HMENU)(INT_PTR)id, A.instance, NULL);
	if (c && (style & BS_TYPEMASK) == BS_GROUPBOX && wcscmp(cls, L"BUTTON") == 0 && g_group_count < MAX_GROUPS)
		g_groups[g_group_count++] = c;
	return c;
}

/* A value label shown grey while its setting is off. (Disabled static
 * controls are drawn embossed, which looks wrong on a dark background.) */
static void set_dim(HWND label, BOOL dim)
{
	if (dim)
		SetPropW(label, L"EasyNoise.dim", (HANDLE)1);
	else
		RemovePropW(label, L"EasyNoise.dim");
	InvalidateRect(label, NULL, TRUE);
}

/* ------------------------------------------------------------------------- */
/* Dark mode                                                                 */
/* ------------------------------------------------------------------------- */

#define C_BG RGB(32, 33, 36)
#define C_CTL RGB(45, 47, 52)
#define C_CTL_HOT RGB(56, 59, 65)
#define C_CTL_DOWN RGB(68, 72, 80)
#define C_BORDER RGB(78, 81, 89)
#define C_FRAME RGB(60, 62, 68)
#define C_TEXT RGB(232, 232, 235)
#define C_DIM RGB(140, 143, 150)
#define C_ACCENT RGB(47, 125, 225)
#define C_MUTED RGB(200, 55, 55)

static struct {
	BOOL dark;
	HBRUSH bg, ctl;
} T;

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

static void theme_apply(void)
{
	T.dark = A.cfg.theme == 1 || (A.cfg.theme == 0 && windows_prefers_dark());
	if (T.bg)
		DeleteObject(T.bg);
	if (T.ctl)
		DeleteObject(T.ctl);
	T.bg = CreateSolidBrush(T.dark ? C_BG : GetSysColor(COLOR_BTNFACE));
	T.ctl = CreateSolidBrush(T.dark ? C_CTL : GetSysColor(COLOR_WINDOW));

	/* Title bar: attribute 20 since Windows 10 20H1, 19 before. */
	BOOL on = T.dark;
	if (FAILED(DwmSetWindowAttribute(A.hwnd, 20, &on, sizeof(on))))
		DwmSetWindowAttribute(A.hwnd, 19, &on, sizeof(on));
	dark_menus(T.dark);

	for (HWND c = GetWindow(A.hwnd, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
		WCHAR cls[32];
		GetClassNameW(c, cls, 32);
		if (_wcsicmp(cls, L"ComboBox") == 0) {
			SetWindowTheme(c, T.dark ? L"DarkMode_CFD" : NULL, NULL);
		} else if (_wcsicmp(cls, PROGRESS_CLASSW) == 0) {
			if (T.dark) {
				SetWindowTheme(c, L"", L"");
				SendMessageW(c, PBM_SETBKCOLOR, 0, (LPARAM)C_CTL);
				SendMessageW(c, PBM_SETBARCOLOR, 0, (LPARAM)RGB(70, 190, 110));
			} else {
				SendMessageW(c, PBM_SETBKCOLOR, 0, (LPARAM)CLR_DEFAULT);
				SendMessageW(c, PBM_SETBARCOLOR, 0, (LPARAM)CLR_DEFAULT);
				SetWindowTheme(c, NULL, NULL);
			}
		}
	}
	/* Group boxes are painted by the window itself in dark mode. */
	for (int i = 0; i < g_group_count; i++)
		ShowWindow(g_groups[i], T.dark ? SW_HIDE : SW_SHOW);
	RedrawWindow(A.hwnd, NULL, NULL, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_FRAME);
}

static LRESULT theme_ctlcolor(UINT message, HDC dc, HWND ctl)
{
	const BOOL dim = GetPropW(ctl, L"EasyNoise.dim") != NULL;
	if (message == WM_CTLCOLOREDIT || message == WM_CTLCOLORLISTBOX) {
		if (!T.dark)
			return 0;
		SetTextColor(dc, C_TEXT);
		SetBkColor(dc, C_CTL);
		return (LRESULT)T.ctl;
	}
	SetTextColor(dc, T.dark ? (dim ? C_DIM : C_TEXT) : GetSysColor(dim ? COLOR_GRAYTEXT : COLOR_BTNTEXT));
	SetBkColor(dc, T.dark ? C_BG : GetSysColor(COLOR_BTNFACE));
	return (LRESULT)T.bg;
}

/* Frames and titles of the group boxes (dark mode). */
static void theme_paint(HDC dc)
{
	if (!T.dark)
		return;
	HFONT old_font = (HFONT)SelectObject(dc, A.font ? A.font : GetStockObject(DEFAULT_GUI_FONT));
	HPEN pen = CreatePen(PS_SOLID, 1, C_FRAME);
	HPEN old_pen = (HPEN)SelectObject(dc, pen);
	HBRUSH old_brush = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
	SetBkMode(dc, OPAQUE);
	SetBkColor(dc, C_BG);
	SetTextColor(dc, RGB(150, 185, 235));
	for (int i = 0; i < g_group_count; i++) {
		RECT r;
		GetWindowRect(g_groups[i], &r);
		MapWindowPoints(NULL, A.hwnd, (POINT *)&r, 2);
		WCHAR title[96];
		GetWindowTextW(g_groups[i], title, 96);
		SIZE ts;
		GetTextExtentPoint32W(dc, title, (int)wcslen(title), &ts);
		const int top = r.top + ts.cy / 2;
		RoundRect(dc, r.left, top, r.right, r.bottom, S(8), S(8));
		RECT tr = {r.left + S(8), r.top, r.left + S(8) + ts.cx + S(8), r.top + ts.cy};
		ExtTextOutW(dc, tr.left + S(4), tr.top, ETO_OPAQUE, &tr, title, (UINT)wcslen(title), NULL);
	}
	SelectObject(dc, old_brush);
	SelectObject(dc, old_pen);
	SelectObject(dc, old_font);
	DeleteObject(pen);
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

/* Buttons, check boxes and sliders drawn in dark colors. */
static LRESULT theme_custom_draw(NMHDR *hdr)
{
	if (!T.dark)
		return CDRF_DODEFAULT;
	NMCUSTOMDRAW *cd = (NMCUSTOMDRAW *)hdr;
	WCHAR cls[32];
	GetClassNameW(hdr->hwndFrom, cls, 32);

	if (_wcsicmp(cls, TRACKBAR_CLASSW) == 0) {
		if (cd->dwDrawStage == CDDS_PREPAINT)
			return CDRF_NOTIFYITEMDRAW;
		if (cd->dwDrawStage != CDDS_ITEMPREPAINT)
			return CDRF_DODEFAULT;
		const BOOL enabled = IsWindowEnabled(hdr->hwndFrom);
		if (cd->dwItemSpec == TBCD_CHANNEL) {
			RECT r = cd->rc;
			const int mid = (r.top + r.bottom) / 2;
			r.top = mid - S(2);
			r.bottom = mid + S(2);
			fill_round(cd->hdc, &r, C_FRAME, C_FRAME, S(4));
			return CDRF_SKIPDEFAULT;
		}
		if (cd->dwItemSpec == TBCD_THUMB) {
			RECT r = cd->rc;
			const COLORREF c = enabled ? ((cd->uItemState & CDIS_SELECTED) ? RGB(90, 160, 245) : C_ACCENT) : C_BORDER;
			fill_round(cd->hdc, &r, c, c, S(6));
			return CDRF_SKIPDEFAULT;
		}
		return CDRF_SKIPDEFAULT; /* tics */
	}

	if (_wcsicmp(cls, L"Button") != 0 || cd->dwDrawStage != CDDS_PREPAINT)
		return CDRF_DODEFAULT;

	const LONG style = GetWindowLongW(hdr->hwndFrom, GWL_STYLE);
	const LONG type = style & BS_TYPEMASK;
	if (type == BS_GROUPBOX)
		return CDRF_DODEFAULT;
	const BOOL disabled = (cd->uItemState & CDIS_DISABLED) != 0;
	const BOOL hot = (cd->uItemState & CDIS_HOT) != 0;
	const BOOL pressed = (cd->uItemState & CDIS_SELECTED) != 0;
	const BOOL checked = SendMessageW(hdr->hwndFrom, BM_GETCHECK, 0, 0) == BST_CHECKED;
	WCHAR text[160];
	GetWindowTextW(hdr->hwndFrom, text, 160);
	HDC dc = cd->hdc;
	RECT r = cd->rc;
	FillRect(dc, &r, T.bg);
	SetBkMode(dc, TRANSPARENT);
	SetTextColor(dc, disabled ? C_DIM : C_TEXT);
	HFONT old_font = (HFONT)SelectObject(dc, A.font ? A.font : GetStockObject(DEFAULT_GUI_FONT));

	if (type == BS_PUSHBUTTON || type == BS_DEFPUSHBUTTON || (style & BS_PUSHLIKE)) {
		COLORREF fill = pressed ? C_CTL_DOWN : (hot ? C_CTL_HOT : C_CTL);
		COLORREF border = C_BORDER;
		if ((style & BS_PUSHLIKE) && checked) { /* the mute button */
			fill = pressed ? RGB(160, 40, 40) : C_MUTED;
			border = fill;
		}
		if (disabled)
			fill = C_BG;
		fill_round(dc, &r, fill, border, S(6));
		DrawTextW(dc, text, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
	} else {
		const int box = S(14);
		RECT b = {r.left + S(1), (r.top + r.bottom - box) / 2, r.left + S(1) + box, (r.top + r.bottom - box) / 2 + box};
		const COLORREF fill = checked ? (disabled ? C_BORDER : C_ACCENT) : C_CTL;
		const COLORREF border = checked ? fill : (hot ? RGB(120, 124, 133) : C_BORDER);
		fill_round(dc, &b, fill, border, S(4));
		if (checked) {
			HPEN pen = CreatePen(PS_SOLID, S(2), RGB(255, 255, 255));
			HPEN op = (HPEN)SelectObject(dc, pen);
			POINT pts[3] = {{b.left + box * 3 / 14, b.top + box * 7 / 14},
					{b.left + box * 6 / 14, b.top + box * 10 / 14},
					{b.left + box * 11 / 14, b.top + box * 4 / 14}};
			Polyline(dc, pts, 3);
			SelectObject(dc, op);
			DeleteObject(pen);
		}
		RECT tr = r;
		tr.left = b.right + S(6);
		DrawTextW(dc, text, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
	}
	if ((cd->uItemState & CDIS_FOCUS) && !(SendMessageW(hdr->hwndFrom, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
		RECT f = r;
		InflateRect(&f, -S(2), -S(2));
		SetTextColor(dc, C_TEXT);
		DrawFocusRect(dc, &f);
	}
	SelectObject(dc, old_font);
	return CDRF_SKIPDEFAULT;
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

static void show_dyn_text(void)
{
	WCHAR text[32];
	swprintf_s(text, 32, L"%d dB", A.cfg.snd.gate_db);
	SetWindowTextW(A.gate_value, text);
	swprintf_s(text, 32, L"%d / %d", A.cfg.snd.comp_strength, COMP_MAX);
	SetWindowTextW(A.comp_value, text);
	swprintf_s(text, 32, L"%+d dB", A.cfg.snd.comp_makeup);
	SetWindowTextW(A.makeup_value, text);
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
	SendMessageW(A.vfx_slider, TBM_SETPOS, TRUE, A.cfg.vfx_pitch);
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
}

static int A_content_height;

static void create_controls(void)
{
	/* Left column: devices, noise filter, equalizer, meters. */
	int y = 12;
	int left = 14, width = 452;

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

	make_control(L"BUTTON", TR("Stimmverzerrer", "Voice changer"), BS_GROUPBOX, left - 4, y, width + 8, 108, -1);
	y += 22;
	A.vfx_check = make_control(L"BUTTON", TR("Stimmverzerrer aktiv", "Voice changer on"), BS_AUTOCHECKBOX | WS_TABSTOP,
				   left + 10, y, 200, 20, ID_VFX_ENABLED);
	y += 26;
	make_label(TR("Tonhöhe:", "Pitch:"), left + 10, y + 3, 130, 18);
	A.vfx_slider = make_slider(left + 142, y, 230, ID_VFX_PITCH, -EN_VFX_PITCH_RANGE, EN_VFX_PITCH_RANGE);
	A.vfx_value = make_label(L"", left + 380, y + 3, 70, 18);
	y += 30;
	make_label(TR("Effekt:", "Effect:"), left + 10, y + 4, 130, 18);
	A.vfx_combo = make_control(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, left + 142, y, 300, 200,
				   ID_VFX_EFFECT);
	y += 44;

	make_label(TR("Eingang:", "Input:"), left, y + 1, 62, 18);
	A.meter_in = make_control(PROGRESS_CLASSW, L"", PBS_SMOOTH, left + 64, y, width - 64, 14, ID_METER_IN);
	y += 20;
	make_label(TR("Ausgang:", "Output:"), left, y + 1, 62, 18);
	A.meter_out = make_control(PROGRESS_CLASSW, L"", PBS_SMOOTH, left + 64, y, width - 64, 14, ID_METER_OUT);
	y += 26;

	A.status = make_control(L"STATIC", L"", SS_LEFT, left, y, width, 36, ID_STATUS);
	y += 40;
	int left_bottom = y;

	/* Right column: dynamics, mute, presets, test, app settings. */
	y = 6;
	left = 494;

	make_control(L"BUTTON", TR("Lautstärke-Regelung", "Level control"), BS_GROUPBOX, left - 4, y, width + 8, 196, -1);
	y += 22;
	A.gate_check = make_control(L"BUTTON", TR("Noise Gate (Sprechpausen ganz stumm)", "Noise gate (silent pauses)"),
				    BS_AUTOCHECKBOX | WS_TABSTOP, left + 10, y, width - 20, 20, ID_GATE);
	y += 24;
	make_label(TR("Schwelle:", "Threshold:"), left + 28, y + 3, 100, 18);
	A.gate_slider = make_slider(left + 130, y, 242, ID_GATE_DB, GATE_MIN, GATE_MAX);
	A.gate_value = make_label(L"", left + 380, y + 3, 70, 18);
	y += 30;
	A.comp_check = make_control(L"BUTTON", TR("Kompressor (gleicht laut und leise aus)", "Compressor (evens out loud and quiet)"),
				    BS_AUTOCHECKBOX | WS_TABSTOP, left + 10, y, width - 20, 20, ID_COMP);
	y += 24;
	make_label(TR("Stärke:", "Strength:"), left + 28, y + 3, 100, 18);
	A.comp_slider = make_slider(left + 130, y, 242, ID_COMP_STRENGTH, COMP_MIN, COMP_MAX);
	A.comp_value = make_label(L"", left + 380, y + 3, 70, 18);
	y += 28;
	make_label(TR("Lauter machen:", "Make-up gain:"), left + 28, y + 3, 100, 18);
	A.makeup_slider = make_slider(left + 130, y, 242, ID_COMP_MAKEUP, 0, MAKEUP_MAX);
	A.makeup_value = make_label(L"", left + 380, y + 3, 70, 18);
	y += 30;
	A.limiter_check = make_control(L"BUTTON", TR("Limiter (verhindert Übersteuern)", "Limiter (prevents clipping)"),
				       BS_AUTOCHECKBOX | WS_TABSTOP, left + 10, y, width - 20, 20, ID_LIMITER);
	y += 36;

	make_control(L"BUTTON", TR("Stummschalten", "Mute"), BS_GROUPBOX, left - 4, y, width + 8, 92, -1);
	y += 22;
	A.mute_button = make_control(L"BUTTON", TR("Stumm", "Mute"), BS_AUTOCHECKBOX | BS_PUSHLIKE | WS_TABSTOP, left + 10, y,
				     110, 28, ID_MUTE);
	make_label(TR("Hotkey:", "Hotkey:"), left + 134, y + 6, 60, 18);
	A.hotkey_mode_combo = make_control(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, left + 196, y + 2,
					   246, 120, ID_HOTKEY_MODE);
	y += 34;
	make_label(TR("Taste:", "Key:"), left + 134, y + 4, 60, 18);
	A.hotkey_ctrl = make_control(HOTKEY_CLASSW, L"", WS_BORDER | WS_TABSTOP, left + 196, y, 246, 24, ID_HOTKEY);
	A.hotkey_label = make_label(L"", left + 10, y + 4, 120, 18);
	y += 42;

	make_control(L"BUTTON", TR("Presets", "Presets"), BS_GROUPBOX, left - 4, y, width + 8, 62, -1);
	y += 24;
	A.preset_combo = make_control(L"COMBOBOX", L"", CBS_DROPDOWN | CBS_AUTOHSCROLL | WS_VSCROLL | WS_TABSTOP, left + 10, y,
				      220, 240, ID_PRESET_COMBO);
	make_control(L"BUTTON", TR("Speichern", "Save"), BS_PUSHBUTTON | WS_TABSTOP, left + 240, y - 1, 96, 26, ID_PRESET_SAVE);
	A.preset_delete = make_control(L"BUTTON", TR("Löschen", "Delete"), BS_PUSHBUTTON | WS_TABSTOP, left + 344, y - 1,
				       98, 26, ID_PRESET_DELETE);
	y += 44;

	make_control(L"BUTTON", TR("Vorher / Nachher anhören", "Before / after test"), BS_GROUPBOX, left - 4, y, width + 8, 84, -1);
	y += 22;
	A.test_record = make_control(L"BUTTON", TR("5 s aufnehmen", "Record 5 s"), BS_PUSHBUTTON | WS_TABSTOP, left + 10, y,
				     118, 26, ID_TEST_RECORD);
	A.test_original = make_control(L"BUTTON", TR("Original", "Original"), BS_PUSHBUTTON | WS_TABSTOP, left + 134, y, 96, 26,
				       ID_TEST_ORIGINAL);
	A.test_filtered = make_control(L"BUTTON", TR("Gefiltert", "Filtered"), BS_PUSHBUTTON | WS_TABSTOP, left + 236, y, 96,
				       26, ID_TEST_FILTERED);
	A.test_stop = make_control(L"BUTTON", L"Stop", BS_PUSHBUTTON | WS_TABSTOP, left + 338, y, 104, 26, ID_TEST_STOP);
	y += 30;
	A.test_label = make_label(TR("Aufnehmen, dann vergleichen (über den Standard-Lautsprecher).",
				     "Record, then compare (plays on the default speakers)."),
				  left + 10, y + 2, width - 20, 18);
	y += 38;

	make_label(TR("Design:", "Theme:"), left, y + 4, 60, 18);
	A.theme_combo = make_control(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, left + 64, y, 200, 120, ID_THEME);
	y += 32;
	A.autostart_check = make_control(L"BUTTON", TR("Mit Windows starten (im Hintergrund)", "Start with Windows (in the background)"),
					 BS_AUTOCHECKBOX | WS_TABSTOP, left, y, width, 20, ID_AUTOSTART);
	y += 26;
	A.auto_update_check = make_control(L"BUTTON", TR("Automatisch nach Updates suchen", "Check for updates automatically"),
					   BS_AUTOCHECKBOX | WS_TABSTOP, left, y, width, 20, ID_AUTO_UPDATE);
	y += 26;
	A.deck_check = make_control(L"BUTTON", TR("Stream-Deck-Plugin automatisch installieren und aktuell halten",
						  "Install the Stream Deck plugin and keep it up to date"),
				    BS_AUTOCHECKBOX | WS_TABSTOP, left, y, width, 20, ID_DECK_AUTO);
	y += 28;

	WCHAR version_text[64];
	swprintf_s(version_text, 64, L"EasyNoise %ls", EN_VERSION_WSTRING);
	A.version_label = make_label(version_text, left, y + 5, 240, 18);
	A.update_button = make_control(L"BUTTON", TR("Nach Updates suchen", "Check for updates"), BS_PUSHBUTTON | WS_TABSTOP,
				       left + 250, y, width - 250, 26, ID_UPDATE_BUTTON);
	y += 38;

	A_content_height = y > left_bottom ? y : left_bottom;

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

static void show_test_state(void);
static void fill_preset_combo(void);

/* Shows the settings in the controls. */
static void load_controls(void)
{
	const struct sound *snd = &A.cfg.snd;
	SendMessageW(A.enabled_check, BM_SETCHECK, snd->enabled ? BST_CHECKED : BST_UNCHECKED, 0);
	SendMessageW(A.atten_slider, TBM_SETPOS, TRUE, snd->atten);
	show_atten_text();
	SendMessageW(A.post_check, BM_SETCHECK, snd->post_filter ? BST_CHECKED : BST_UNCHECKED, 0);
	SendMessageW(A.eq_check, BM_SETCHECK, snd->eq_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
	SendMessageW(A.low_cut_check, BM_SETCHECK, snd->eq_low_cut ? BST_CHECKED : BST_UNCHECKED, 0);
	for (int i = 0; i < 4; i++) {
		SendMessageW(A.eq_slider[i], TBM_SETPOS, TRUE, *eq_value_ptr(i));
		show_eq_text(i);
	}
	SendMessageW(A.gate_check, BM_SETCHECK, snd->gate ? BST_CHECKED : BST_UNCHECKED, 0);
	SendMessageW(A.gate_slider, TBM_SETPOS, TRUE, snd->gate_db);
	SendMessageW(A.comp_check, BM_SETCHECK, snd->comp ? BST_CHECKED : BST_UNCHECKED, 0);
	SendMessageW(A.comp_slider, TBM_SETPOS, TRUE, snd->comp_strength);
	SendMessageW(A.makeup_slider, TBM_SETPOS, TRUE, snd->comp_makeup);
	SendMessageW(A.limiter_check, BM_SETCHECK, snd->limiter ? BST_CHECKED : BST_UNCHECKED, 0);
	show_dyn_text();

	show_vfx_controls();

	SendMessageW(A.hotkey_mode_combo, CB_SETCURSEL, (WPARAM)A.cfg.hotkey_mode, 0);
	SendMessageW(A.hotkey_ctrl, HKM_SETHOTKEY, (WPARAM)A.cfg.hotkey, 0);
	EnableWindow(A.hotkey_ctrl, A.cfg.hotkey_mode != HOTKEY_OFF);

	SendMessageW(A.autostart_check, BM_SETCHECK, A.cfg.autostart ? BST_CHECKED : BST_UNCHECKED, 0);
	SendMessageW(A.auto_update_check, BM_SETCHECK, A.cfg.auto_update ? BST_CHECKED : BST_UNCHECKED, 0);
	SendMessageW(A.deck_check, BM_SETCHECK, A.cfg.deck_auto ? BST_CHECKED : BST_UNCHECKED, 0);
	SendMessageW(A.theme_combo, CB_SETCURSEL, (WPARAM)A.cfg.theme, 0);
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
	SendMessageW(A.mute_button, BM_SETCHECK, A.muted ? BST_CHECKED : BST_UNCHECKED, 0);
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
	AppendMenuW(menu, MF_STRING | (A.cfg.snd.comp ? MF_CHECKED : 0), ID_TRAY_COMP, TR("Kompressor", "Compressor"));
	AppendMenuW(menu, MF_POPUP, (UINT_PTR)voices, TR("Stimme", "Voice"));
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
			if (id == ID_TRAY_COMP)
				A.cfg.snd.comp = !A.cfg.snd.comp;
			else
				A.cfg.snd.comp = SendMessageW(A.comp_check, BM_GETCHECK, 0, 0) == BST_CHECKED;
			SendMessageW(A.comp_check, BM_SETCHECK, A.cfg.snd.comp ? BST_CHECKED : BST_UNCHECKED, 0);
			enable_dyn_controls();
			sound_changed();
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
			set_muted(id == ID_TRAY_MUTE ? !A.muted : SendMessageW(A.mute_button, BM_GETCHECK, 0, 0) == BST_CHECKED);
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
	default:
		if (id >= ID_TRAY_PRESET && id < ID_TRAY_PRESET + g_tray_preset_count)
			apply_preset(g_tray_presets[id - ID_TRAY_PRESET]);
		else if (id >= ID_TRAY_VOICE - 1 && id < ID_TRAY_VOICE + VOICE_COUNT)
			select_voice(id - ID_TRAY_VOICE);
		break;
	}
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
		A.cfg.snd.atten = clamp_int((int)SendMessageW(slider, TBM_GETPOS, 0, 0), ATTEN_MIN, ATTEN_MAX);
		show_atten_text();
	} else if (slider == A.vfx_slider) {
		A.cfg.vfx_pitch = clamp_int((int)SendMessageW(slider, TBM_GETPOS, 0, 0), -EN_VFX_PITCH_RANGE, EN_VFX_PITCH_RANGE);
		show_vfx_state();
	} else if (slider == A.gate_slider) {
		A.cfg.snd.gate_db = clamp_int((int)SendMessageW(slider, TBM_GETPOS, 0, 0), GATE_MIN, GATE_MAX);
		show_dyn_text();
	} else if (slider == A.comp_slider) {
		A.cfg.snd.comp_strength = clamp_int((int)SendMessageW(slider, TBM_GETPOS, 0, 0), COMP_MIN, COMP_MAX);
		show_dyn_text();
	} else if (slider == A.makeup_slider) {
		A.cfg.snd.comp_makeup = clamp_int((int)SendMessageW(slider, TBM_GETPOS, 0, 0), 0, MAKEUP_MAX);
		show_dyn_text();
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
/* Background jobs: autostart, Stream Deck plugin                            */
/* ------------------------------------------------------------------------- */

struct bg_job {
	int kind;
	BOOL autostart;        /* in: wanted (JOB_AUTOSTART, JOB_STARTUP: as configured) */
	BOOL deck;             /* in: also look after the Stream Deck plugin */
	BOOL autostart_result; /* out: autostart is on */
	BOOL autostart_fast;   /* out: by the scheduled task */
	enum en_deck_result deck_result;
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
	if (job->deck)
		job->deck_result = en_deck_install(FALSE, job->deck_error, ARRAYSIZE(job->deck_error));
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
	if (job->deck_result == EN_DECK_INSTALLED) {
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
	case WM_CTLCOLORSTATIC:
	case WM_CTLCOLORBTN:
	case WM_CTLCOLOREDIT:
	case WM_CTLCOLORLISTBOX: {
		LRESULT r = theme_ctlcolor(message, (HDC)wparam, (HWND)lparam);
		if (r)
			return r;
		break;
	}
	case WM_ERASEBKGND: {
		RECT rc;
		GetClientRect(hwnd, &rc);
		FillRect((HDC)wparam, &rc, T.bg ? T.bg : GetSysColorBrush(COLOR_BTNFACE));
		return 1;
	}
	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC dc = BeginPaint(hwnd, &ps);
		theme_paint(dc);
		EndPaint(hwnd, &ps);
		return 0;
	}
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

	const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
	RECT rect = {0, 0, S(960), S(620)};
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
	{
		/* Fit the window to the controls. */
		RECT fit = {0, 0, S(960), S(A_content_height)};
		AdjustWindowRect(&fit, style, FALSE);
		const int fw = fit.right - fit.left, fh = fit.bottom - fit.top;
		const int fx = (GetSystemMetrics(SM_CXSCREEN) - fw) / 2, fy = (GetSystemMetrics(SM_CYSCREEN) - fh) / 2;
		SetWindowPos(hwnd, NULL, fx > 0 ? fx : 0, fy > 0 ? fy : 0, fw, fh, SWP_NOZORDER | SWP_NOACTIVATE);
	}
	refresh_devices();
	load_controls();
	theme_apply();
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
	en_play_stop();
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
