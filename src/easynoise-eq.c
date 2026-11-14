/*
EasyNoise - AI noise suppression filter for OBS Studio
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

/* Filter formulas: Robert Bristow-Johnson, "Cookbook formulae for audio
 * equalizer biquad filter coefficients". */

#include "easynoise-eq.h"

#include <math.h>
#include <string.h>

#define EN_PI 3.14159265358979323846

/* Butterworth response for the low cut, moderately wide bells. */
#define EN_EQ_LOW_CUT_Q 0.70710678118654752440
#define EN_EQ_BELL_Q 0.9

enum en_eq_band_index {
	EN_EQ_BAND_LOW_CUT,
	EN_EQ_BAND_BASS,
	EN_EQ_BAND_LOW_MID,
	EN_EQ_BAND_PRESENCE,
	EN_EQ_BAND_TREBLE,
};

enum en_eq_shape { EN_EQ_HIGH_PASS, EN_EQ_LOW_SHELF, EN_EQ_BELL, EN_EQ_HIGH_SHELF };

static double en_eq_clamp_gain(double gain_db)
{
	if (!(gain_db == gain_db)) /* NaN */
		return 0.0;
	if (gain_db > EN_EQ_MAX_GAIN_DB)
		return EN_EQ_MAX_GAIN_DB;
	if (gain_db < -EN_EQ_MAX_GAIN_DB)
		return -EN_EQ_MAX_GAIN_DB;
	return gain_db;
}

static void en_eq_design(struct en_eq_band *band, enum en_eq_shape shape, double frequency, double gain_db,
			 double sample_rate)
{
	double b0, b1, b2, a0, a1, a2;

	/* Keep the frequency safely below half the sample rate. */
	if (frequency > sample_rate * 0.45)
		frequency = sample_rate * 0.45;

	const double w0 = 2.0 * EN_PI * frequency / sample_rate;
	const double cs = cos(w0);
	const double sn = sin(w0);
	const double a = pow(10.0, gain_db / 40.0);

	switch (shape) {
	case EN_EQ_HIGH_PASS: {
		const double alpha = sn / (2.0 * EN_EQ_LOW_CUT_Q);
		b0 = (1.0 + cs) / 2.0;
		b1 = -(1.0 + cs);
		b2 = (1.0 + cs) / 2.0;
		a0 = 1.0 + alpha;
		a1 = -2.0 * cs;
		a2 = 1.0 - alpha;
		break;
	}
	case EN_EQ_BELL: {
		const double alpha = sn / (2.0 * EN_EQ_BELL_Q);
		b0 = 1.0 + alpha * a;
		b1 = -2.0 * cs;
		b2 = 1.0 - alpha * a;
		a0 = 1.0 + alpha / a;
		a1 = -2.0 * cs;
		a2 = 1.0 - alpha / a;
		break;
	}
	case EN_EQ_LOW_SHELF: {
		/* Shelf slope 1 */
		const double alpha = sn / 2.0 * sqrt(2.0);
		const double beta = 2.0 * sqrt(a) * alpha;
		b0 = a * ((a + 1.0) - (a - 1.0) * cs + beta);
		b1 = 2.0 * a * ((a - 1.0) - (a + 1.0) * cs);
		b2 = a * ((a + 1.0) - (a - 1.0) * cs - beta);
		a0 = (a + 1.0) + (a - 1.0) * cs + beta;
		a1 = -2.0 * ((a - 1.0) + (a + 1.0) * cs);
		a2 = (a + 1.0) + (a - 1.0) * cs - beta;
		break;
	}
	case EN_EQ_HIGH_SHELF:
	default: {
		const double alpha = sn / 2.0 * sqrt(2.0);
		const double beta = 2.0 * sqrt(a) * alpha;
		b0 = a * ((a + 1.0) + (a - 1.0) * cs + beta);
		b1 = -2.0 * a * ((a - 1.0) + (a + 1.0) * cs);
		b2 = a * ((a + 1.0) + (a - 1.0) * cs - beta);
		a0 = (a + 1.0) - (a - 1.0) * cs + beta;
		a1 = 2.0 * ((a - 1.0) - (a + 1.0) * cs);
		a2 = (a + 1.0) - (a - 1.0) * cs - beta;
		break;
	}
	}

	band->b0 = b0 / a0;
	band->b1 = b1 / a0;
	band->b2 = b2 / a0;
	band->a1 = a1 / a0;
	band->a2 = a2 / a0;
	band->active = true;
}

void en_eq_configure(struct en_eq *eq, const struct en_eq_settings *settings, double sample_rate)
{
	const double gains[EN_EQ_BANDS] = {
		0.0,
		en_eq_clamp_gain(settings->bass_db),
		en_eq_clamp_gain(settings->low_mid_db),
		en_eq_clamp_gain(settings->presence_db),
		en_eq_clamp_gain(settings->treble_db),
	};
	const double frequencies[EN_EQ_BANDS] = {
		EN_EQ_LOW_CUT_HZ, EN_EQ_BASS_HZ, EN_EQ_LOW_MID_HZ, EN_EQ_PRESENCE_HZ, EN_EQ_TREBLE_HZ,
	};
	const enum en_eq_shape shapes[EN_EQ_BANDS] = {
		EN_EQ_HIGH_PASS, EN_EQ_LOW_SHELF, EN_EQ_BELL, EN_EQ_BELL, EN_EQ_HIGH_SHELF,
	};

	eq->active = false;

	for (size_t b = 0; b < EN_EQ_BANDS; b++) {
		const bool wanted = settings->enabled && sample_rate > 0.0 &&
				    (b == EN_EQ_BAND_LOW_CUT ? settings->low_cut : gains[b] != 0.0);

		if (wanted) {
			en_eq_design(&eq->bands[b], shapes[b], frequencies[b], gains[b], sample_rate);
			eq->active = true;
		} else {
			/* A band that is switched off must not keep old state around. */
			if (eq->bands[b].active) {
				for (size_t c = 0; c < EN_EQ_MAX_CHANNELS; c++) {
					eq->state[c][b][0] = 0.0;
					eq->state[c][b][1] = 0.0;
				}
			}
			eq->bands[b].active = false;
		}
	}
}

void en_eq_reset(struct en_eq *eq)
{
	memset(eq->state, 0, sizeof(eq->state));
}

void en_eq_process(struct en_eq *eq, size_t channel, float *samples, size_t frames)
{
	if (!eq->active || channel >= EN_EQ_MAX_CHANNELS || !samples)
		return;

	for (size_t b = 0; b < EN_EQ_BANDS; b++) {
		const struct en_eq_band *band = &eq->bands[b];
		if (!band->active)
			continue;

		/* Transposed direct form II */
		double s1 = eq->state[channel][b][0];
		double s2 = eq->state[channel][b][1];

		for (size_t i = 0; i < frames; i++) {
			const double x = (double)samples[i];
			const double y = band->b0 * x + s1;
			s1 = band->b1 * x - band->a1 * y + s2;
			s2 = band->b2 * x - band->a2 * y;
			samples[i] = (float)y;
		}

		/* Stop the state from decaying into extremely small numbers,
		 * which are very slow to calculate with on some processors. */
		if (fabs(s1) < 1e-25)
			s1 = 0.0;
		if (fabs(s2) < 1e-25)
			s2 = 0.0;

		eq->state[channel][b][0] = s1;
		eq->state[channel][b][1] = s2;
	}
}
