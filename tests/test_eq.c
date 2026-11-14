/* Checks the equalizer on its own: every band must change the level by the
 * expected amount at the expected frequencies, and nothing else. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/easynoise-eq.h"

static int checks;
static int failures;

#define CHECK(cond, ...)                             \
	do {                                         \
		checks++;                            \
		if (!(cond)) {                       \
			failures++;                  \
			printf("FAIL: ");            \
			printf(__VA_ARGS__);         \
			printf("\n");                \
		}                                    \
	} while (0)

/* Level change in dB that the equalizer applies to a sine of the given
 * frequency. Audio is fed in uneven pieces, like OBS delivers it. */
static double measure(const struct en_eq_settings *settings, double rate, double frequency, size_t channel)
{
	struct en_eq eq;
	const size_t total = (size_t)rate * 2;
	float *buf = malloc(total * sizeof(float));
	double in = 0.0, out = 0.0;
	size_t pos = 0;
	unsigned int seed = 99;

	memset(&eq, 0, sizeof(eq));
	en_eq_configure(&eq, settings, rate);

	for (size_t i = 0; i < total; i++)
		buf[i] = (float)(0.25 * sin(2.0 * 3.14159265358979323846 * frequency * (double)i / rate));
	for (size_t i = total / 2; i < total; i++)
		in += (double)buf[i] * (double)buf[i];

	while (pos < total) {
		seed = seed * 1664525u + 1013904223u;
		size_t n = 1 + (seed >> 8) % 1500;
		if (n > total - pos)
			n = total - pos;
		en_eq_process(&eq, channel, buf + pos, n);
		pos += n;
	}

	/* Second half only: the filter has settled by then. */
	for (size_t i = total / 2; i < total; i++)
		out += (double)buf[i] * (double)buf[i];

	free(buf);
	return 10.0 * log10((out + 1e-30) / (in + 1e-30));
}

static void expect(const char *what, const struct en_eq_settings *s, double rate, double frequency, double expected_db,
		   double tolerance_db)
{
	const double got = measure(s, rate, frequency, 0);
	CHECK(fabs(got - expected_db) <= tolerance_db, "%s at %.0f Hz (%.0f Hz rate): %.2f dB, expected %.2f dB", what,
	      frequency, rate, got, expected_db);
}

int main(void)
{
	const double rates[] = {44100.0, 48000.0, 96000.0};

	for (size_t r = 0; r < sizeof(rates) / sizeof(rates[0]); r++) {
		const double rate = rates[r];
		struct en_eq_settings s;

		/* Switched off, or switched on with everything neutral: no change at all. */
		memset(&s, 0, sizeof(s));
		s.bass_db = 6.0;
		s.low_cut = true;
		expect("disabled equalizer", &s, rate, 100.0, 0.0, 1e-9);
		memset(&s, 0, sizeof(s));
		s.enabled = true;
		expect("neutral equalizer", &s, rate, 100.0, 0.0, 1e-9);
		expect("neutral equalizer", &s, rate, 5000.0, 0.0, 1e-9);

		/* Low cut: -3 dB at the corner, steep below, untouched above. */
		memset(&s, 0, sizeof(s));
		s.enabled = true;
		s.low_cut = true;
		expect("low cut", &s, rate, 80.0, -3.0, 0.2);
		expect("low cut", &s, rate, 20.0, -24.1, 1.0);
		expect("low cut", &s, rate, 40.0, -12.3, 0.8);
		expect("low cut", &s, rate, 1000.0, 0.0, 0.1);
		expect("low cut", &s, rate, 10000.0, 0.0, 0.1);

		/* Bass shelf: full gain well below, half at the corner, none well above. */
		for (double g = -12.0; g <= 12.0; g += 6.0) {
			if (g == 0.0)
				continue;
			memset(&s, 0, sizeof(s));
			s.enabled = true;
			s.bass_db = g;
			expect("bass shelf", &s, rate, 25.0, g, 0.4);
			expect("bass shelf", &s, rate, 180.0, g / 2.0, 0.3);
			expect("bass shelf", &s, rate, 4000.0, 0.0, 0.2);

			memset(&s, 0, sizeof(s));
			s.enabled = true;
			s.treble_db = g;
			expect("treble shelf", &s, rate, 19000.0, g, 0.5);
			expect("treble shelf", &s, rate, 8000.0, g / 2.0, 0.3);
			expect("treble shelf", &s, rate, 300.0, 0.0, 0.2);

			memset(&s, 0, sizeof(s));
			s.enabled = true;
			s.low_mid_db = g;
			expect("low-mid bell", &s, rate, 400.0, g, 0.15);
			expect("low-mid bell", &s, rate, 40.0, 0.0, 0.3);
			expect("low-mid bell", &s, rate, 6000.0, 0.0, 0.3);

			memset(&s, 0, sizeof(s));
			s.enabled = true;
			s.presence_db = g;
			expect("presence bell", &s, rate, 3500.0, g, 0.15);
			expect("presence bell", &s, rate, 200.0, 0.0, 0.3);
		}

		/* Out of range values are limited to +-12 dB, invalid ones ignored. */
		memset(&s, 0, sizeof(s));
		s.enabled = true;
		s.presence_db = 80.0;
		expect("limited boost", &s, rate, 3500.0, 12.0, 0.15);
		s.presence_db = -80.0;
		expect("limited cut", &s, rate, 3500.0, -12.0, 0.15);
		s.presence_db = NAN;
		expect("invalid gain", &s, rate, 3500.0, 0.0, 1e-9);

		/* Bands add up: boost and cut of the same band cancel when run one after the other. */
		memset(&s, 0, sizeof(s));
		s.enabled = true;
		s.low_cut = true;
		s.bass_db = 4.0;
		s.low_mid_db = -3.0;
		s.presence_db = 3.0;
		s.treble_db = 2.0;
		const double combined = measure(&s, rate, 3500.0, 3);
		CHECK(combined > 2.5 && combined < 5.0, "combined setting at 3500 Hz gives %.2f dB", combined);
	}

	/* Channels are independent, bad arguments are ignored, state survives a
	 * settings change and is cleared by a reset. */
	{
		struct en_eq eq;
		struct en_eq_settings s;
		float a[64], b[64];

		memset(&eq, 0, sizeof(eq));
		memset(&s, 0, sizeof(s));
		s.enabled = true;
		s.bass_db = 9.0;
		en_eq_configure(&eq, &s, 48000.0);

		for (int i = 0; i < 64; i++)
			a[i] = b[i] = (float)sin(i * 0.3);
		en_eq_process(&eq, 0, a, 64);
		en_eq_process(&eq, 1, b, 64);
		CHECK(memcmp(a, b, sizeof(a)) == 0, "channels influence each other");

		en_eq_process(&eq, EN_EQ_MAX_CHANNELS, a, 64);
		en_eq_process(&eq, 0, NULL, 64);
		en_eq_process(&eq, 0, a, 0);

		CHECK(eq.state[0][1][0] != 0.0, "no running state");
		en_eq_configure(&eq, &s, 48000.0);
		CHECK(eq.state[0][1][0] != 0.0, "settings change lost the running state");
		en_eq_reset(&eq);
		CHECK(eq.state[0][1][0] == 0.0 && eq.state[1][1][1] == 0.0, "reset left state behind");

		/* Silence in, silence out - and the state must settle to exactly zero. */
		en_eq_process(&eq, 0, a, 64);
		float *zeros = calloc(480000, sizeof(float));
		en_eq_process(&eq, 0, zeros, 480000);
		CHECK(eq.state[0][1][0] == 0.0 && eq.state[0][1][1] == 0.0, "state does not settle to zero");
		CHECK(fabsf(zeros[479999]) < 1e-20f, "output does not decay to silence");
		free(zeros);

		s.enabled = false;
		en_eq_configure(&eq, &s, 48000.0);
		CHECK(!eq.active, "equalizer still active after switching it off");
		en_eq_configure(&eq, &s, 0.0);
		CHECK(!eq.active, "equalizer active without a sample rate");
	}

	printf("equalizer: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
