// SPDX-License-Identifier: MIT OR Apache-2.0
//
// Thin C interface around DeepFilterNet (https://github.com/Rikorose/DeepFilterNet)
// for the EasyNoise OBS plugin.
//
// Design rules:
//   * Every exported function tolerates NULL pointers.
//   * No panic may ever cross the FFI boundary: everything that touches the
//     model runs inside `catch_unwind` and reports failure through its return
//     value instead, so the plugin can fall back to passing audio through.
//   * One `EnDf` instance processes exactly one (mono) channel.

use std::panic::{catch_unwind, AssertUnwindSafe};
use std::ptr;
use std::slice;

use df::tract::{DfParams, DfTract, RuntimeParams};
use ndarray::{ArrayView2, ArrayViewMut2};

/// Opaque state handed out to C.
pub struct EnDf {
    model: DfTract,
}

fn new_model() -> Option<DfTract> {
    let params = DfParams::default();
    let runtime = RuntimeParams::default_with_ch(1);
    DfTract::new(params, &runtime).ok()
}

/// Creates a new single channel DeepFilterNet instance using the embedded
/// DeepFilterNet3 model. Returns NULL on failure.
#[no_mangle]
pub extern "C" fn en_df_create() -> *mut EnDf {
    match catch_unwind(new_model) {
        Ok(Some(model)) => Box::into_raw(Box::new(EnDf { model })),
        _ => ptr::null_mut(),
    }
}

/// Creates an independent copy of an existing, freshly created instance.
/// Much cheaper than `en_df_create`. Returns NULL on failure.
///
/// # Safety
/// `st` must be NULL or a pointer returned by `en_df_create`/`en_df_clone`
/// that has not been freed.
#[no_mangle]
pub unsafe extern "C" fn en_df_clone(st: *const EnDf) -> *mut EnDf {
    if st.is_null() {
        return ptr::null_mut();
    }
    let src = &*st;
    match catch_unwind(AssertUnwindSafe(|| src.model.clone())) {
        Ok(model) => Box::into_raw(Box::new(EnDf { model })),
        Err(_) => ptr::null_mut(),
    }
}

/// Number of samples per processing frame (hop size). 0 if `st` is NULL.
///
/// # Safety
/// `st` must be NULL or a valid instance pointer.
#[no_mangle]
pub unsafe extern "C" fn en_df_hop_size(st: *const EnDf) -> usize {
    if st.is_null() {
        return 0;
    }
    (*st).model.hop_size
}

/// Sample rate the model operates at. 0 if `st` is NULL.
///
/// # Safety
/// `st` must be NULL or a valid instance pointer.
#[no_mangle]
pub unsafe extern "C" fn en_df_sample_rate(st: *const EnDf) -> usize {
    if st.is_null() {
        return 0;
    }
    (*st).model.sr
}

/// Algorithmic delay in samples (STFT overlap plus model lookahead).
/// 0 if `st` is NULL.
///
/// # Safety
/// `st` must be NULL or a valid instance pointer.
#[no_mangle]
pub unsafe extern "C" fn en_df_delay_samples(st: *const EnDf) -> usize {
    if st.is_null() {
        return 0;
    }
    let m = &(*st).model;
    m.fft_size.saturating_sub(m.hop_size) + m.lookahead * m.hop_size
}

/// Sets the maximum noise attenuation in dB. Values >= 100 mean "unlimited".
///
/// # Safety
/// `st` must be NULL or a valid instance pointer that is not used by another
/// thread at the same time.
#[no_mangle]
pub unsafe extern "C" fn en_df_set_atten_lim(st: *mut EnDf, lim_db: f32) {
    if st.is_null() || !lim_db.is_finite() {
        return;
    }
    let state = &mut *st;
    let _ = catch_unwind(AssertUnwindSafe(|| state.model.set_atten_lim(lim_db)));
}

/// Sets the post filter strength. 0 disables the post filter.
///
/// # Safety
/// `st` must be NULL or a valid instance pointer that is not used by another
/// thread at the same time.
#[no_mangle]
pub unsafe extern "C" fn en_df_set_post_filter(st: *mut EnDf, beta: f32) {
    if st.is_null() || !beta.is_finite() || beta < 0.0 {
        return;
    }
    let state = &mut *st;
    let _ = catch_unwind(AssertUnwindSafe(|| state.model.set_pf_beta(beta)));
}

/// Sets the local SNR thresholds (in dB) that decide how much of the model
/// runs for a frame: below `min_db` the frame is treated as pure noise, above
/// `max_erb_db` it is treated as clean and left alone, above `max_df_db` only
/// the first stage runs.
///
/// # Safety
/// `st` must be NULL or a valid instance pointer that is not used by another
/// thread at the same time.
#[no_mangle]
pub unsafe extern "C" fn en_df_set_thresholds(
    st: *mut EnDf,
    min_db: f32,
    max_erb_db: f32,
    max_df_db: f32,
) {
    if st.is_null() || !min_db.is_finite() || !max_erb_db.is_finite() || !max_df_db.is_finite() {
        return;
    }
    let model = &mut (*st).model;
    model.min_db_thresh = min_db;
    model.max_db_erb_thresh = max_erb_db;
    model.max_db_df_thresh = max_df_db;
}

/// Processes exactly one frame of `en_df_hop_size()` samples.
///
/// Returns 0 on success. On any failure a non-zero value is returned and the
/// contents of `output` are unspecified; the caller should then use the
/// unprocessed input instead.
///
/// # Safety
/// `st` must be NULL or a valid instance pointer that is not used by another
/// thread at the same time. `input` and `output` must each point to at least
/// `en_df_hop_size()` samples and must not overlap.
#[no_mangle]
pub unsafe extern "C" fn en_df_process(st: *mut EnDf, input: *const f32, output: *mut f32) -> i32 {
    if st.is_null() || input.is_null() || output.is_null() {
        return -1;
    }
    let state = &mut *st;
    let hop = state.model.hop_size;
    if hop == 0 {
        return -1;
    }
    let noisy = slice::from_raw_parts(input, hop);
    let enhanced = slice::from_raw_parts_mut(output, hop);

    let result = catch_unwind(AssertUnwindSafe(|| -> bool {
        let noisy = match ArrayView2::from_shape((1, hop), noisy) {
            Ok(view) => view,
            Err(_) => return false,
        };
        let enhanced = match ArrayViewMut2::from_shape((1, hop), enhanced) {
            Ok(view) => view,
            Err(_) => return false,
        };
        state.model.process(noisy, enhanced).is_ok()
    }));

    match result {
        Ok(true) => 0,
        _ => -1,
    }
}

/// Destroys an instance. NULL is ignored.
///
/// # Safety
/// `st` must be NULL or a valid instance pointer; it must not be used
/// afterwards.
#[no_mangle]
pub unsafe extern "C" fn en_df_free(st: *mut EnDf) {
    if st.is_null() {
        return;
    }
    let boxed = Box::from_raw(st);
    let _ = catch_unwind(AssertUnwindSafe(move || drop(boxed)));
}
