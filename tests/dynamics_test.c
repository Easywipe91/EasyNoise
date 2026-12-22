/* Tests for the gate / compressor / limiter (app/en_dynamics.c). */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../app/en_dynamics.h"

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

#define RATE 48000.0
#define PI 3.14159265358979

static void sine(float *x, size_t n, float amp, double hz)
{
	for (size_t i = 0; i < n; i++)
		x[i] = amp * (float)sin(2.0 * PI * hz * (double)i / RATE);
}

static float peak(const float *x, size_t n)
{
	float p = 0.0f;
	for (size_t i = 0; i < n; i++)
		if (fabsf(x[i]) > p)
			p = fabsf(x[i]);
	return p;
}

static float rms(const float *x, size_t n)
{
	double s = 0.0;
	for (size_t i = 0; i < n; i++)
		s += (double)x[i] * x[i];
	return (float)sqrt(s / (double)(n ? n : 1));
}

static float db(float v)
{
	return 20.0f * log10f(v + 1e-12f);
}

/* Like speech: syllables, about four a second, with dips between them. */
static void speech(float *x, size_t n, float amp)
{
	sine(x, n, amp, 220.0);
	for (size_t i = 0; i < n; i++) {
		const double e = sin(PI * 4.0 * (double)i / RATE);
		x[i] *= (float)(e * e);
	}
}

static void noise(float *x, size_t n, float level_db)
{
	static unsigned seed = 99;
	const float a = powf(10.0f, level_db / 20.0f) * sqrtf(3.0f);
	for (size_t i = 0; i < n; i++) {
		seed = seed * 1103515245u + 12345u;
		x[i] = ((float)((seed >> 9) & 0xffff) / 32768.0f - 1.0f) * a;
	}
}

int main(void)
{
	const size_t n = (size_t)RATE; /* 1 s */
	float *x = malloc(n * sizeof(float));
	float *ref = malloc(n * sizeof(float));
	struct en_dyn d;
	struct en_dyn_settings s;

	/* Curve */
	CHECK(en_dyn_comp_gain_db(-40.0f, -20.0f, 4.0f) == 0.0f, "below threshold");
	CHECK(fabsf(en_dyn_comp_gain_db(0.0f, -20.0f, 4.0f) - (-15.0f)) < 1e-4f, "20 dB over at 4:1 -> -15 dB");
	{
		float prev = 1.0f;
		int monotonic = 1;
		for (float l = -40.0f; l <= 0.0f; l += 0.25f) {
			float g = en_dyn_comp_gain_db(l, -20.0f, 4.0f);
			float out = l + g;
			if (g > prev + 1e-5f && l > -40.0f)
				monotonic = 0; /* reduction never shrinks with level */
			if (l > -40.0f && out < -40.0f)
				monotonic = 0;
			prev = g;
		}
		CHECK(monotonic, "soft knee is smooth and monotonic");
	}

	/* Everything off except the limiter: below the ceiling the signal only
	 * gets delayed. */
	en_dyn_init(&d, RATE);
	en_dyn_default_settings(&s);
	en_dyn_configure(&d, &s);
	size_t lat = en_dyn_latency(&d);
	CHECK(lat == 72, "1.5 ms look-ahead at 48 kHz, got %zu", lat);
	sine(ref, n, 0.5f, 440.0);
	memcpy(x, ref, n * sizeof(float));
	en_dyn_process(&d, x, n);
	{
		float maxdiff = 0.0f;
		for (size_t i = lat; i < n; i++)
			maxdiff = fmaxf(maxdiff, fabsf(x[i] - ref[i - lat]));
		CHECK(maxdiff < 1e-6f, "transparent below ceiling, diff %g", maxdiff);
		for (size_t i = 0; i < lat; i++)
			CHECK(x[i] == 0.0f, "starts with the delay");
	}

	/* Limiter: a loud signal never exceeds -1 dBFS and is not crushed. */
	en_dyn_init(&d, RATE);
	en_dyn_configure(&d, &s);
	sine(ref, n, 2.0f, 300.0);
	memcpy(x, ref, n * sizeof(float));
	en_dyn_process(&d, x, n);
	CHECK(peak(x, n) <= powf(10.0f, -1.0f / 20.0f) + 1e-6f, "ceiling, peak %g", peak(x, n));
	CHECK(peak(x + n / 2, n / 2) > 0.8f, "still loud, peak %g", peak(x + n / 2, n / 2));
	/* A sudden peak is caught by the look-ahead, not just clipped. */
	{
		en_dyn_init(&d, RATE);
		en_dyn_configure(&d, &s);
		memset(x, 0, n * sizeof(float));
		for (size_t i = 1000; i < 1200; i++)
			x[i] = 1.5f * (float)sin(2.0 * PI * 1000.0 * (double)(i - 1000) / RATE);
		en_dyn_process(&d, x, 4000);
		float ceiling = powf(10.0f, -1.0f / 20.0f);
		size_t clipped = 0;
		for (size_t i = 0; i < 4000; i++)
			if (fabsf(x[i]) >= ceiling - 1e-4f)
				clipped++;
		CHECK(peak(x, 4000) <= ceiling + 1e-6f, "peak limited");
		CHECK(clipped < 30, "few samples at the hard ceiling: %zu", clipped);
	}

	/* Limiter off: passes through (delayed), even above full scale. */
	en_dyn_init(&d, RATE);
	s.limiter = false;
	en_dyn_configure(&d, &s);
	sine(ref, 4800, 1.5f, 300.0);
	memcpy(x, ref, 4800 * sizeof(float));
	en_dyn_process(&d, x, 4800);
	CHECK(fabsf(x[1000] - ref[1000 - lat]) < 1e-6f, "limiter off passes through");

	/* Compressor: 20 dB more input gives much less than 20 dB more output. */
	{
		float out_db[2];
		const float amps[2] = {0.01f, 0.1f};
		for (int k = 0; k < 2; k++) {
			en_dyn_init(&d, RATE);
			en_dyn_default_settings(&s);
			s.comp = true;
			s.comp_threshold_db = -40.0f;
			s.comp_ratio = 4.0f;
			s.comp_makeup_db = 0.0f;
			s.limiter = false;
			en_dyn_configure(&d, &s);
			sine(x, n, amps[k], 200.0);
			en_dyn_process(&d, x, n);
			out_db[k] = db(rms(x + n / 2, n / 2));
		}
		float diff = out_db[1] - out_db[0];
		CHECK(diff > 3.0f && diff < 8.0f, "4:1 above threshold: 20 dB in -> %g dB out", diff);
	}
	/* Make-up gain lifts the level. */
	{
		float a, b;
		en_dyn_init(&d, RATE);
		en_dyn_default_settings(&s);
		s.comp = true;
		s.comp_makeup_db = 0.0f;
		s.limiter = false;
		en_dyn_configure(&d, &s);
		sine(x, n, 0.01f, 200.0);
		en_dyn_process(&d, x, n);
		a = db(rms(x + n / 2, n / 2));
		en_dyn_init(&d, RATE);
		s.comp_makeup_db = 12.0f;
		en_dyn_configure(&d, &s);
		sine(x, n, 0.01f, 200.0);
		en_dyn_process(&d, x, n);
		b = db(rms(x + n / 2, n / 2));
		CHECK(fabsf((b - a) - 12.0f) < 0.1f, "make-up 12 dB, got %g", b - a);
	}

	/* Gate: quiet noise is silenced, speech-level signal passes, no
	 * clicks when it opens. */
	{
		en_dyn_init(&d, RATE);
		en_dyn_default_settings(&s);
		s.gate = true;
		s.gate_threshold_db = -40.0f;
		s.limiter = false;
		en_dyn_configure(&d, &s);
		unsigned seed = 1;
		for (size_t i = 0; i < n; i++) {
			seed = seed * 1103515245u + 12345u;
			x[i] = ((float)((seed >> 9) & 0xffff) / 32768.0f - 1.0f) * 0.001f; /* about -66 dBFS */
		}
		en_dyn_process(&d, x, n);
		CHECK(rms(x + n / 2, n / 2) < 1e-6f, "noise gated, rms %g", rms(x + n / 2, n / 2));

		sine(x, n, 0.1f, 300.0);
		en_dyn_process(&d, x, n);
		CHECK(rms(x + 4800, n - 4800) > 0.06f, "voice passes, rms %g", rms(x + 4800, n - 4800));
		float maxstep = 0.0f;
		for (size_t i = 1; i < 4800; i++)
			maxstep = fmaxf(maxstep, fabsf(x[i] - x[i - 1]));
		CHECK(maxstep < 0.05f, "opens smoothly, max step %g", maxstep);

		/* After the voice stops the gate closes (after its hold time). */
		memset(x, 0, n * sizeof(float));
		en_dyn_process(&d, x, n);
		CHECK(d.gate_gain < 0.01f, "closed again, gain %g", d.gate_gain);

		/* Gate switched off again: unity. */
		s.gate = false;
		en_dyn_configure(&d, &s);
		sine(x, n, 0.001f, 300.0);
		en_dyn_process(&d, x, n);
		CHECK(fabsf(rms(x + n / 2, n / 2) - 0.001f / sqrtf(2.0f)) < 2e-5f, "gate off is unity");
	}

	/* Bad input does not poison the state. */
	{
		en_dyn_init(&d, RATE);
		en_dyn_default_settings(&s);
		s.comp = true;
		s.gate = true;
		en_dyn_configure(&d, &s);
		for (size_t i = 0; i < 4800; i++)
			x[i] = (i == 100) ? NAN : (i == 200 ? INFINITY : 0.2f);
		en_dyn_process(&d, x, 4800);
		int finite = 1;
		for (size_t i = 0; i < 4800; i++)
			if (!isfinite(x[i]))
				finite = 0;
		CHECK(finite, "output stays finite");
		/* Nonsense settings are clamped. */
		s.comp_ratio = NAN;
		s.gate_threshold_db = 99.0f;
		en_dyn_configure(&d, &s);
		CHECK(d.s.comp_ratio == 3.0f && d.s.gate_threshold_db == -10.0f, "clamped");
	}

	free(x);
	free(ref);
	/* Automatic level: quiet and loud speech end up near the target;
	 * pauses do not pull the noise up. */
	{
		const size_t m = (size_t)(RATE * 8); /* 8 s */
		float *y = malloc(m * sizeof(float));
		const float amps[3] = {0.01f, 0.05f, 0.5f}; /* quiet, normal, loud */
		for (int k = 0; k < 3; k++) {
			en_dyn_init(&d, RATE);
			en_dyn_default_settings(&s);
			s.agc = true;
			s.agc_target_db = -18.0f;
			s.limiter = true;
			en_dyn_configure(&d, &s);
			speech(y, m, amps[k]);
			en_dyn_process(&d, y, m);
			float out = db(rms(y + m - (size_t)RATE, (size_t)RATE));
			/* The mean over syllables and dips is 4 dB below the talking level. */
			CHECK(fabsf(out - (-22.0f)) < 2.5f || (k == 0 && out > -18.0f - 12.0f),
			      "agc: %g dBFS in -> %g dBFS out", db(amps[k] / sqrtf(2.0f)), out);
			CHECK(peak(y, m) <= 0.9f, "agc: no clipping, peak %g", peak(y, m));
		}
		/* 0.005 is -49 dBFS: needs 31 dB, at most 20 are allowed. */
		{
			float g = en_dyn_agc_gain_db(&d);
			CHECK(g < -5.0f, "agc: loud input is turned down, gain %g dB", g);
		}
		/* Talk, then a long pause with faint noise: the gain does not climb. */
		en_dyn_init(&d, RATE);
		en_dyn_default_settings(&s);
		s.agc = true;
		s.limiter = false;
		en_dyn_configure(&d, &s);
		speech(y, (size_t)RATE * 3, 0.12f); /* -23 dBFS */
		unsigned seed = 7;
		for (size_t i = (size_t)RATE * 3; i < m; i++) {
			seed = seed * 1103515245u + 12345u;
			y[i] = ((float)((seed >> 9) & 0xffff) / 32768.0f - 1.0f) * 0.0005f; /* about -70 dBFS */
		}
		en_dyn_process(&d, y, (size_t)RATE * 3);
		float g_talk = en_dyn_agc_gain_db(&d);
		en_dyn_process(&d, y + (size_t)RATE * 3, m - (size_t)RATE * 3);
		float g_pause = en_dyn_agc_gain_db(&d);
		CHECK(fabsf(g_pause - g_talk) < 1.0f, "agc: gain held in pauses (%g -> %g dB)", g_talk, g_pause);
		CHECK(g_talk > 2.0f && g_talk < 8.0f, "agc: -23 dBFS needs about +5 dB, got %g", g_talk);

		/* A sudden shout is pulled down within a fraction of a second. */
		en_dyn_init(&d, RATE);
		en_dyn_configure(&d, &s);
		speech(y, (size_t)RATE * 4, 0.02f); /* -37 dBFS, quiet talker */
		speech(y + (size_t)RATE * 4, (size_t)RATE, 0.7f);
		en_dyn_process(&d, y, (size_t)RATE * 5);
		float shout = db(rms(y + (size_t)RATE * 4 + (size_t)(RATE * 0.4), (size_t)(RATE * 0.6)));
		CHECK(shout < -6.0f, "agc: shout after quiet talk at %g dBFS", shout);

		/* Off: passes through unchanged (apart from the delay). */
		en_dyn_init(&d, RATE);
		en_dyn_default_settings(&s);
		s.limiter = false;
		en_dyn_configure(&d, &s);
		CHECK(en_dyn_agc_gain_db(&d) == 0.0f, "agc off: 0 dB");
		/* Steady background noise is not speech, whatever its level. */
		const float levels[4] = {-60.0f, -52.0f, -48.0f, -42.0f};
		for (int k = 0; k < 4; k++) {
			en_dyn_init(&d, RATE);
			en_dyn_default_settings(&s);
			s.agc = true;
			en_dyn_configure(&d, &s);
			noise(y, m, levels[k]);
			en_dyn_process(&d, y, m);
			float o = db(rms(y + m - (size_t)RATE, (size_t)RATE));
			CHECK(fabsf(o - levels[k]) < 2.0f, "agc: noise %g dBFS stays, got %g", levels[k], o);
		}
		/* Noise that is there all the time, and speech on top. */
		{
			float *z = malloc(m * sizeof(float));
			en_dyn_init(&d, RATE);
			en_dyn_configure(&d, &s);
			speech(y, m, 0.05f);
			noise(z, m, -50.0f);
			for (size_t i = 0; i < m; i++)
				y[i] += z[i];
			en_dyn_process(&d, y, m);
			float g1 = en_dyn_agc_gain_db(&d);
			CHECK(g1 > 8.0f, "agc: speech in noise is still raised, %g dB", g1);
			noise(y, m, -50.0f);
			en_dyn_process(&d, y, m);
			float g2 = en_dyn_agc_gain_db(&d);
			CHECK(fabsf(g2 - g1) < 3.0f, "agc: held in a noisy pause, %g -> %g dB", g1, g2);
			free(z);
		}

		/* Switching glides: no step in a constant signal. */
		for (int k = 0; k < 2; k++) {
			en_dyn_init(&d, RATE);
			en_dyn_default_settings(&s);
			s.limiter = false;
			s.agc = k == 0;
			s.comp = k == 1;
			s.comp_makeup_db = 18.0f;
			en_dyn_configure(&d, &s);
			speech(y, m, 0.02f);
			en_dyn_process(&d, y, m);
			for (size_t i = 0; i < 48000; i++)
				y[i] = 0.02f;
			en_dyn_process(&d, y, 24000);
			s.agc = s.comp = false;
			en_dyn_configure(&d, &s);
			en_dyn_process(&d, y + 24000, 24000);
			float step = 0.0f;
			for (size_t i = 23000; i < 48000; i++)
				step = fmaxf(step, fabsf(y[i] - y[i - 1]));
			CHECK(y[23000] > 0.05f && step < 0.001f, "switching off glides: from %g, step %g", y[23000], step);
			CHECK(y[47999] == 0.02f, "exactly unchanged afterwards");
		}
		free(y);
	}

	printf("%d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
