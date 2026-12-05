#!/bin/sh
# Builds and runs the filter tests against the real OBS headers.
#
# Usage: tests/run.sh /path/to/obs-studio   (source tree, version 31.1.1 or newer)
set -eu

OBS_SRC="${1:?usage: tests/run.sh /path/to/obs-studio}"
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
OUT="$HERE/build"
CC="${CC:-cc}"

mkdir -p "$OUT"

# The build system normally generates plugin-support.c from this template.
sed -e 's/@CMAKE_PROJECT_NAME@/easynoise/' -e 's/@CMAKE_PROJECT_VERSION@/test/' \
	"$ROOT/src/plugin-support.c.in" > "$OUT/plugin-support.c"

INCLUDES="-I$HERE/include -I$OBS_SRC/libobs -I$ROOT/src"
WARNINGS="-Wall -Wextra -Werror -Wno-unused-parameter -Wno-missing-field-initializers"

# 1. The plugin entry point must at least compile cleanly.
$CC -std=gnu17 $WARNINGS $INCLUDES -fsyntax-only "$ROOT/src/plugin-main.c"

# 2. Build the real filter with stand-ins for OBS and the engine, with the
#    address and undefined behaviour sanitizers switched on.
$CC -std=gnu17 -g -O1 $WARNINGS $INCLUDES -fsanitize=address,undefined -fno-sanitize-recover=all \
	"$ROOT/src/easynoise-filter.c" "$ROOT/src/easynoise-eq.c" "$OUT/plugin-support.c" \
	"$HERE/mock_df.c" "$HERE/obs_stubs.c" "$HERE/test_filter.c" \
	-lm -o "$OUT/test_filter"

"$OUT/test_filter"

# 3. The equalizer on its own: level changes per band and frequency.
$CC -std=gnu17 -g -O1 $WARNINGS -fsanitize=address,undefined -fno-sanitize-recover=all \
	"$ROOT/src/easynoise-eq.c" "$HERE/test_eq.c" -lm -o "$OUT/test_eq"

"$OUT/test_eq"

# 4. The standalone app's audio pipeline: exact sample checks against the
#    delay-line stand-in, clock drift, underruns, parameters.
$CC -std=gnu17 -g -O1 $WARNINGS -fsanitize=address,undefined -fno-sanitize-recover=all \
	"$ROOT/app/en_core.c" "$ROOT/app/en_dynamics.c" "$ROOT/app/en_voicefx.c" "$ROOT/src/easynoise-eq.c" "$HERE/mock_df.c" "$HERE/core_test.c" \
	-lm -lpthread -o "$OUT/core_test"

"$OUT/core_test"

# 5. The built-in self test with the stand-in engine (pipeline only).
$CC -std=gnu17 -g -O1 $WARNINGS -fsanitize=address,undefined -fno-sanitize-recover=all \
	"$ROOT/app/en_core.c" "$ROOT/app/en_dynamics.c" "$ROOT/app/en_voicefx.c" "$ROOT/app/selftest.c" "$ROOT/src/easynoise-eq.c" "$HERE/mock_df.c" \
	"$HERE/selftest_main.c" -lm -lpthread -o "$OUT/selftest"

"$OUT/selftest" > /dev/null

# 6. Reading GitHub's release answer for the app's updater.
$CC -std=gnu17 -g -O1 $WARNINGS -fsanitize=address,undefined -fno-sanitize-recover=all \
	"$ROOT/app/release_parse.c" "$HERE/release_parse_test.c" -o "$OUT/release_parse_test"

"$OUT/release_parse_test"

# 7. Gate, compressor and limiter of the app.
$CC -std=gnu17 -g -O1 $WARNINGS -fsanitize=address,undefined -fno-sanitize-recover=all \
	"$ROOT/app/en_dynamics.c" "$HERE/dynamics_test.c" -lm -o "$OUT/dynamics_test"

"$OUT/dynamics_test"

# 8. Messages of the Stream Deck plugin.
$CC -std=gnu17 -g -O1 $WARNINGS -fsanitize=address,undefined -fno-sanitize-recover=all \
	"$ROOT/streamdeck/deck_proto.c" "$HERE/deck_proto_test.c" -o "$OUT/deck_proto_test"

"$OUT/deck_proto_test"

# 9. Voice changer.
$CC -std=gnu17 -g -O1 $WARNINGS -fsanitize=address,undefined -fno-sanitize-recover=all \
	"$ROOT/app/en_voicefx.c" "$HERE/voicefx_test.c" -lm -o "$OUT/voicefx_test"

"$OUT/voicefx_test"
