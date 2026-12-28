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

/* EasyNoiseDeck.exe - the Stream Deck plugin.
 *
 * Stream Deck starts it with -port, -pluginUUID, -registerEvent and -info and
 * talks to it over a local WebSocket. The plugin forwards key presses to the
 * running EasyNoise (window messages) and shows its state on the keys. */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <winhttp.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "deck_proto.h"

/* Must match app/main_win.c. */
#define EASYNOISE_WINDOW L"EasyNoiseWindow"
#define WM_APP_REMOTE (WM_APP + 7)
enum { REMOTE_QUERY, REMOTE_TOGGLE_MUTE, REMOTE_PTT_DOWN, REMOTE_PTT_UP, REMOTE_TOGGLE_FILTER, REMOTE_NEXT_PRESET, REMOTE_TOGGLE_VOICEFX };
#define STATE_ALIVE 1
#define STATE_MUTED 2
#define STATE_FILTER 4
#define STATE_PTT_MODE 8
#define STATE_TALKING 16
#define STATE_VOICEFX 32
#define REMOTE_VOICE_FIRST 16
#define STATE_VOICE_SHIFT 8
#define REMOTE_PITCH_UP 7
#define REMOTE_PITCH_DOWN 8
#define STATE_PITCH_SHIFT 16
#define REMOTE_BLEEP_DOWN 9
#define REMOTE_BLEEP_UP 10
#define STATE_BLEEP 64

/* Same order as g_voices in app/main_win.c. */
static const char *const voice_ids[] = {"monster", "deep", "high", "robot", "radio", "hall", "echo", "vocoder", "choir", "ghost"};
#define VOICE_COUNT ((int)(sizeof(voice_ids) / sizeof(voice_ids[0])))

#define ACTION_PREFIX "com.easywipe91.easynoise."
enum kind { KIND_NONE, KIND_MUTE, KIND_PTT, KIND_FILTER, KIND_PRESET, KIND_VOICEFX, KIND_VOICE, KIND_PITCH_UP, KIND_PITCH_DOWN, KIND_BLEEP };

#define MAX_KEYS 128

static struct key {
	enum kind kind;
	int voice; /* KIND_VOICE */
	char context[160];
	int shown; /* state last sent, -1 = none */
	char title[16]; /* title last sent (pitch keys) */
} g_keys[MAX_KEYS];
static int g_key_count;

static CRITICAL_SECTION g_lock; /* g_keys and sending */
static HINTERNET g_ws;
static volatile LONG g_closed;
static volatile LONG g_ptt_held; /* our push-to-talk key is down */
static volatile LONG g_bleep_held; /* our censor key is down */
static volatile LONG g_ptt_up_lost, g_bleep_up_lost; /* EasyNoise did not answer the release: say it again */
static FILE *g_log;

static void logf_(const char *fmt, ...)
{
	if (!g_log)
		return;
	SYSTEMTIME t;
	GetLocalTime(&t);
	fprintf(g_log, "%02d:%02d:%02d ", t.wHour, t.wMinute, t.wSecond);
	va_list ap;
	va_start(ap, fmt);
	vfprintf(g_log, fmt, ap);
	va_end(ap);
	fputc('\n', g_log);
	fflush(g_log);
}

/* For KIND_VOICE: which voice. */
static int voice_of(const char *action)
{
	const char *prefix = ACTION_PREFIX "voice.";
	const size_t n = strlen(prefix);
	if (strncmp(action, prefix, n) != 0)
		return -1;
	for (int i = 0; i < VOICE_COUNT; i++)
		if (strcmp(action + n, voice_ids[i]) == 0)
			return i;
	return -1;
}

static enum kind kind_of(const char *action)
{
	if (voice_of(action) >= 0)
		return KIND_VOICE;
	const size_t n = strlen(ACTION_PREFIX);
	if (strncmp(action, ACTION_PREFIX, n) != 0)
		return KIND_NONE;
	action += n;
	if (strcmp(action, "mute") == 0)
		return KIND_MUTE;
	if (strcmp(action, "ptt") == 0)
		return KIND_PTT;
	if (strcmp(action, "filter") == 0)
		return KIND_FILTER;
	if (strcmp(action, "preset") == 0)
		return KIND_PRESET;
	if (strcmp(action, "voicefx") == 0)
		return KIND_VOICEFX;
	if (strcmp(action, "pitchup") == 0)
		return KIND_PITCH_UP;
	if (strcmp(action, "pitchdown") == 0)
		return KIND_PITCH_DOWN;
	if (strcmp(action, "bleep") == 0)
		return KIND_BLEEP;
	return KIND_NONE;
}

static void send_text(const char *text, size_t len)
{
	if (!len || g_closed)
		return;
	EnterCriticalSection(&g_lock);
	DWORD r = WinHttpWebSocketSend(g_ws, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE, (PVOID)text, (DWORD)len);
	LeaveCriticalSection(&g_lock);
	if (r != NO_ERROR)
		logf_("send failed: %lu", r);
}

static void send_context_event(const char *event, const char *context)
{
	char buf[512];
	size_t n = deck_make_context_event(buf, sizeof(buf), event, context);
	send_text(buf, n);
}

/* Asks the running EasyNoise; 0 if it is not running. */
static LRESULT remote(WPARAM command)
{
	HWND w = FindWindowW(EASYNOISE_WINDOW, NULL);
	if (!w)
		return 0;
	DWORD_PTR result = 0;
	if (!SendMessageTimeoutW(w, WM_APP_REMOTE, command, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &result))
		return 0;
	return (LRESULT)result;
}

/* The push-to-talk key is up - or can no longer tell us (its page was
 * switched away, Stream Deck closes): never leave the microphone open. */
static void release_ptt(void)
{
	if (InterlockedExchange(&g_ptt_held, 0) && !(remote(REMOTE_PTT_UP) & STATE_ALIVE))
		InterlockedExchange(&g_ptt_up_lost, 1);
}

/* The same for the censor key: never leave the tone on. */
static void release_bleep(void)
{
	if (InterlockedExchange(&g_bleep_held, 0) && !(remote(REMOTE_BLEEP_UP) & STATE_ALIVE))
		InterlockedExchange(&g_bleep_up_lost, 1);
}

static void repeat_lost_releases(void)
{
	if (g_ptt_up_lost && (g_ptt_held || (remote(REMOTE_PTT_UP) & STATE_ALIVE)))
		InterlockedExchange(&g_ptt_up_lost, 0);
	if (g_bleep_up_lost && (g_bleep_held || (remote(REMOTE_BLEEP_UP) & STATE_ALIVE)))
		InterlockedExchange(&g_bleep_up_lost, 0);
}

/* Starts EasyNoise (in the tray) if it is installed but not running. */
static BOOL start_easynoise(void)
{
	WCHAR path[MAX_PATH];
	DWORD size = sizeof(path);
	if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Easywipe91\\EasyNoise", L"Path", RRF_RT_REG_SZ, NULL, path, &size) !=
	    ERROR_SUCCESS)
		return FALSE;
	HINSTANCE r = ShellExecuteW(NULL, L"open", path, L"--tray", NULL, SW_SHOWNORMAL);
	logf_("starting EasyNoise: %s", (INT_PTR)r > 32 ? "ok" : "failed");
	return (INT_PTR)r > 32;
}

static int wanted_state(enum kind kind, int voice, LRESULT st)
{
	switch (kind) {
	case KIND_VOICE:
		return (int)((st >> STATE_VOICE_SHIFT) & 0xFF) == voice + 1 ? 1 : 0;
	case KIND_MUTE:
		return (st & STATE_MUTED) ? 1 : 0;
	case KIND_PTT:
		return (st & STATE_TALKING) ? 1 : 0;
	case KIND_BLEEP:
		return (st & STATE_BLEEP) ? 1 : 0;
	case KIND_FILTER:
		return (st & STATE_FILTER) ? 0 : 1;
	case KIND_VOICEFX:
		return (st & STATE_VOICEFX) ? 0 : 1;
	default:
		return -1;
	}
}

/* Shows the current state on all keys (only what changed). */
static void refresh_keys(BOOL force)
{
	LRESULT st = remote(REMOTE_QUERY);
	if (!(st & STATE_ALIVE))
		return; /* keep what is shown */
	char buf[512];

	/* The pitch keys show the current pitch as their title. */
	char pitch_title[16];
	const int pitch = (int)((st >> STATE_PITCH_SHIFT) & 0xFF) - 64;
	if (!(st & STATE_VOICEFX))
		strcpy_s(pitch_title, sizeof(pitch_title), "aus");
	else if (pitch == 0)
		strcpy_s(pitch_title, sizeof(pitch_title), "0");
	else
		sprintf_s(pitch_title, sizeof(pitch_title), "%+d", pitch);

	EnterCriticalSection(&g_lock);
	for (int i = 0; i < g_key_count; i++) {
		if (g_keys[i].kind == KIND_PITCH_UP || g_keys[i].kind == KIND_PITCH_DOWN) {
			if (!force && strcmp(g_keys[i].title, pitch_title) == 0)
				continue;
			strcpy_s(g_keys[i].title, sizeof(g_keys[i].title), pitch_title);
			size_t tn = deck_make_set_title(buf, sizeof(buf), g_keys[i].context, pitch_title);
			LeaveCriticalSection(&g_lock);
			send_text(buf, tn);
			EnterCriticalSection(&g_lock);
			continue;
		}
		int want = wanted_state(g_keys[i].kind, g_keys[i].voice, st);
		if (want < 0 || (!force && want == g_keys[i].shown))
			continue;
		g_keys[i].shown = want;
		size_t n = deck_make_set_state(buf, sizeof(buf), g_keys[i].context, want);
		LeaveCriticalSection(&g_lock);
		send_text(buf, n);
		EnterCriticalSection(&g_lock);
	}
	LeaveCriticalSection(&g_lock);
}

static void on_event(const char *json)
{
	struct deck_event ev;
	if (!deck_parse_event(json, &ev))
		return;
	const enum kind kind = kind_of(ev.action);

	if (strcmp(ev.event, "willAppear") == 0 && kind != KIND_NONE) {
		EnterCriticalSection(&g_lock);
		int i;
		for (i = 0; i < g_key_count; i++)
			if (strcmp(g_keys[i].context, ev.context) == 0)
				break;
		if (i == g_key_count && g_key_count < MAX_KEYS)
			g_key_count++;
		if (i < MAX_KEYS) {
			g_keys[i].kind = kind;
			g_keys[i].voice = voice_of(ev.action);
			g_keys[i].title[0] = 0;
			strcpy_s(g_keys[i].context, sizeof(g_keys[i].context), ev.context);
			g_keys[i].shown = ev.state;
		}
		LeaveCriticalSection(&g_lock);
		refresh_keys(FALSE);
	} else if (strcmp(ev.event, "willDisappear") == 0) {
		if (kind == KIND_PTT)
			release_ptt();
		else if (kind == KIND_BLEEP)
			release_bleep();
		EnterCriticalSection(&g_lock);
		for (int i = 0; i < g_key_count; i++) {
			if (strcmp(g_keys[i].context, ev.context) == 0) {
				g_keys[i] = g_keys[--g_key_count];
				break;
			}
		}
		LeaveCriticalSection(&g_lock);
	} else if (strcmp(ev.event, "keyDown") == 0 && kind != KIND_NONE) {
		static const WPARAM commands[] = {0, REMOTE_TOGGLE_MUTE, REMOTE_PTT_DOWN, REMOTE_TOGGLE_FILTER,
						  REMOTE_NEXT_PRESET, REMOTE_TOGGLE_VOICEFX, 0, REMOTE_PITCH_UP, REMOTE_PITCH_DOWN,
						  REMOTE_BLEEP_DOWN};
		const WPARAM command =
			kind == KIND_VOICE ? (WPARAM)(REMOTE_VOICE_FIRST + voice_of(ev.action)) : commands[kind];
		if (kind == KIND_PTT)
			InterlockedExchange(&g_ptt_held, 1);
		else if (kind == KIND_BLEEP)
			InterlockedExchange(&g_bleep_held, 1);
		LRESULT st = remote(command);
		if (!(st & STATE_ALIVE)) {
			/* Not running: start it; the key shows a warning. */
			if (kind == KIND_PTT && InterlockedExchange(&g_ptt_held, 0))
				InterlockedExchange(&g_ptt_up_lost, 1);
			if (kind == KIND_BLEEP && InterlockedExchange(&g_bleep_held, 0))
				InterlockedExchange(&g_bleep_up_lost, 1);
			start_easynoise();
			send_context_event("showAlert", ev.context);
			return;
		}
		if (kind == KIND_PRESET)
			send_context_event("showOk", ev.context);
		refresh_keys(FALSE);
	} else if (strcmp(ev.event, "keyUp") == 0 && kind == KIND_PTT) {
		release_ptt();
		refresh_keys(FALSE);
	} else if (strcmp(ev.event, "keyUp") == 0 && kind == KIND_BLEEP) {
		release_bleep();
		refresh_keys(FALSE);
	} else if (strcmp(ev.event, "systemDidWakeUp") == 0) {
		refresh_keys(TRUE);
	}
}

static DWORD WINAPI receive_proc(LPVOID param)
{
	(void)param;
	size_t cap = 16384, len = 0;
	char *buf = malloc(cap);
	if (!buf) {
		InterlockedExchange(&g_closed, 1);
		return 0;
	}
	for (;;) {
		if (cap - len < 4096) {
			if (cap >= 4 * 1024 * 1024) {
				len = 0; /* nonsense size: drop it */
			} else {
				char *nb = realloc(buf, cap * 2);
				if (!nb)
					break;
				buf = nb;
				cap *= 2;
			}
		}
		DWORD got = 0;
		WINHTTP_WEB_SOCKET_BUFFER_TYPE type;
		DWORD r = WinHttpWebSocketReceive(g_ws, buf + len, (DWORD)(cap - len - 1), &got, &type);
		if (r != NO_ERROR) {
			logf_("receive ended: %lu", r);
			break;
		}
		if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
			logf_("Stream Deck closed the connection");
			break;
		}
		len += got;
		if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {
			buf[len] = 0;
			on_event(buf);
			len = 0;
		} else if (type != WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE) {
			len = 0; /* binary: not used */
		}
	}
	free(buf);
	InterlockedExchange(&g_closed, 1);
	return 0;
}

static void open_log(void)
{
	WCHAR dir[MAX_PATH];
	DWORD n = GetEnvironmentVariableW(L"APPDATA", dir, MAX_PATH);
	if (n == 0 || n >= MAX_PATH)
		return;
	WCHAR path[MAX_PATH + 64];
	swprintf_s(path, MAX_PATH + 64, L"%ls\\EasyNoise", dir);
	CreateDirectoryW(path, NULL);
	swprintf_s(path, MAX_PATH + 64, L"%ls\\EasyNoise\\streamdeck.log", dir);
	_wfopen_s(&g_log, path, L"w");
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE prev, PWSTR command_line, int show)
{
	(void)instance;
	(void)prev;
	(void)command_line;
	(void)show;

	int argc = 0;
	WCHAR **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	if (!argv)
		return 1;
	int port = 0;
	char uuid[256] = "", reg_event[128] = "";
	for (int i = 1; i + 1 < argc; i++) {
		if (wcscmp(argv[i], L"-port") == 0)
			port = _wtoi(argv[i + 1]);
		else if (wcscmp(argv[i], L"-pluginUUID") == 0)
			WideCharToMultiByte(CP_UTF8, 0, argv[i + 1], -1, uuid, sizeof(uuid), NULL, NULL);
		else if (wcscmp(argv[i], L"-registerEvent") == 0)
			WideCharToMultiByte(CP_UTF8, 0, argv[i + 1], -1, reg_event, sizeof(reg_event), NULL, NULL);
	}
	LocalFree(argv);

	open_log();
	logf_("EasyNoiseDeck starting, port %d", port);
	if (port <= 0 || port > 65535 || !uuid[0] || !reg_event[0]) {
		logf_("missing arguments (this program is started by Stream Deck)");
		return 1;
	}

	InitializeCriticalSection(&g_lock);

	HINTERNET session = WinHttpOpen(L"EasyNoiseDeck", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
					 WINHTTP_NO_PROXY_BYPASS, 0);
	HINTERNET connection = session ? WinHttpConnect(session, L"127.0.0.1", (INTERNET_PORT)port, 0) : NULL;
	HINTERNET request = connection ? WinHttpOpenRequest(connection, L"GET", L"/", NULL, WINHTTP_NO_REFERER,
							   WINHTTP_DEFAULT_ACCEPT_TYPES, 0)
				       : NULL;
	BOOL ok = request && WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, NULL, 0) &&
		  WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
		  WinHttpReceiveResponse(request, NULL);
	if (ok)
		g_ws = WinHttpWebSocketCompleteUpgrade(request, 0);
	if (request)
		WinHttpCloseHandle(request);
	if (!g_ws) {
		logf_("could not connect to Stream Deck (%lu)", GetLastError());
		if (connection)
			WinHttpCloseHandle(connection);
		if (session)
			WinHttpCloseHandle(session);
		return 1;
	}

	char buf[512];
	size_t n = deck_make_register(buf, sizeof(buf), reg_event, uuid);
	send_text(buf, n);
	logf_("registered");

	HANDLE receiver = CreateThread(NULL, 0, receive_proc, NULL, 0, NULL);
	if (!receiver) {
		WinHttpCloseHandle(g_ws);
		return 1;
	}

	/* EasyNoise updates this plugin by putting a new exe in place of this
	 * one (the running file is only renamed). Then this one ends cleanly
	 * and Stream Deck starts the new one. */
	WCHAR self[MAX_PATH];
	FILETIME self_time = {0, 0};
	DWORD self_len = GetModuleFileNameW(NULL, self, MAX_PATH);
	BOOL watch_self = self_len > 0 && self_len < MAX_PATH;
	if (watch_self) {
		WIN32_FILE_ATTRIBUTE_DATA fa;
		watch_self = GetFileAttributesExW(self, GetFileExInfoStandard, &fa);
		if (watch_self)
			self_time = fa.ftLastWriteTime;
	}

	/* Follow EasyNoise's state (it can also be changed by its own hotkey,
	 * tray menu or window). */
	for (unsigned tick = 1; !g_closed; tick++) {
		repeat_lost_releases();
		refresh_keys(FALSE);
		if (WaitForSingleObject(receiver, 250) == WAIT_OBJECT_0)
			break;
		if (watch_self && tick % 8 == 0) {
			WIN32_FILE_ATTRIBUTE_DATA fa;
			if (GetFileAttributesExW(self, GetFileExInfoStandard, &fa) &&
			    CompareFileTime(&fa.ftLastWriteTime, &self_time) != 0) {
				logf_("a new version of the plugin is in place, ending this one");
				break;
			}
		}
	}

	release_ptt();
	release_bleep();
	WinHttpWebSocketClose(g_ws, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, NULL, 0);
	WaitForSingleObject(receiver, 2000);
	CloseHandle(receiver);
	WinHttpCloseHandle(g_ws);
	WinHttpCloseHandle(connection);
	WinHttpCloseHandle(session);
	logf_("EasyNoiseDeck stopped");
	if (g_log)
		fclose(g_log);
	return 0;
}
