/* Tests for the Stream Deck messages (streamdeck/deck_proto.c). */

#include <stdio.h>
#include <string.h>

#include "../streamdeck/deck_proto.h"

static int checks = 0, failures = 0;
#define CHECK(cond, ...)                                                         \
	do {                                                                     \
		checks++;                                                        \
		if (!(cond)) {                                                   \
			failures++;                                              \
			printf("FAIL %s:%d: %s -- ", __FILE__, __LINE__, #cond); \
			printf(__VA_ARGS__);                                     \
			printf("\n");                                            \
		}                                                                \
	} while (0)

int main(void)
{
	struct deck_event ev;

	/* A real keyDown, with a settings object containing look-alike keys. */
	const char *key_down =
		"{\"action\":\"com.easywipe91.easynoise.mute\",\"event\":\"keyDown\",\"context\":\"A1B2C3\","
		"\"device\":\"D1\",\"payload\":{\"settings\":{\"note\":\"\\\"state\\\": 7, event\"},"
		"\"coordinates\":{\"column\":3,\"row\":1},\"state\":1,\"isInMultiAction\":false}}";
	CHECK(deck_parse_event(key_down, &ev), "parses");
	CHECK(strcmp(ev.event, "keyDown") == 0, "event %s", ev.event);
	CHECK(strcmp(ev.action, "com.easywipe91.easynoise.mute") == 0, "action %s", ev.action);
	CHECK(strcmp(ev.context, "A1B2C3") == 0, "context %s", ev.context);
	CHECK(ev.state == 1, "state %d", ev.state);

	/* Events without payload state / action. */
	CHECK(deck_parse_event("{\"event\":\"systemDidWakeUp\"}", &ev), "wake");
	CHECK(ev.state == -1 && ev.action[0] == 0 && ev.context[0] == 0, "empty fields");
	CHECK(deck_parse_event("{ \"event\" : \"willDisappear\", \"context\":\"x\\\\y\", \"payload\": {\"state\": 0} }", &ev),
	      "spaces");
	CHECK(strcmp(ev.context, "x\\y") == 0 && ev.state == 0, "escaped context %s", ev.context);

	/* Broken input */
	CHECK(!deck_parse_event("", &ev), "empty");
	CHECK(!deck_parse_event(NULL, &ev), "NULL");
	CHECK(!deck_parse_event("{\"event\":", &ev), "cut");
	CHECK(!deck_parse_event("{\"event\":\"keyD", &ev), "cut string");
	CHECK(!deck_parse_event("{\"x\":\"\\", &ev), "cut escape");
	{
		char long_ctx[600] = "{\"event\":\"keyUp\",\"context\":\"";
		memset(long_ctx + strlen(long_ctx), 'c', 400);
		strcat(long_ctx, "\"}");
		CHECK(deck_parse_event(long_ctx, &ev) && strlen(ev.context) == sizeof(ev.context) - 1, "truncated context");
	}

	/* Building messages */
	char buf[256];
	size_t n = deck_make_register(buf, sizeof(buf), "registerPlugin", "ABC");
	CHECK(n && strcmp(buf, "{\"event\":\"registerPlugin\",\"uuid\":\"ABC\"}") == 0, "register: %s", buf);
	n = deck_make_set_state(buf, sizeof(buf), "ctx\"1", 1);
	CHECK(n == strlen(buf) && strcmp(buf, "{\"event\":\"setState\",\"context\":\"ctx\\\"1\",\"payload\":{\"state\":1}}") == 0,
	      "setState: %s", buf);
	n = deck_make_context_event(buf, sizeof(buf), "showAlert", "c\n");
	CHECK(n && strcmp(buf, "{\"event\":\"showAlert\",\"context\":\"c\\u000a\"}") == 0, "alert: %s", buf);
	CHECK(deck_make_set_state(buf, 20, "context", 0) == 0, "too small");
	n = deck_make_set_title(buf, sizeof(buf), "K7", "+3");
	CHECK(n && strcmp(buf, "{\"event\":\"setTitle\",\"context\":\"K7\",\"payload\":{\"title\":\"+3\",\"target\":0}}") == 0,
	      "setTitle: %s", buf);
	/* Round trip */
	n = deck_make_set_state(buf, sizeof(buf), "Q\\Z", 0);
	CHECK(deck_parse_event(buf, &ev) && strcmp(ev.context, "Q\\Z") == 0 && ev.state == 0, "round trip");

	printf("%d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
