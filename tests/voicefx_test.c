/* Tests for the voice changer (app/en_voicefx.c). */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../app/en_voicefx.h"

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

/* Strongest frequency between 50 and 1000 Hz (Goertzel scan, 5 Hz steps). */
static double dominant(const float *x, size_t n)
{
	double best = 0.0, best_f = 0.0;
	for (double f = 50.0; f <= 1000.0; f += 5.0) {
		double c = 2.0 * cos(2.0 * PI * f / RATE), s1 = 0.0, s2 = 0.0;
		for (size_t i = 0; i < n; i++) {
			double s0 = x[i] + c * s1 - s2;
			s2 = s1;
			s1 = s0;
		}
		double p = s1 * s1 + s2 * s2 - c * s1 * s2;
		if (p > best) {
			best = p;
			best_f = f;
		}
	}
	return best_f;
}

static float rms(const float *x, size_t n)
{
	double s = 0.0;
	for (size_t i = 0; i < n; i++)
		s += (double)x[i] * x[i];
	return (float)sqrt(s / (double)n);
}

static void sine(float *x, size_t n, double hz)
{
	for (size_t i = 0; i < n; i++)
		x[i] = 0.3f * (float)sin(2.0 * PI * hz * (double)i / RATE);
}

int main(void)
{
	const size_t n = 48000;
	float *x = malloc(n * sizeof(float));
	float *ref = malloc(n * sizeof(float));
	struct en_vfx v;
	struct en_vfx_settings s;

	CHECK(en_vfx_init(&v, RATE), "init");

	/* Off: bit exact. */
	sine(ref, n, 220.0);
	memcpy(x, ref, n * sizeof(float));
	en_vfx_process(&v, x, n);
	CHECK(memcmp(x, ref, n * sizeof(float)) == 0, "off is untouched");

	/* Pitch: an octave up / down / a fifth down. */
	const int pitches[3] = {12, -12, -7};
	const double expect[3] = {400.0, 100.0, 200.0 * pow(2.0, -7.0 / 12.0)};
	for (int k = 0; k < 3; k++) {
		en_vfx_free(&v);
		en_vfx_init(&v, RATE);
		en_vfx_default_settings(&s);
		s.enabled = true;
		s.pitch = pitches[k];
		en_vfx_configure(&v, &s);
		en_vfx_reset(&v);
		sine(x, n, 200.0);
		en_vfx_process(&v, x, n);
		double f = dominant(x + n / 2, n / 2);
		CHECK(fabs(f - expect[k]) < expect[k] * 0.04, "pitch %+d: %.0f Hz, expected %.0f", pitches[k], f, expect[k]);
		CHECK(rms(x + n / 2, n / 2) > 0.15f, "pitch %+d keeps the level: %f", pitches[k], rms(x + n / 2, n / 2));
	}

	/* Every effect: finite, bounded, audible, combined with pitch. */
	for (int e = 0; e < EN_VFX_EFFECT_COUNT; e++) {
		for (int p = -12; p <= 12; p += 12) {
			en_vfx_free(&v);
			en_vfx_init(&v, RATE);
			s.enabled = true;
			s.pitch = p;
			s.effect = e;
			en_vfx_configure(&v, &s);
			en_vfx_reset(&v);
			for (size_t i = 0; i < n; i++)
				x[i] = 0.5f * (float)sin(2.0 * PI * 180.0 * (double)i / RATE) +
				       0.2f * (float)sin(2.0 * PI * 1300.0 * (double)i / RATE);
			en_vfx_process(&v, x, n);
			int finite = 1;
			float peak = 0.0f;
			for (size_t i = 0; i < n; i++) {
				if (!isfinite(x[i]))
					finite = 0;
				peak = fmaxf(peak, fabsf(x[i]));
			}
			CHECK(finite, "effect %d pitch %d finite", e, p);
			CHECK(peak < 2.0f, "effect %d pitch %d bounded: %f", e, p, peak);
			CHECK(rms(x + n / 2, n / 2) > 0.03f, "effect %d pitch %d audible: %f", e, p, rms(x + n / 2, n / 2));
		}
	}

	/* Vocoder: silent without voice (the carrier does not leak), sings on
	 * its own note with voice. */
	{
		en_vfx_free(&v);
		en_vfx_init(&v, RATE);
		s.enabled = true;
		s.pitch = 0;
		s.effect = EN_VFX_VOCODER;
		en_vfx_configure(&v, &s);
		en_vfx_reset(&v);
		memset(x, 0, n * sizeof(float));
		en_vfx_process(&v, x, n);
		CHECK(rms(x, n) < 1e-6f, "vocoder silent without voice: %g", rms(x, n));
		for (size_t i = 0; i < n; i++) /* a voice-like tone at 230 Hz with harmonics */
			x[i] = 0.2f * (float)(sin(2.0 * PI * 230.0 * i / RATE) + 0.6 * sin(2.0 * PI * 460.0 * i / RATE) +
					      0.4 * sin(2.0 * PI * 690.0 * i / RATE));
		en_vfx_process(&v, x, n);
		CHECK(rms(x + n / 2, n / 2) > 0.03f, "vocoder audible: %f", rms(x + n / 2, n / 2));
		double f = dominant(x + n / 2, n / 2);
		double r1 = fmod(f / 98.0, 1.0), r2 = fmod(f / 146.8, 1.0);
		int on_carrier = r1 < 0.06 || r1 > 0.94 || r2 < 0.06 || r2 > 0.94;
		CHECK(on_carrier, "vocoder output on the carrier notes, got %.0f Hz", f);
	}

	/* Choir and ghost keep the voice recognisable in level and stay
	 * silent after it. */
	for (int e = EN_VFX_CHOIR; e <= EN_VFX_GHOST; e++) {
		en_vfx_free(&v);
		en_vfx_init(&v, RATE);
		s.enabled = true;
		s.pitch = 0;
		s.effect = e;
		en_vfx_configure(&v, &s);
		en_vfx_reset(&v);
		sine(x, n, 220.0);
		en_vfx_process(&v, x, n);
		CHECK(rms(x + n / 2, n / 2) > 0.05f, "effect %d level %f", e, rms(x + n / 2, n / 2));
		for (int k = 0; k < 3; k++) { /* reverb tails take a while */
			memset(x, 0, n * sizeof(float));
			en_vfx_process(&v, x, n);
		}
		CHECK(rms(x + n / 2, n / 2) < 1e-3f, "effect %d dies away: %g", e, rms(x + n / 2, n / 2));
	}

	/* Switching on and off fades (no click) and ends untouched. */
	en_vfx_free(&v);
	en_vfx_init(&v, RATE);
	s.enabled = false;
	s.pitch = -5;
	s.effect = EN_VFX_NONE;
	en_vfx_configure(&v, &s);
	sine(x, n, 150.0);
	memcpy(ref, x, n * sizeof(float));
	en_vfx_process(&v, x, 4800);
	s.enabled = true;
	en_vfx_configure(&v, &s);
	en_vfx_process(&v, x + 4800, 19200);
	s.enabled = false;
	en_vfx_configure(&v, &s);
	en_vfx_process(&v, x + 24000, 24000);
	float maxstep = 0.0f;
	for (size_t i = 1; i < n; i++)
		maxstep = fmaxf(maxstep, fabsf(x[i] - x[i - 1]));
	CHECK(maxstep < 0.03f, "no clicks, max step %f", maxstep);
	CHECK(memcmp(x + 30000, ref + 30000, 18000 * sizeof(float)) == 0, "untouched again after the fade");

	/* Back to an effect after another one: no leftovers of its last use. */
	{
		const int fx[] = {EN_VFX_ECHO, EN_VFX_HALL, EN_VFX_CHOIR, EN_VFX_GHOST, EN_VFX_ROBOT};
		for (size_t k = 0; k < sizeof(fx) / sizeof(fx[0]); k++) {
			en_vfx_reset(&v);
			s.enabled = true;
			s.pitch = 0;
			s.effect = fx[k];
			en_vfx_configure(&v, &s);
			for (size_t i = 0; i < n; i++)
				x[i] = 0.3f * sinf((float)i * 0.03f);
			en_vfx_process(&v, x, n);
			s.effect = EN_VFX_RADIO;
			en_vfx_configure(&v, &s);
			memset(x, 0, n * sizeof(float));
			en_vfx_process(&v, x, n);
			s.effect = fx[k];
			en_vfx_configure(&v, &s);
			memset(x, 0, n * sizeof(float));
			en_vfx_process(&v, x, n);
			float p = 0.0f;
			for (size_t i = 0; i < n; i++)
				p = fmaxf(p, fabsf(x[i]));
			CHECK(p < 1e-4f, "effect %d comes back clean, peak %f", fx[k], p);
		}
	}

	/* Bad input and settings. */
	s.enabled = true;
	s.pitch = 99;
	s.effect = 42;
	en_vfx_configure(&v, &s);
	CHECK(v.s.pitch == 12 && v.s.effect == EN_VFX_NONE, "clamped");
	for (size_t i = 0; i < 4800; i++)
		x[i] = i == 10 ? NAN : (i == 20 ? INFINITY : 0.1f);
	en_vfx_process(&v, x, 4800);
	int finite = 1;
	for (size_t i = 0; i < 4800; i++)
		if (!isfinite(x[i]))
			finite = 0;
	CHECK(finite, "NaN/Inf input stays finite");

	en_vfx_free(&v);
	en_vfx_free(&v); /* twice is fine */
	free(x);
	free(ref);
	printf("%d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
