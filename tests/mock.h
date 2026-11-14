#pragma once

#include <stdint.h>

/* Same figures as DeepFilterNet3: 48 kHz, 480 sample frames, 1440 samples delay. */
#define MOCK_RATE 48000
#define MOCK_HOP 480
#define MOCK_DELAY 1440

/* mock_df.c */
extern int mock_df_fail_create;
extern int mock_df_fail_clone;
extern int mock_df_fail_process;
extern int mock_df_live_instances;
extern float mock_df_last_atten;
extern float mock_df_last_beta;
extern long mock_df_frames_processed;

/* obs_stubs.c */
extern uint32_t stub_sample_rate;
extern uint32_t stub_channels;
extern long long stub_setting_attenuation;
extern int stub_setting_post_filter;
extern int stub_setting_eq_enabled;
extern int stub_setting_eq_low_cut;
extern double stub_setting_eq_bass;
extern double stub_setting_eq_low_mid;
extern double stub_setting_eq_presence;
extern double stub_setting_eq_treble;
extern int stub_resampler_fail_create;
extern int stub_resampler_fail_resample;
extern long stub_live_allocations;
extern int stub_live_resamplers;
extern int stub_error_logs;
