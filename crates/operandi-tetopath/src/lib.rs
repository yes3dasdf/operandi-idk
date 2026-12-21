//! Live preview through the tetopath path tracer.
//!
//! M0 spike: build a scene from JSON, render it through the native
//! library, and pull the linear film back. The C boundary is `native/ot.h`
//! (see `crates/operandi-tetopath/native/ot.h`); this crate is the Rust
//! side of it and stays out of tetopath's C++ types.
//!
//! The library is built separately by `scripts/build-tetopath.sh`. Without
//! the `tetopath` feature the crate still compiles, and opening a session
//! reports that the renderer isn't included.

use std::collections::VecDeque;
use std::sync::Mutex;
use std::sync::mpsc::Receiver;
#[cfg(feature = "tetopath")]
use std::sync::mpsc::Sender;
use std::time::Duration;

#[cfg(feature = "tetopath")]
mod native;

pub mod live;
pub mod packet;
pub mod preview;
pub mod scene;
pub mod still;

/// Version of the C interface this crate speaks (OT_ABI_VERSION in ot.h).
pub const OT_ABI_VERSION: i32 = 7;

/// What a build without the renderer says.
pub const NOT_INCLUDED: &str = "This build of Operandi doesn't include the tetopath renderer. Run \
     scripts/build-tetopath.sh and build with --features tetopath.";

/// Where a render runs.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Backend {
    /// tetopath's product backend (Metal, macOS only).
    Metal,
    /// tetopath's CPU oracle: the test and CLI backend.
    Cpu,
}

/// The state of a render generation.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum State {
    Idle,
    Rendering,
    Paused,
    Done,
    Failed,
}

impl State {
    #[cfg(feature = "tetopath")]
    fn from_raw(raw: i32) -> Self {
        match raw {
            1 => State::Rendering,
            2 => State::Paused,
            3 => State::Done,
            4 => State::Failed,
            _ => State::Idle,
        }
    }
}

/// What a generation is doing.
#[derive(Clone, Debug, PartialEq)]
pub struct Status {
    pub state: State,
    pub generation: u32,
    pub pass: i32,
    pub passes: i32,
    pub backend: String,
    /// Non-empty when the generation failed.
    pub error: String,
    /// A camera-only restart reused the previous scene clone.
    pub scene_reused: bool,
    /// The backend reused its retained plan.
    pub plan_reused: bool,
    /// The filter that actually ran on the last publish, in tetopath's own
    /// words ("off", "metalfx", "oidn ...", "bilateral fallback: ...", or a
    /// named deferral). Empty before the first publish.
    pub denoise: String,
    /// The last depth-fog result, in tetopath's own words ("off",
    /// "identity (density 0)", "identity (depth guide unavailable)" or
    /// "depth"). Empty before the first publish.
    pub fog: String,
    /// The finished generation's light-vote summary (S1): "ai: N
    /// updates, M observations" (plus a dropped count when the
    /// observation ring overflowed). Empty for uniform sampling and
    /// before the first finished generation.
    pub light_votes: String,
}

/// How a generation runs.
#[derive(Clone, Debug)]
pub struct Config {
    pub width: i32,
    pub height: i32,
    pub spp: i32,
    pub film_scale: i32,
    /// Bits of [`AovChannel::bit`] to return beside the beauty film. 0 asks
    /// for none; tetopath returns each requested pass through
    /// [`Message::Aov`] after the film.
    pub aov_mask: u32,
    pub publish_interval_ms: i32,
    pub min_display_samples: i32,
    pub backend: Backend,
    pub start_paused: bool,
    /// Retained-plan identity: a hash of the scene without its camera item.
    /// Non-zero lets tetopath reuse translated plans and GPU buffers across
    /// generations; 0 means unknown (full rebuild).
    pub plan_key: u64,
    /// Ask tetopath to reuse a plan matching `plan_key`.
    pub retain_plan: bool,
    /// A transient view-camera restart rather than a document camera edit.
    pub navigation: bool,
    /// Why this render started ("camera", "manual", ...).
    pub label: String,
}

impl Default for Config {
    fn default() -> Self {
        Self {
            width: 320,
            height: 240,
            spp: 64,
            film_scale: 1,
            aov_mask: 0,
            publish_interval_ms: 0,
            min_display_samples: 0,
            backend: Backend::Metal,
            start_paused: false,
            plan_key: 0,
            retain_plan: false,
            navigation: false,
            label: String::new(),
        }
    }
}

/// A linear frame: RGB floats, row-major, top row first.
#[derive(Clone, Debug)]
pub struct Film {
    pub rgb: Vec<f32>,
    pub width: i32,
    pub height: i32,
}

/// A data pass tetopath can return beside the beauty film (its AovChannel
/// values; beauty itself is the [`Film`]).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum AovChannel {
    Normal,
    Depth,
    Material,
    Albedo,
    Noise,
    VolumeDepth,
    Density,
    Temperature,
    Flame,
    Motion,
}

impl AovChannel {
    pub const ALL: [AovChannel; 10] = [
        AovChannel::Normal,
        AovChannel::Depth,
        AovChannel::Material,
        AovChannel::Albedo,
        AovChannel::Noise,
        AovChannel::VolumeDepth,
        AovChannel::Density,
        AovChannel::Temperature,
        AovChannel::Flame,
        AovChannel::Motion,
    ];

    /// tetopath's AovMaskBit (aov.h), the value `Config.aov_mask` takes.
    pub fn bit(self) -> u32 {
        match self {
            AovChannel::Normal => 1 << 0,
            AovChannel::Depth => 1 << 1,
            AovChannel::Material => 1 << 2,
            AovChannel::Albedo => 1 << 3,
            AovChannel::Noise => 1 << 4,
            AovChannel::VolumeDepth => 1 << 5,
            AovChannel::Density => 1 << 6,
            AovChannel::Temperature => 1 << 7,
            AovChannel::Flame => 1 << 8,
            AovChannel::Motion => 1 << 9,
        }
    }

    /// tetopath's AovChannel value; beauty is 0 and has no data pass.
    pub fn raw(self) -> i32 {
        AovChannel::ALL
            .iter()
            .position(|c| *c == self)
            .map_or(0, |i| i as i32 + 1)
    }

    pub fn from_raw(raw: i32) -> Option<Self> {
        let index = usize::try_from(raw).ok()?.checked_sub(1)?;
        AovChannel::ALL.get(index).copied()
    }

    /// Floats per pixel.
    pub fn components(self) -> usize {
        match self {
            AovChannel::Normal | AovChannel::Albedo => 3,
            AovChannel::Motion => 2,
            _ => 1,
        }
    }

    /// tetopath's own channel name (aov.h).
    pub fn name(self) -> &'static str {
        match self {
            AovChannel::Normal => "normal",
            AovChannel::Depth => "depth",
            AovChannel::Material => "material",
            AovChannel::Albedo => "albedo",
            AovChannel::Noise => "noise",
            AovChannel::VolumeDepth => "volumeDepth",
            AovChannel::Density => "density",
            AovChannel::Temperature => "temperature",
            AovChannel::Flame => "flame",
            AovChannel::Motion => "motion",
        }
    }
}

/// The tetopath data pass behind a Cycles pass (Q2). Only Depth, Normal and
/// Diffuse Color have a Render Output the Preview can fill from its AOVs;
/// the packet names the other passes it cannot produce and leaves them out.
pub fn aov_channel(pass: operandi_render::Pass) -> Option<AovChannel> {
    match pass {
        operandi_render::Pass::Depth => Some(AovChannel::Depth),
        operandi_render::Pass::Normal => Some(AovChannel::Normal),
        // tetopath's albedo is the surface's linear base colour, which is
        // what the Diffuse Color output reads.
        operandi_render::Pass::DiffuseColor => Some(AovChannel::Albedo),
        _ => None,
    }
}

/// Whether the Preview can produce a Render Output of `effect` from its AOVs
/// (Q2). A grouped output needs a Material Group coverage pass tetopath
/// doesn't have, so it stays out.
pub fn output_supported(effect: operandi_core::shader_tree::OutputEffect, in_group: bool) -> bool {
    use operandi_core::shader_tree::OutputEffect as O;
    !in_group
        && matches!(
            effect,
            O::Depth | O::ShadingNormal | O::GeometricNormal | O::DiffuseColor
        )
}

/// One requested data pass: `width * height * components` floats, row-major,
/// top row first.
#[derive(Clone, Debug)]
pub struct Aov {
    pub channel: AovChannel,
    pub width: i32,
    pub height: i32,
    pub components: usize,
    pub data: Vec<f32>,
}

/// What the native library sends back.
#[derive(Clone, Debug)]
pub enum Message {
    /// A state change (running, paused, done, failed).
    Status(Status),
    /// The final linear frame of a generation.
    Linear(Film),
    /// One requested data pass, after the frame.
    Aov(Aov),
}

/// How many native renderer log lines [`drain_native_log`] keeps. A render
/// emits a handful (publish stats, shader-load stats when enabled, archive
/// warnings); the cap only bounds a long session nobody drains.
pub const NATIVE_LOG_CAP: usize = 500;

/// Native renderer log lines (`on_log`, v7) not yet drained. Process-global
/// rather than per-session: the lines come from emitters with no session of
/// their own (the Metal pipeline singleton, the supervisor's publish
/// stats), and any session's render may produce them. Poison is recovered
/// from instead of panicking: this is written from the renderer's worker
/// threads, where a panic would cross the C boundary.
static NATIVE_LOG: Mutex<VecDeque<String>> = Mutex::new(VecDeque::new());

/// Takes the native renderer's log lines collected since the last drain,
/// oldest first. The Preview drains this each frame into its Tetopath
/// Log window's Native tab.
pub fn drain_native_log() -> Vec<String> {
    let mut lines = NATIVE_LOG
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    lines.drain(..).collect()
}

#[cfg(feature = "tetopath")]
fn push_native_log_line(line: String) {
    let line = line.trim_end_matches(['\r', '\n']).to_string();
    if line.is_empty() {
        return;
    }
    let mut lines = NATIVE_LOG
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    if lines.len() >= NATIVE_LOG_CAP {
        lines.pop_front();
    }
    lines.push_back(line);
}

/// A live render session: one native handle plus the channel its worker
/// reports through. The worker is tetopath's; callbacks are copied into
/// the channel and never touch the UI.
pub struct LiveSession {
    rx: Receiver<Message>,
    #[cfg(feature = "tetopath")]
    inner: Session,
}

#[cfg(feature = "tetopath")]
mod inner_session {
    use super::native;
    use std::ffi::{CStr, c_char, c_void};

    /// The native handle and the channel sender its callbacks use.
    pub struct Session {
        pub handle: *mut c_void,
        pub user: *mut c_void,
    }

    impl Session {
        pub fn last_error(&self) -> String {
            let raw = unsafe { native::ot_last_error(self.handle) };
            if raw.is_null() {
                return String::new();
            }
            unsafe { CStr::from_ptr(raw) }
                .to_string_lossy()
                .into_owned()
        }
    }

    /// Reads a C string that may be null.
    pub fn c_string(raw: *const c_char) -> String {
        if raw.is_null() {
            return String::new();
        }
        unsafe { CStr::from_ptr(raw) }
            .to_string_lossy()
            .into_owned()
    }
}

#[cfg(feature = "tetopath")]
use inner_session::{Session, c_string};

/// Builds the C config; the label's `CString` must outlive the returned
/// struct.
#[cfg(feature = "tetopath")]
fn raw_config(config: &Config) -> Result<(std::ffi::CString, native::OtConfig), String> {
    let label = std::ffi::CString::new(config.label.clone())
        .map_err(|_| "tetopath: label has a NUL".to_string())?;
    let raw = native::OtConfig {
        width: config.width,
        height: config.height,
        spp: config.spp,
        film_scale: config.film_scale,
        aov_mask: config.aov_mask,
        publish_interval_ms: config.publish_interval_ms,
        min_display_samples: config.min_display_samples,
        backend: match config.backend {
            Backend::Metal => native::OT_BACKEND_METAL,
            Backend::Cpu => native::OT_BACKEND_CPU,
        },
        start_paused: i32::from(config.start_paused),
        plan_key: config.plan_key,
        retain_plan: i32::from(config.retain_plan),
        navigation: i32::from(config.navigation),
        label: label.as_ptr(),
    };
    Ok((label, raw))
}

impl LiveSession {
    /// Opens a session and checks that the library speaks this ABI.
    pub fn new() -> Result<Self, String> {
        #[cfg(not(feature = "tetopath"))]
        {
            Err(NOT_INCLUDED.to_string())
        }
        #[cfg(feature = "tetopath")]
        {
            let (tx, rx) = std::sync::mpsc::channel();
            let user = Box::into_raw(Box::new(tx)) as *mut std::ffi::c_void;
            let callbacks = native::OtCallbacks {
                user,
                on_status: Some(on_status),
                on_result: Some(on_result),
                on_aov: Some(on_aov),
                on_log: Some(on_log),
            };
            let handle = unsafe { native::ot_create(&callbacks) };
            if handle.is_null() {
                // SAFETY: the box was just created and never handed over.
                unsafe { drop(Box::from_raw(user as *mut Sender<Message>)) };
                return Err("tetopath: the library refused to create a session".into());
            }
            let session = Self {
                rx,
                inner: Session { handle, user },
            };
            if let Err(error) = session.check_abi() {
                drop(session);
                return Err(error);
            }
            Ok(session)
        }
    }

    /// True when this build links the renderer.
    pub fn available() -> bool {
        cfg!(feature = "tetopath")
    }

    /// Replaces the scene. `base_dir` resolves the scene's file payloads.
    pub fn set_scene_json(
        &self,
        json: &str,
        base_dir: Option<&std::path::Path>,
    ) -> Result<(), String> {
        #[cfg(not(feature = "tetopath"))]
        {
            let _ = (json, base_dir);
            Err(NOT_INCLUDED.to_string())
        }
        #[cfg(feature = "tetopath")]
        {
            let dir = match base_dir {
                Some(path) => {
                    let text = path.to_string_lossy().into_owned();
                    Some(
                        std::ffi::CString::new(text)
                            .map_err(|_| "tetopath: base dir has a NUL".to_string())?,
                    )
                }
                None => None,
            };
            let dir_ptr = dir.as_ref().map_or(std::ptr::null(), |c| c.as_ptr());
            let code = unsafe {
                native::ot_set_scene_json(
                    self.inner.handle,
                    json.as_ptr().cast::<std::ffi::c_char>(),
                    json.len(),
                    dir_ptr,
                )
            };
            if code == 0 {
                Ok(())
            } else {
                Err(format!("tetopath: scene rejected ({})", self.last_error()))
            }
        }
    }

    /// Starts a full generation from the scene last set; returns its id.
    pub fn start(&self, config: &Config) -> Result<u32, String> {
        #[cfg(not(feature = "tetopath"))]
        {
            let _ = config;
            Err(NOT_INCLUDED.to_string())
        }
        #[cfg(feature = "tetopath")]
        {
            let (_label, raw) = raw_config(config)?;
            let code = unsafe { native::ot_start(self.inner.handle, &raw) };
            if code > 0 {
                Ok(code as u32)
            } else {
                Err(format!("tetopath: start failed ({})", self.last_error()))
            }
        }
    }

    /// Replaces the scene a camera-only restart reuses with the one last set.
    pub fn update_retained_scene(&self) -> Result<(), String> {
        #[cfg(not(feature = "tetopath"))]
        {
            Err(NOT_INCLUDED.to_string())
        }
        #[cfg(feature = "tetopath")]
        {
            let code = unsafe { native::ot_update_retained_scene(self.inner.handle) };
            if code == 0 {
                Ok(())
            } else {
                Err(format!(
                    "tetopath: retained scene update failed ({})",
                    self.last_error()
                ))
            }
        }
    }

    /// Starts a camera-only generation from the retained scene; returns its
    /// id. Call [`LiveSession::update_retained_scene`] first when the
    /// document camera changed.
    pub fn start_camera(&self, config: &Config) -> Result<u32, String> {
        #[cfg(not(feature = "tetopath"))]
        {
            let _ = config;
            Err(NOT_INCLUDED.to_string())
        }
        #[cfg(feature = "tetopath")]
        {
            let (_label, raw) = raw_config(config)?;
            let code = unsafe { native::ot_start_camera(self.inner.handle, &raw) };
            if code > 0 {
                Ok(code as u32)
            } else {
                Err(format!(
                    "tetopath: camera restart failed ({})",
                    self.last_error()
                ))
            }
        }
    }

    /// Pauses the generation; its film stays.
    pub fn pause(&self) -> Result<(), String> {
        #[cfg(not(feature = "tetopath"))]
        {
            Err(NOT_INCLUDED.to_string())
        }
        #[cfg(feature = "tetopath")]
        {
            self.control(native::ot_pause)
        }
    }

    /// Resumes a paused generation.
    pub fn resume(&self) -> Result<(), String> {
        #[cfg(not(feature = "tetopath"))]
        {
            Err(NOT_INCLUDED.to_string())
        }
        #[cfg(feature = "tetopath")]
        {
            self.control(native::ot_resume)
        }
    }

    /// Stops sampling at the next batch boundary and keeps the film.
    pub fn finish(&self) -> Result<(), String> {
        #[cfg(not(feature = "tetopath"))]
        {
            Err(NOT_INCLUDED.to_string())
        }
        #[cfg(feature = "tetopath")]
        {
            self.control(native::ot_finish)
        }
    }

    /// Cancels the generation; the status returns to idle.
    pub fn cancel(&self) -> Result<(), String> {
        #[cfg(not(feature = "tetopath"))]
        {
            Err(NOT_INCLUDED.to_string())
        }
        #[cfg(feature = "tetopath")]
        {
            self.control(native::ot_cancel)
        }
    }

    /// Copies the current linear film.
    pub fn snapshot_film(&self, generation: u32, timeout_ms: i32) -> Result<Film, String> {
        #[cfg(not(feature = "tetopath"))]
        {
            let _ = (generation, timeout_ms);
            Err(NOT_INCLUDED.to_string())
        }
        #[cfg(feature = "tetopath")]
        {
            let mut rgb: *mut f32 = std::ptr::null_mut();
            let mut width: i32 = 0;
            let mut height: i32 = 0;
            let code = unsafe {
                native::ot_snapshot_film(
                    self.inner.handle,
                    generation,
                    timeout_ms,
                    &mut rgb,
                    &mut width,
                    &mut height,
                )
            };
            if code != 0 {
                return Err(format!("tetopath: no film ({})", self.last_error()));
            }
            let count = (width.max(0) * height.max(0)) as usize * 3;
            let film = if count == 0 {
                Film {
                    rgb: Vec::new(),
                    width,
                    height,
                }
            } else {
                // SAFETY: the library filled rgb with count floats and
                // hands ownership to us until ot_free_film.
                let slice = unsafe { std::slice::from_raw_parts(rgb, count) };
                let owned = slice.to_vec();
                unsafe { native::ot_free_film(self.inner.handle, rgb) };
                Film {
                    rgb: owned,
                    width,
                    height,
                }
            };
            Ok(film)
        }
    }

    /// The next message, if one is waiting.
    pub fn try_message(&self) -> Option<Message> {
        self.rx.try_recv().ok()
    }

    /// The next message, waiting up to `timeout`.
    pub fn wait_message(&self, timeout: Duration) -> Option<Message> {
        self.rx.recv_timeout(timeout).ok()
    }

    /// The library's last error message.
    pub fn last_error(&self) -> String {
        #[cfg(not(feature = "tetopath"))]
        {
            NOT_INCLUDED.to_string()
        }
        #[cfg(feature = "tetopath")]
        {
            self.inner.last_error()
        }
    }

    #[cfg(feature = "tetopath")]
    fn control(
        &self,
        call: unsafe extern "C" fn(*mut std::ffi::c_void) -> i32,
    ) -> Result<(), String> {
        let code = unsafe { call(self.inner.handle) };
        if code == 0 {
            Ok(())
        } else {
            Err(format!(
                "tetopath: control call failed ({})",
                self.last_error()
            ))
        }
    }

    /// Refuses a library left over from an older build.
    #[cfg(feature = "tetopath")]
    fn check_abi(&self) -> Result<(), String> {
        let version = unsafe { native::ot_abi_version() };
        check_abi_version(version, native::OT_ABI_VERSION)?;
        for (id, size) in [
            (
                native::STRUCT_CONFIG,
                std::mem::size_of::<native::OtConfig>(),
            ),
            (
                native::STRUCT_STATUS,
                std::mem::size_of::<native::OtStatus>(),
            ),
            (
                native::STRUCT_CALLBACKS,
                std::mem::size_of::<native::OtCallbacks>(),
            ),
            (native::STRUCT_AOV, std::mem::size_of::<native::OtAov>()),
        ] {
            let got = unsafe { native::ot_struct_size(id) } as usize;
            if got != size {
                return Err(format!(
                    "tetopath: library struct {id} is {got} bytes, this crate \
                     expects {size}. Rerun scripts/build-tetopath.sh."
                ));
            }
        }
        Ok(())
    }
}

#[cfg(feature = "tetopath")]
impl Drop for LiveSession {
    fn drop(&mut self) {
        // The library stops and joins its worker before it frees the handle,
        // so no callback can arrive after this.
        unsafe {
            native::ot_cancel(self.inner.handle);
            native::ot_destroy(self.inner.handle);
            drop(Box::from_raw(self.inner.user as *mut Sender<Message>));
        }
    }
}

/// Refuses a library built against another version of `ot.h`. Kept apart
/// from [`LiveSession::check_abi`] so the refusal itself is testable without
/// an old library to load.
#[cfg(feature = "tetopath")]
fn check_abi_version(version: i32, expected: i32) -> Result<(), String> {
    if version != expected {
        return Err(format!(
            "tetopath: library speaks ABI {version}, this crate speaks {expected}. \
             Rerun scripts/build-tetopath.sh."
        ));
    }
    Ok(())
}

#[cfg(feature = "tetopath")]
unsafe extern "C" fn on_status(user: *mut std::ffi::c_void, status: *const native::OtStatus) {
    if user.is_null() || status.is_null() {
        return;
    }
    // SAFETY: the library passes the status by pointer for the call, and
    // `user` is the Sender box created in LiveSession::new.
    let raw = unsafe { &*status };
    let sender = unsafe { &*(user as *const Sender<Message>) };
    let _ = sender.send(Message::Status(Status {
        state: State::from_raw(raw.state),
        generation: raw.generation,
        pass: raw.pass,
        passes: raw.passes,
        backend: c_string(raw.backend),
        error: c_string(raw.error),
        scene_reused: raw.scene_reused != 0,
        plan_reused: raw.plan_reused != 0,
        denoise: c_string(raw.denoise),
        fog: c_string(raw.fog),
        light_votes: c_string(raw.light_votes),
    }));
}

#[cfg(feature = "tetopath")]
unsafe extern "C" fn on_result(
    user: *mut std::ffi::c_void,
    linear: *const f32,
    width: i32,
    height: i32,
) {
    if user.is_null() || linear.is_null() {
        return;
    }
    let count = (width.max(0) * height.max(0)) as usize * 3;
    // SAFETY: the library passes w*h*3 floats for the call; the slice is
    // copied before the callback returns.
    let slice = unsafe { std::slice::from_raw_parts(linear, count) };
    let rgb = slice.to_vec();
    let sender = unsafe { &*(user as *const Sender<Message>) };
    let _ = sender.send(Message::Linear(Film { rgb, width, height }));
}

#[cfg(feature = "tetopath")]
unsafe extern "C" fn on_aov(user: *mut std::ffi::c_void, aov: *const native::OtAov) {
    if user.is_null() || aov.is_null() {
        return;
    }
    // SAFETY: the library passes the plane by pointer for the call, and
    // `user` is the Sender box created in LiveSession::new.
    let raw = unsafe { &*aov };
    let Some(channel) = AovChannel::from_raw(raw.channel) else {
        return;
    };
    let Some(components) = usize::try_from(raw.components).ok() else {
        return;
    };
    // The plane's shape is part of the ABI contract; a plane that does not
    // match its channel would be copied at the wrong stride.
    if components != channel.components() || raw.width <= 0 || raw.height <= 0 {
        return;
    }
    if raw.data.is_null() {
        return;
    }
    let count = raw.width as usize * raw.height as usize * components;
    // SAFETY: the library passes width*height*components floats for the
    // call; the slice is copied before the callback returns.
    let data = unsafe { std::slice::from_raw_parts(raw.data, count) }.to_vec();
    let sender = unsafe { &*(user as *const Sender<Message>) };
    let _ = sender.send(Message::Aov(Aov {
        channel,
        width: raw.width,
        height: raw.height,
        components,
        data,
    }));
}

/// v7: one native renderer diagnostic line. Copies into the process-global
/// log buffer ([`drain_native_log`]) rather than the session channel: the
/// emitters are not per-session, and a still render's lines should reach
/// the same log as the live Preview's.
#[cfg(feature = "tetopath")]
unsafe extern "C" fn on_log(_user: *mut std::ffi::c_void, line: *const std::ffi::c_char) {
    push_native_log_line(c_string(line));
}

#[cfg(all(test, feature = "tetopath"))]
pub(crate) mod tests {
    use super::*;
    use std::fs;
    use std::path::{Path, PathBuf};

    /// A unit cube, centred on the origin.
    pub(crate) const CUBE_OBJ: &str = "\
v -0.5 -0.5 -0.5
v  0.5 -0.5 -0.5
v  0.5  0.5 -0.5
v -0.5  0.5 -0.5
v -0.5 -0.5  0.5
v  0.5 -0.5  0.5
v  0.5  0.5  0.5
v -0.5  0.5  0.5
f 1 3 2
f 1 4 3
f 5 6 7
f 5 7 8
f 1 2 6
f 1 6 5
f 2 3 7
f 2 7 6
f 3 4 8
f 3 8 7
f 4 1 5
f 4 5 8
";

    /// A camera, a sun, the cube and a simple surface: the smallest scene
    /// tetopath renders (the same item vocabulary as its own fixtures).
    pub(crate) const CUBE_SCENE: &str = r#"{
  "format": "tetopath-scene",
  "version": 1,
  "items": [
    {
      "id": 1,
      "name": "camera",
      "type": "Camera",
      "channels": {
        "position": {"type": "color", "v": [0.0, 1.4, 3.4]},
        "target": {"type": "color", "v": [0.0, 0.3, 0.0]},
        "up": {"type": "color", "v": [0.0, 1.0, 0.0]},
        "fov": {"type": "float", "v": 40.0}
      }
    },
    {
      "id": 2,
      "name": "sun",
      "type": "SunLight",
      "channels": {
        "enabled": {"type": "bool", "v": true},
        "color": {"type": "color", "v": [1.0, 0.97, 0.9]},
        "intensity": {"type": "float", "v": 4.0},
        "direction": {"type": "color", "v": [0.3, -1.0, 0.2]}
      }
    },
    {
      "id": 3,
      "name": "cube",
      "type": "MeshRef",
      "channels": {
        "meshFile": {"type": "string", "v": "cube.obj"},
        "position": {"type": "color", "v": [0.0, 0.0, 0.0]},
        "rotation": {"type": "color", "v": [0.0, 0.0, 0.0]},
        "scale": {"type": "color", "v": [1.0, 1.0, 1.0]},
        "smoothShading": {"type": "bool", "v": false},
        "subdivisionLevel": {"type": "int", "v": 0},
        "material": {"type": "string", "v": "paint"}
      }
    },
    {
      "id": 4,
      "name": "paint",
      "type": "Material",
      "channels": {
        "model": {"type": "string", "v": "Specular"},
        "albedo": {"type": "color", "v": [0.65, 0.12, 0.1]},
        "roughness": {"type": "float", "v": 0.4},
        "specular": {"type": "float", "v": 0.05}
      }
    },
    {
      "id": 5,
      "name": "kernelSettings",
      "type": "KernelSettings",
      "channels": {
        "mode": {"type": "string", "v": "PathTracer"},
        "maxDepth": {"type": "int", "v": 2},
        "spp": {"type": "int", "v": 0},
        "resolution": {"type": "string", "v": "64x64"}
      }
    }
  ]
}"#;

    /// Writes the cube scene into a fresh folder and returns it.
    pub(crate) fn cube_scene_dir(name: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!(
            "operandi-tetopath-{name}-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .map(|d| d.subsec_nanos())
                .unwrap_or(0)
        ));
        fs::create_dir_all(&dir).expect("create scene folder");
        fs::write(dir.join("cube.obj"), CUBE_OBJ).expect("write cube.obj");
        fs::write(dir.join("cube.mrx"), CUBE_SCENE).expect("write cube.mrx");
        dir
    }

    /// Points tetopath at the installed Metal resources when the build put
    /// them somewhere the library doesn't look by itself.
    pub(crate) fn use_installed_resources() {
        let Some(resources) = option_env!("OPERANDI_TETOPATH_DEV_RESOURCES") else {
            return;
        };
        let resources = Path::new(resources);
        for (name, file) in [
            ("TETOPATH_METALLIB", "tetopath.metallib"),
            ("TETOPATH_SHADER_MANIFEST", "shader_manifest.json"),
        ] {
            if std::env::var_os(name).is_none() {
                let path = resources.join(file);
                if path.exists() {
                    // SAFETY: the test process is single-threaded here.
                    unsafe { std::env::set_var(name, path) };
                }
            }
        }
    }

    /// The M0 exit test: a 64x64 linear frame comes back.
    #[test]
    fn cube_frame_comes_back() {
        use_installed_resources();
        let dir = cube_scene_dir("frame");
        let session = LiveSession::new().expect("open a session");
        session
            .set_scene_json(CUBE_SCENE, Some(&dir))
            .expect("set the scene");
        let config = Config {
            width: 64,
            height: 64,
            spp: 2,
            backend: Backend::Cpu,
            label: "m0 spike".into(),
            ..Config::default()
        };
        let generation = session.start(&config).expect("start");
        assert!(generation > 0);

        let mut frame: Option<Film> = None;
        let mut state = State::Idle;
        let deadline = std::time::Instant::now() + Duration::from_secs(60);
        while std::time::Instant::now() < deadline {
            let Some(message) = session.wait_message(Duration::from_secs(5)) else {
                continue;
            };
            match message {
                Message::Status(status) => {
                    state = status.state;
                    if status.state == State::Failed {
                        panic!("tetopath failed: {}", status.error);
                    }
                    if status.state == State::Done {
                        break;
                    }
                }
                Message::Linear(film) => frame = Some(film),
                Message::Aov(_) => {}
            }
        }
        assert_eq!(state, State::Done, "the generation did not finish");

        let frame = frame.expect("the result callback delivered a frame");
        assert_eq!(frame.width, 64);
        assert_eq!(frame.height, 64);
        assert_eq!(frame.rgb.len(), 64 * 64 * 3);
        assert!(
            frame.rgb.iter().any(|v| *v > 0.0),
            "the frame is black; the cube never rendered"
        );

        // The film can also be pulled on demand.
        let film = session.snapshot_film(generation, 1_000).expect("snapshot");
        assert_eq!(film.rgb.len(), 64 * 64 * 3);

        let _ = fs::remove_dir_all(&dir);
    }

    /// Where the opt-in CLI build lives. `TETOPATH_CLI=1
    /// scripts/build-tetopath.sh` installs it under `development/`; a live
    /// tetopath checkout keeps its own `build/tetopath`. The test can name
    /// another one with `OPERANDI_TETOPATH_CLI`.
    fn tetopath_cli() -> PathBuf {
        if let Some(path) = std::env::var_os("OPERANDI_TETOPATH_CLI") {
            return PathBuf::from(path);
        }
        if let Some(src) = std::env::var_os("OPERANDI_TETOPATH_SRC") {
            let path = PathBuf::from(src).join("build/tetopath");
            if path.is_file() {
                return path;
            }
        }
        Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../../development/tetopath/install/bin/tetopath")
    }

    /// FNV-1a over the film's little-endian machine bytes: the same hash the
    /// CLI's `bench` prints for its linear film, so the two numbers compare
    /// directly.
    fn fnv1a_film(rgb: &[f32]) -> u64 {
        let mut hash = 0xcbf2_9ce4_8422_2325_u64;
        for value in rgb {
            for byte in value.to_ne_bytes() {
                hash ^= u64::from(byte);
                hash = hash.wrapping_mul(0x100_0000_01b3);
            }
        }
        hash
    }

    /// P4 golden parity: the same `.mrx` through the tetopath CLI and through
    /// this library (its CPU backend) must produce the same linear film, byte
    /// for byte. The CLI's `bench` runs `render_core`, the function the
    /// supervisor's CPU backend calls, and prints an FNV-1a hash of the film.
    ///
    /// Run with:
    ///
    /// ```text
    /// TETOPATH_CLI=1 scripts/build-tetopath.sh
    /// cargo test --locked --workspace --features tetopath \
    ///     tetopath_cli_and_library_render_the_same_film -- --ignored
    /// ```
    #[test]
    #[ignore = "needs the opt-in CLI: TETOPATH_CLI=1 scripts/build-tetopath.sh"]
    fn tetopath_cli_and_library_render_the_same_film() {
        use std::process::Command;
        use_installed_resources();

        let fixture = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../../renderer/tetopath/tests/fixtures/mandelbulb.mrx");
        assert!(
            fixture.is_file(),
            "the parity fixture is missing: {}",
            fixture.display()
        );
        let cli = tetopath_cli();
        let (width, height, spp) = (48, 27, 2);

        // The CLI arm: one CPU run at the same extent and sample count, and
        // the film hash the harness prints for its own linear frame.
        let output = Command::new(&cli)
            .arg("bench")
            .arg(&fixture)
            .args([
                "--cpu",
                "--spp",
                &spp.to_string(),
                "--res",
                &format!("{width}x{height}"),
                "--runs",
                "1",
                "--warmup",
                "0",
                "--json",
                "-",
            ])
            .output()
            .unwrap_or_else(|error| {
                panic!(
                    "could not run the tetopath CLI ({}): {error}.\n\
                     Build it with TETOPATH_CLI=1 scripts/build-tetopath.sh",
                    cli.display()
                )
            });
        assert!(
            output.status.success(),
            "tetopath bench failed: {}",
            String::from_utf8_lossy(&output.stderr)
        );
        let row: serde_json::Value =
            serde_json::from_slice(&output.stdout).expect("bench writes one JSON row");
        let cli_hash = row["hash"]
            .as_str()
            .expect("the row carries the film hash")
            .to_string();
        assert_eq!(row["width"].as_i64(), Some(i64::from(width)));
        assert_eq!(row["height"].as_i64(), Some(i64::from(height)));

        // The library arm: the supervisor's CPU backend renders the same JSON.
        let scene = fs::read_to_string(&fixture).expect("read the fixture");
        let session = LiveSession::new().expect("open a session");
        session
            .set_scene_json(&scene, fixture.parent())
            .expect("set the scene");
        let config = Config {
            width,
            height,
            spp,
            backend: Backend::Cpu,
            label: "golden parity".into(),
            ..Config::default()
        };
        session.start(&config).expect("start");

        let mut film: Option<Film> = None;
        let deadline = std::time::Instant::now() + Duration::from_secs(300);
        let mut done = false;
        while std::time::Instant::now() < deadline {
            let Some(message) = session.wait_message(Duration::from_secs(10)) else {
                continue;
            };
            match message {
                Message::Status(status) => {
                    if status.state == State::Failed {
                        panic!("tetopath failed: {}", status.error);
                    }
                    if status.state == State::Done {
                        done = true;
                        break;
                    }
                }
                Message::Linear(frame) => film = Some(frame),
                Message::Aov(_) => {}
            }
        }
        assert!(done, "the generation did not finish");
        let film = film.expect("the result callback delivered a film");
        assert_eq!((film.width, film.height), (width, height));
        assert!(
            film.rgb.iter().any(|value| *value > 0.0),
            "the film is black"
        );

        let library_hash = format!("0x{:016x}", fnv1a_film(&film.rgb));
        assert_eq!(
            library_hash, cli_hash,
            "the CLI and the library disagreed on the same .mrx"
        );
    }

    /// Every AOV keeps tetopath's own channel number and mask bit, so a
    /// requested pass and a returned pass agree without a lookup table.
    #[test]
    fn aov_channels_round_trip() {
        for (index, channel) in AovChannel::ALL.iter().enumerate() {
            assert_eq!(channel.raw(), index as i32 + 1);
            assert_eq!(channel.bit(), 1 << index);
            assert_eq!(AovChannel::from_raw(channel.raw()), Some(*channel));
            assert_eq!(AovChannel::from_raw(0), None, "beauty is not a data pass");
            assert!(
                AovChannel::from_raw(AovChannel::ALL.len() as i32 + 1).is_none(),
                "an unknown channel is refused"
            );
        }
        assert_eq!(AovChannel::Normal.components(), 3);
        assert_eq!(AovChannel::Motion.components(), 2);
        assert_eq!(AovChannel::Depth.components(), 1);
        assert_eq!(AovChannel::Normal.name(), "normal");
        assert_eq!(AovChannel::VolumeDepth.name(), "volumeDepth");
    }

    /// v7: native log lines queue oldest-first, drain exactly once, drop
    /// empty lines, and wrap at the cap instead of growing without bound.
    /// Other tests in this process render for real and may add lines of
    /// their own, so the assertions look for these markers in order rather
    /// than comparing the whole drain.
    #[test]
    fn native_log_lines_drain_oldest_first_and_wrap() {
        let _ = drain_native_log();
        push_native_log_line("log-test-one\n".into());
        push_native_log_line("log-test-two".into());
        push_native_log_line("\n".into());
        let drained = drain_native_log();
        let at = |needle: &str| drained.iter().position(|line| line == needle);
        assert!(
            matches!((at("log-test-one"), at("log-test-two")), (Some(a), Some(b)) if a < b),
            "both markers drained in order, got {drained:?}"
        );
        assert!(!drained.iter().any(|line| line.is_empty()));

        let _ = drain_native_log();
        for i in 0..NATIVE_LOG_CAP + 5 {
            push_native_log_line(format!("log-test-fill-{i}"));
        }
        let drained = drain_native_log();
        assert!(
            drained
                .iter()
                .any(|line| line == &format!("log-test-fill-{}", NATIVE_LOG_CAP + 4)),
            "the newest marker survives the wrap"
        );
        assert!(
            !drained.iter().any(|line| line == "log-test-fill-0"),
            "the oldest marker was wrapped out"
        );
    }

    /// v7 end to end: a render with publish stats enabled puts the native
    /// `publish.stats:` line in the drainable log buffer, through the same
    /// `log_line` path that writes it to stderr.
    #[test]
    fn native_log_lines_arrive_from_a_render() {
        use_installed_resources();
        // SAFETY: same pattern as use_installed_resources; the stats switch
        // only adds stderr lines to other tests running in parallel, and it
        // is left set rather than unset under them.
        unsafe { std::env::set_var("TETOPATH_PUBLISH_STATS", "1") };
        let _ = drain_native_log();
        let dir = cube_scene_dir("log-lines");
        let session = LiveSession::new().expect("open a session");
        session
            .set_scene_json(CUBE_SCENE, Some(&dir))
            .expect("set the scene");
        let config = Config {
            width: 16,
            height: 16,
            spp: 1,
            backend: Backend::Cpu,
            label: "log test".into(),
            ..Config::default()
        };
        session.start(&config).expect("start");
        let deadline = std::time::Instant::now() + Duration::from_secs(60);
        let mut done = false;
        while std::time::Instant::now() < deadline {
            match session.wait_message(Duration::from_secs(5)) {
                Some(Message::Status(status)) if status.state == State::Failed => {
                    panic!("tetopath failed: {}", status.error)
                }
                Some(Message::Status(status)) if status.state == State::Done => {
                    done = true;
                    break;
                }
                _ => {}
            }
        }
        assert!(done, "the generation did not finish");
        let lines = drain_native_log();
        assert!(
            lines.iter().any(|line| line.starts_with("publish.stats:")),
            "the publish stats line reached the log buffer: {lines:?}"
        );
        let _ = fs::remove_dir_all(&dir);
    }

    /// An older library is named instead of loaded: the fields moved in
    /// ABI v4, so a v3 library would read the callbacks at the wrong offsets.
    #[test]
    fn an_older_abi_is_refused_by_version() {
        let error = check_abi_version(3, 4).expect_err("v3 is refused");
        assert!(error.contains("speaks ABI 3"), "{error}");
        assert!(error.contains("speaks 4"), "{error}");
        check_abi_version(4, 4).expect("the matching version is accepted");
    }

    /// Q1: every requested data pass comes back after the film, at the
    /// picture's size and with its channel's stride. Normal, depth, material
    /// and albedo are universal, so the CPU oracle writes all four.
    #[test]
    fn requested_aovs_follow_the_film() {
        use_installed_resources();
        let dir = cube_scene_dir("aovs");
        let session = LiveSession::new().expect("open a session");
        session
            .set_scene_json(CUBE_SCENE, Some(&dir))
            .expect("set the scene");
        let requested = [
            AovChannel::Normal,
            AovChannel::Depth,
            AovChannel::Material,
            AovChannel::Albedo,
        ];
        let mask = requested
            .iter()
            .fold(0, |mask, channel| mask | channel.bit());
        let config = Config {
            width: 32,
            height: 32,
            spp: 2,
            backend: Backend::Cpu,
            aov_mask: mask,
            ..Config::default()
        };
        session.start(&config).expect("start");

        let deadline = std::time::Instant::now() + Duration::from_secs(60);
        let mut film: Option<Film> = None;
        let mut aovs: Vec<Aov> = Vec::new();
        let mut finished = false;
        while std::time::Instant::now() < deadline {
            let Some(message) = session.wait_message(Duration::from_secs(5)) else {
                continue;
            };
            match message {
                Message::Status(status) => {
                    if status.state == State::Failed {
                        panic!("tetopath failed: {}", status.error);
                    }
                    if status.state == State::Done {
                        finished = true;
                        break;
                    }
                }
                Message::Linear(frame) => {
                    if film.is_none() {
                        film = Some(frame);
                    }
                }
                Message::Aov(aov) => aovs.push(aov),
            }
        }
        assert!(finished, "the generation did not finish");
        let film = film.expect("the beauty film arrived");
        assert_eq!((film.width, film.height), (32, 32));

        assert_eq!(aovs.len(), requested.len(), "one callback per pass");
        for channel in requested {
            let aov = aovs
                .iter()
                .find(|aov| aov.channel == channel)
                .unwrap_or_else(|| panic!("no {channel:?} pass arrived"));
            assert_eq!((aov.width, aov.height), (32, 32));
            assert_eq!(aov.components, channel.components());
            assert_eq!(
                aov.data.len(),
                32 * 32 * channel.components(),
                "{channel:?} has the wrong number of floats"
            );
            assert!(
                aov.data.iter().all(|value| value.is_finite()),
                "{channel:?} has a non-finite sample"
            );
        }
        let depth = aovs
            .iter()
            .find(|aov| aov.channel == AovChannel::Depth)
            .expect("depth arrived");
        assert!(
            depth.data.iter().any(|value| *value > 0.0),
            "the cube is in front of the camera, so some depth is positive"
        );
        let normal = aovs
            .iter()
            .find(|aov| aov.channel == AovChannel::Normal)
            .expect("normal arrived");
        assert!(
            normal.data.iter().any(|value| *value != 0.0),
            "the cube writes shading normals"
        );
        let _ = fs::remove_dir_all(&dir);
    }

    /// Q1: dropping a session while a generation runs stops and joins the
    /// worker before the callback state goes away, so no AOV or film callback
    /// can arrive after `ot_destroy`. The test cannot observe the native
    /// thread directly; it pins that teardown is clean under an active
    /// render, which a use-after-free would break.
    #[test]
    fn dropping_a_running_session_delivers_no_later_callbacks() {
        use_installed_resources();
        let dir = cube_scene_dir("aov-drop");
        let session = LiveSession::new().expect("open a session");
        session
            .set_scene_json(CUBE_SCENE, Some(&dir))
            .expect("set the scene");
        let config = Config {
            width: 64,
            height: 64,
            spp: 4096,
            backend: Backend::Metal,
            aov_mask: AovChannel::Normal.bit() | AovChannel::Depth.bit(),
            ..Config::default()
        };
        session.start(&config).expect("start");
        std::thread::sleep(Duration::from_millis(20));
        drop(session);
        // A stale worker would now write into the freed Sender; give it time.
        std::thread::sleep(Duration::from_millis(100));
        let _ = fs::remove_dir_all(&dir);
    }

    /// §5.2 cycle-through check, tetopath half: the picture made by a
    /// `View`-derived Camera item must land where the same View projects
    /// the cube, or the right/up/forward or film-fit mapping is wrong.
    /// (The Cycles half runs where the Cycles library is built.)
    #[test]
    fn camera_framing_matches_the_view() {
        use crate::scene::{CameraSpec, camera_item};
        use glam::DVec3;
        use operandi_render::View;
        use serde_json::Value;

        use_installed_resources();
        let dir = cube_scene_dir("framing");
        // Axis-aligned: up is perpendicular to forward, so a look-at basis
        // derived from position/target/up is exactly this View's basis.
        let view = View::perspective(
            DVec3::new(0.0, 0.0, 4.0),
            DVec3::X,
            DVec3::Y,
            DVec3::NEG_Z,
            (std::f64::consts::PI / 9.0).tan(), // tan(20°)
        );
        let camera = camera_item(&CameraSpec {
            view: &view,
            aspect: 1.0,
            film_width_m: 0.036,
            lens_distortion: 0.0,
            lens: operandi_render::LensShape::default(),
            clipping: false,
        })
        .expect("translate the camera");
        let mut scene: Value = serde_json::from_str(CUBE_SCENE).expect("parse fixture");
        scene["items"][0] = camera;

        let session = LiveSession::new().expect("open a session");
        session
            .set_scene_json(&scene.to_string(), Some(&dir))
            .expect("set the scene");
        let config = Config {
            width: 128,
            height: 128,
            spp: 4,
            backend: Backend::Cpu,
            ..Config::default()
        };
        session.start(&config).expect("start");

        let mut frame: Option<Film> = None;
        let mut finished = false;
        let deadline = std::time::Instant::now() + Duration::from_secs(60);
        while std::time::Instant::now() < deadline {
            match session.wait_message(Duration::from_secs(5)) {
                Some(Message::Linear(film)) => frame = Some(film),
                Some(Message::Status(status)) if status.state == State::Failed => {
                    panic!("tetopath failed: {}", status.error)
                }
                Some(Message::Status(status)) if status.state == State::Done => {
                    finished = true;
                    break;
                }
                _ => {}
            }
        }
        assert!(finished, "the framing render did not finish");
        let frame = frame.expect("the result frame");
        assert_eq!((frame.width, frame.height), (128, 128));

        // Where lit red pixels actually are.
        let (mut min_x, mut min_y) = (i32::MAX, i32::MAX);
        let (mut max_x, mut max_y) = (-1, -1);
        for y in 0..frame.height as usize {
            for x in 0..frame.width as usize {
                let i = (y * frame.width as usize + x) * 3;
                let (r, g, b) = (frame.rgb[i], frame.rgb[i + 1], frame.rgb[i + 2]);
                // The cube's surface is red; the default environment is
                // blue. Red dominance finds the silhouette independent of
                // exposure.
                if r > 0.005 && r > g * 1.5 && r > b * 1.5 {
                    min_x = min_x.min(x as i32);
                    min_y = min_y.min(y as i32);
                    max_x = max_x.max(x as i32);
                    max_y = max_y.max(y as i32);
                }
            }
        }
        assert!(max_x >= 0, "the cube did not render");

        // Where the View says the cube's eight corners should be.
        let (half_width, half_height) = (128.0, 128.0);
        let mut expected = (f64::MAX, f64::MAX, f64::MIN, f64::MIN);
        for x in [-0.5_f64, 0.5] {
            for y in [-0.5_f64, 0.5] {
                for z in [-0.5_f64, 0.5] {
                    let depth = 4.0 - z; // camera at z=4 looking down -Z
                    let px = half_width * (1.0 + x / (depth * view.half_height_tan)) / 2.0;
                    let py = half_height * (1.0 - y / (depth * view.half_height_tan)) / 2.0;
                    expected.0 = expected.0.min(px);
                    expected.1 = expected.1.min(py);
                    expected.2 = expected.2.max(px);
                    expected.3 = expected.3.max(py);
                }
            }
        }
        for (got, want, name) in [
            (min_x as f64, expected.0, "left"),
            (min_y as f64, expected.1, "top"),
            (max_x as f64, expected.2, "right"),
            (max_y as f64, expected.3, "bottom"),
        ] {
            assert!(
                (got - want).abs() <= 5.0,
                "{name} edge: rendered {got}, View projects {want}"
            );
        }

        let _ = fs::remove_dir_all(&dir);
    }

    /// The lens shape's Pixel Aspect widens the horizontal film coverage,
    /// so the same cube gets narrower in a square picture while its height
    /// stays put. This is the framing half of the lens-shape pass: the
    /// packet test only proves the channel is written.
    #[test]
    fn pixel_aspect_widens_the_horizontal_film() {
        use crate::scene::{CameraSpec, camera_item};
        use glam::DVec3;
        use operandi_render::{LensShape, View};
        use serde_json::Value;

        use_installed_resources();
        let dir = cube_scene_dir("pixel-aspect");
        let view = View::perspective(
            DVec3::new(0.0, 0.0, 4.0),
            DVec3::X,
            DVec3::Y,
            DVec3::NEG_Z,
            (std::f64::consts::PI / 9.0).tan(), // tan(20°)
        );
        let silhouette = |pixel_aspect: f64| -> (f64, f64, f64, f64) {
            let camera = camera_item(&CameraSpec {
                view: &view,
                aspect: 1.0,
                film_width_m: 0.036,
                lens_distortion: 0.0,
                lens: LensShape {
                    pixel_aspect,
                    ..LensShape::default()
                },
                clipping: false,
            })
            .expect("translate the camera");
            let mut scene: Value = serde_json::from_str(CUBE_SCENE).expect("parse fixture");
            scene["items"][0] = camera;

            let session = LiveSession::new().expect("open a session");
            session
                .set_scene_json(&scene.to_string(), Some(&dir))
                .expect("set the scene");
            let config = Config {
                width: 128,
                height: 128,
                spp: 4,
                backend: Backend::Cpu,
                ..Config::default()
            };
            session.start(&config).expect("start");
            let mut frame: Option<Film> = None;
            let deadline = std::time::Instant::now() + Duration::from_secs(60);
            let mut finished = false;
            while std::time::Instant::now() < deadline {
                match session.wait_message(Duration::from_secs(5)) {
                    Some(Message::Linear(film)) => frame = Some(film),
                    Some(Message::Status(status)) if status.state == State::Failed => {
                        panic!("tetopath failed: {}", status.error)
                    }
                    Some(Message::Status(status)) if status.state == State::Done => {
                        finished = true;
                        break;
                    }
                    _ => {}
                }
            }
            assert!(finished, "the framing render did not finish");
            let frame = frame.expect("the result frame");
            let (mut min_x, mut min_y) = (f64::MAX, f64::MAX);
            let (mut max_x, mut max_y) = (f64::MIN, f64::MIN);
            for y in 0..frame.height as usize {
                for x in 0..frame.width as usize {
                    let i = (y * frame.width as usize + x) * 3;
                    let (r, g, b) = (frame.rgb[i], frame.rgb[i + 1], frame.rgb[i + 2]);
                    if r > 0.005 && r > g * 1.5 && r > b * 1.5 {
                        min_x = min_x.min(x as f64);
                        min_y = min_y.min(y as f64);
                        max_x = max_x.max(x as f64);
                        max_y = max_y.max(y as f64);
                    }
                }
            }
            assert!(max_x >= min_x, "the cube did not render");
            (min_x, min_y, max_x, max_y)
        };

        let (x0, y0, x1, y1) = silhouette(1.0);
        let (a0, b0, a1, b1) = silhouette(2.0);
        let (wide, square) = (x1 - x0 + 1.0, a1 - a0 + 1.0);
        assert!(
            (wide / square - 2.0).abs() < 0.2,
            "pixel aspect 2 should halve the cube's width: {wide} -> {square}"
        );
        let (tall, short) = (y1 - y0 + 1.0, b1 - b0 + 1.0);
        assert!(
            (tall - short).abs() <= 4.0,
            "the vertical framing should stay put: {tall} -> {short}"
        );

        let _ = fs::remove_dir_all(&dir);
    }

    /// Cancelling and destroying must not crash.
    #[test]
    fn cancel_and_destroy_do_not_crash() {
        use_installed_resources();
        let dir = cube_scene_dir("cancel");
        for _ in 0..20 {
            let session = LiveSession::new().expect("open a session");
            session
                .set_scene_json(CUBE_SCENE, Some(&dir))
                .expect("set the scene");
            let config = Config {
                width: 16,
                height: 16,
                spp: 64,
                backend: Backend::Cpu,
                ..Config::default()
            };
            session.start(&config).expect("start");
            session.cancel().expect("cancel");
            drop(session);
        }
        let _ = fs::remove_dir_all(&dir);
    }

    /// The library and this crate must agree on the ABI.
    #[test]
    fn abi_versions_match() {
        use_installed_resources();
        let session = LiveSession::new().expect("open a session");
        assert_eq!(session.last_error(), "", "a fresh session has no error");
    }
}
