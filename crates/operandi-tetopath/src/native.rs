//! Raw FFI to liboperandi_tetopath (the ot.h boundary).
//!
//! Only the opaque handle and the flat structs cross this line; every
//! tetopath type stays on the C++ side.

use std::ffi::{c_char, c_int, c_void};

/// Version of the C interface (OT_ABI_VERSION in ot.h).
pub const OT_ABI_VERSION: c_int = 7;

/// Struct ids for ot_struct_size.
pub const STRUCT_CONFIG: c_int = 0;
pub const STRUCT_STATUS: c_int = 1;
pub const STRUCT_CALLBACKS: c_int = 2;
pub const STRUCT_AOV: c_int = 3;

/// Render backends (OT_BACKEND_* in ot.h).
pub const OT_BACKEND_METAL: c_int = 0;
pub const OT_BACKEND_CPU: c_int = 1;

#[repr(C)]
pub struct OtConfig {
    pub width: c_int,
    pub height: c_int,
    pub spp: c_int,
    pub film_scale: c_int,
    pub aov_mask: u32,
    pub publish_interval_ms: c_int,
    pub min_display_samples: c_int,
    pub backend: c_int,
    pub start_paused: c_int,
    pub plan_key: u64,
    pub retain_plan: c_int,
    pub navigation: c_int,
    pub label: *const c_char,
}

#[repr(C)]
pub struct OtStatus {
    pub state: c_int,
    pub generation: u32,
    pub pass: c_int,
    pub passes: c_int,
    pub backend: *const c_char,
    pub error: *const c_char,
    pub scene_reused: c_int,
    pub plan_reused: c_int,
    pub denoise: *const c_char,
    pub fog: *const c_char,
    pub light_votes: *const c_char,
}

pub type StatusFn = unsafe extern "C" fn(*mut c_void, *const OtStatus);
pub type ResultFn = unsafe extern "C" fn(*mut c_void, *const f32, c_int, c_int);

/// One requested data pass (OT_STRUCT_AOV in ot.h). `data` is borrowed for
/// the callback only.
#[repr(C)]
pub struct OtAov {
    pub channel: c_int,
    pub width: c_int,
    pub height: c_int,
    pub components: c_int,
    pub data: *const f32,
}
pub type AovFn = unsafe extern "C" fn(*mut c_void, *const OtAov);
/// One renderer diagnostic line (v7): NUL-terminated, no trailing newline,
/// borrowed for the call only.
pub type LogFn = unsafe extern "C" fn(*mut c_void, *const c_char);

#[repr(C)]
pub struct OtCallbacks {
    pub user: *mut c_void,
    pub on_status: Option<StatusFn>,
    pub on_result: Option<ResultFn>,
    pub on_aov: Option<AovFn>,
    pub on_log: Option<LogFn>,
}

#[link(name = "operandi_tetopath")]
unsafe extern "C" {
    pub fn ot_abi_version() -> c_int;
    pub fn ot_struct_size(id: c_int) -> c_int;
    pub fn ot_create(callbacks: *const OtCallbacks) -> *mut c_void;
    pub fn ot_set_scene_json(
        handle: *mut c_void,
        utf8: *const c_char,
        len: usize,
        base_dir: *const c_char,
    ) -> c_int;
    pub fn ot_start(handle: *mut c_void, config: *const OtConfig) -> c_int;
    pub fn ot_update_retained_scene(handle: *mut c_void) -> c_int;
    pub fn ot_start_camera(handle: *mut c_void, config: *const OtConfig) -> c_int;
    pub fn ot_pause(handle: *mut c_void) -> c_int;
    pub fn ot_resume(handle: *mut c_void) -> c_int;
    pub fn ot_finish(handle: *mut c_void) -> c_int;
    pub fn ot_cancel(handle: *mut c_void) -> c_int;
    pub fn ot_snapshot_film(
        handle: *mut c_void,
        generation: u32,
        timeout_ms: c_int,
        out_rgb: *mut *mut f32,
        w: *mut c_int,
        h: *mut c_int,
    ) -> c_int;
    pub fn ot_free_film(handle: *mut c_void, rgb: *mut f32);
    pub fn ot_last_error(handle: *mut c_void) -> *const c_char;
    pub fn ot_destroy(handle: *mut c_void);
}
