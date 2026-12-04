/* Tests for reading GitHub's release answer (app/release_parse.c). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../app/release_parse.h"

static int checks = 0, failures = 0;

#define CHECK(cond, ...)                                                       \
	do {                                                                   \
		checks++;                                                      \
		if (!(cond)) {                                                 \
			failures++;                                            \
			printf("FAIL %s:%d: %s -- ", __FILE__, __LINE__, #cond); \
			printf(__VA_ARGS__);                                   \
			printf("\n");                                          \
		}                                                              \
	} while (0)

/* Shape of a real answer: key order, whitespace, escapes and unrelated
 * fields containing similar text. */
static const char *answer =
	"{\"url\":\"https://api.github.com/repos/Easywipe91/EasyNoise/releases/1\",\"tag_name\":\"v1.4.2\","
	"\"name\":\"EasyNoise v1.4.2\",\"draft\":false,\"author\":{\"login\":\"x\"},"
	"\"assets\":[{\"name\":\"EasyNoise-Setup.exe\",\"browser_download_url\":"
	"\"https://github.com/Easywipe91/EasyNoise/releases/download/v1.4.2/EasyNoise-Setup.exe\"},"
	"{\"name\":\"EasyNoise.exe\",\"label\":null,\"browser_download_url\":"
	"\"https://github.com/Easywipe91/EasyNoise/releases/download/v1.4.2/EasyNoise.exe\"},"
	"{\"name\":\"EasyNoise.exe.sha256\",\"browser_download_url\":"
	"\"https://github.com/Easywipe91/EasyNoise/releases/download/v1.4.2/EasyNoise.exe.sha256\"}],"
	"\"tarball_url\":\"https://api.github.com/x\","
	"\"body\":\"Fix the \\\"hiss\\\" in quiet rooms\\r\\n\\r\\n- better M\\u00fcll filter \\ud83d\\ude80\\n"
	"- path C:\\\\temp\\n\\nCo-Authored-By: Claude <x@y>\\nClaude-Session: https://x\"}";

int main(void)
{
	struct en_release_info info;

	CHECK(en_parse_release_json(answer, &info), "parses");
	CHECK(strcmp(info.tag, "v1.4.2") == 0, "tag %s", info.tag);
	CHECK(strstr(info.exe_url, "/download/v1.4.2/EasyNoise.exe") != NULL, "exe %s", info.exe_url);
	CHECK(strlen(info.exe_url) > 0 && strcmp(info.exe_url + strlen(info.exe_url) - 14, "/EasyNoise.exe") == 0, "exe url ends right");
	CHECK(strstr(info.checksum_url, "EasyNoise.exe.sha256") != NULL, "checksum %s", info.checksum_url);
	CHECK(info.notes != NULL, "notes");
	if (info.notes) {
		CHECK(strstr(info.notes, "Fix the \"hiss\" in quiet rooms") != NULL, "quotes unescaped: %s", info.notes);
		CHECK(strstr(info.notes, "M\xc3\xbcll") != NULL, "umlaut as UTF-8");
		CHECK(strstr(info.notes, "\xf0\x9f\x9a\x80") != NULL, "surrogate pair as one character");
		CHECK(strstr(info.notes, "C:\\temp") != NULL, "backslash");
		CHECK(strstr(info.notes, "Co-Authored-By") == NULL, "co-author line removed");
		CHECK(strstr(info.notes, "Claude-Session") == NULL, "session line removed");
		CHECK(info.notes[strlen(info.notes) - 1] != '\n', "trailing newlines trimmed");
		CHECK(strchr(info.notes, '\r') == NULL, "no carriage returns");
		free(info.notes);
	}

	/* Without the checksum file the release is still parsed; the caller
	 * decides that it is not usable. */
	CHECK(en_parse_release_json("{\"tag_name\":\"v2.0.0\",\"assets\":[],\"body\":null}", &info), "no assets");
	CHECK(info.exe_url[0] == 0 && info.checksum_url[0] == 0 && info.notes == NULL, "nothing found");

	/* Garbage. */
	CHECK(!en_parse_release_json("", &info), "empty");
	CHECK(!en_parse_release_json("{\"message\":\"Not Found\"}", &info), "error answer");
	CHECK(!en_parse_release_json(NULL, &info), "NULL");
	CHECK(!en_parse_release_json("{\"tag_name\": 12}", &info), "tag is not a string");
	CHECK(!en_parse_release_json("{\"tag_name\":\"v1", &info) || info.tag[0] != 0, "cut off string does not crash");
	if (info.notes)
		free(info.notes);

	/* Spaces around the colon, truncated escape at the end. */
	CHECK(en_parse_release_json("{ \"tag_name\" :\n \"v3.1.0\" , \"body\" : \"a\\", &info), "loose formatting");
	CHECK(strcmp(info.tag, "v3.1.0") == 0, "tag %s", info.tag);
	free(info.notes);

	printf("%d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
