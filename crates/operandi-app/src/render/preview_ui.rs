//! The Preview window (F8; RP-*): a floating OS window with a progressive
//! tetopath render of the scene that starts over whenever something it shows
//! changes. It opens paused; Play (or the Status button) starts it.
//!
//! Each start runs tetopath's live loop with adaptive sampling up to the
//! sample target and denoising at the end (RP-Q3). It runs on its own thread,
//! so the main window never waits. A final render (F9) pauses the Preview and
//! resumes it afterwards, so two renders never run flat out together.
//!
//! tetopath is this fork's only engine (docs/additions/tetopath-replaces-cycles.md);
//! a build without the feature says so instead of switching engines.
use crate::camera::View;
use crate::input::NavigationKind;
use crate::preview::{
    self, Effect, Elapsed, Lut, Options, Quality, Request, Saved, Shading, Status, StatusClick,
    Threads,
};
use crate::unavailable::Gate;
use crate::{Camera, Operandi};
use eframe::egui::{
    self, Color32, Pos2, Rect, RichText, Sense, Stroke, TextureHandle, Ui, Vec2, ViewportCommand,
    pos2, vec2,
};
use glam::DVec3;
use operandi_core::Command;
use operandi_core::render_settings::{
    FILM_SCALES, LightSampling, MAX_ADAPTIVE_SAMPLES, MAX_CLAMP_FIREFLY, MAX_DEPTH,
    MAX_PATH_TERMINATION_POWER, MIN_ADAPTIVE_SAMPLES,
};
use operandi_render::{Image, RenderControl};
#[cfg(test)]
use operandi_render::{RenderMesh, Settings};
use std::collections::VecDeque;
use std::sync::{Arc, mpsc};
use std::time::{Duration, Instant};

/// The stand-in renderer tests swap in.
#[cfg(test)]
pub(crate) type PreviewRenderer =
    fn(&[RenderMesh], &Settings, Option<Vec<f32>>, &RenderControl) -> operandi_core::Result<Image>;

/// Wait this long after the last change before starting over, so a window
/// resize or a drag doesn't start a render every frame.
const SETTLE: Duration = Duration::from_millis(120);
/// How often the scene is compared with the one being rendered.
const SCENE_CHECK: Duration = Duration::from_millis(200);

/// Height of the status bar under the picture.
const STATUS_BAR_H: f32 = 22.;
/// One row of the render toolbar under the picture.
const TOOLBAR_ROW_H: f32 = 27.;
/// Below this width the render controls wrap onto two rows. The tightest
/// case is tetopath with its capabilities badge and the Log button: about
/// 860 points.
const TOOLBAR_ONE_ROW: f32 = 890.;

/// Lines kept per Tetopath Log tab. A render adds a handful of events and
/// (with the stats switches on) a few native lines; the cap only bounds a
/// long session with the log closed.
const LOG_CAP: usize = 500;

/// The Tetopath Log window's two tabs: the structured events the app itself
/// narrates, and the renderer's own native lines.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
enum LogTab {
    #[default]
    Events,
    Native,
}

/// `HH:MM:SS` local wall-clock time, read when a line is logged. A log is
/// read against the machine's clock, not the render's elapsed timer (which
/// reads `00:00:00` for everything in its first second).
fn log_stamp() -> String {
    #[cfg(unix)]
    {
        // SAFETY: `localtime_r` is the thread-safe variant; `tm` storage
        // outlives the call and `secs` is a valid `time_t` for its duration.
        // A null return (no conversion) falls through to UTC below.
        let secs = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .map(|d| d.as_secs())
            .unwrap_or(0) as libc::time_t;
        let mut tm = std::mem::MaybeUninit::<libc::tm>::uninit();
        let filled = unsafe { libc::localtime_r(&secs, tm.as_mut_ptr()) };
        if !filled.is_null() {
            let tm = unsafe { tm.assume_init() };
            return format!(
                "{:02}:{:02}:{:02}",
                tm.tm_hour.clamp(0, 23),
                tm.tm_min.clamp(0, 59),
                tm.tm_sec.clamp(0, 59)
            );
        }
    }
    // Non-unix fallback (Windows): UTC, rather than a platform time crate
    // for a log stamp. Still a real clock time, never a zero placeholder.
    let s = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_secs() % 86_400)
        .unwrap_or(0);
    format!("{:02}:{:02}:{:02}", s / 3600, (s / 60) % 60, s % 60)
}

/// Appends one stamped line to a log tab's queue, dropping the oldest past
/// [`LOG_CAP`].
fn log_push(lines: &mut VecDeque<String>, stamp: &str, text: String) {
    if lines.len() >= LOG_CAP {
        lines.pop_front();
    }
    lines.push_back(format!("{stamp}  {text}"));
}

/// The render toolbar's height for a window `width` points wide.
fn toolbar_height(width: f32) -> f32 {
    if width >= TOOLBAR_ONE_ROW {
        TOOLBAR_ROW_H
    } else {
        2.0 * TOOLBAR_ROW_H
    }
}

/// What the tetopath engine draws today (the capability panel's positive
/// half). Keep this in step with `operandi-tetopath/src/packet.rs`.
const TETOPATH_SUPPORTS: &[&str] = &[
    "Meshes, SDF items (Mandelbulb, Menger Sponge, Julia, Mandelbox, Quaternion), the scene camera, lens shift, clip, depth of field, lens distortion and the lens shape (aperture, optical vignette, pixel aspect, perspective correction, Seidel)",
    "Principled constants: base colour, roughness, specular (as F0), IOR, transmission, emission, opacity, coat and sheen",
    "One image or Checker/Noise texture on Base Color or Roughness; Checker/Noise amounts on Specular Ior Level, remapped to F0",
    "Displacement: one Checker, Noise or image height on Displacement, baked into the mesh at plan time",
    "UV-mapped Bump and Normal images, including clear-coat relief",
    "Sun, point, spot and area lights, in physical units",
    "Object light linking (a light's Item Group as Include/Exclude object names; the preview renders this packet on the CPU)",
    "Denoising: auto, OIDN, bilateral and atrous, plus the opt-in MetalFX temporal filter; the status line names the filter that ran",
    "Environment layers: HDRI, Constant, 2 Color Gradient and 4 Color Gradient, with per-ray visibility",
    "Inline OSL surface and closure programs (Metal backend only)",
    "Progressive linear frames; pause, resume, finish and cancel",
    "Depth, Shading/Geometric Normal and Diffuse Color Render Outputs, saved beside the Preview picture",
    "Kernel rows: ray depths, Maximum Radiance, path termination, adaptive minimum samples, ray-cone filtering (Metal) and a 1×/2×/4× internal film scale",
];

/// What tetopath cannot draw yet, in any scene. The scene-specific reasons
/// are the report above; this is the engine's own limit list.
const TETOPATH_LIMITS: &[&str] = &[
    "Arbitrary shader node graphs; the Principled constant or one texture per channel is used",
    "An image on Specular Ior Level; tetopath's specular is F0, so the constant F0 is used (Checker/Noise amounts are remapped to F0)",
    "Glass and transparency amounts driven by a node, and frosted-glass roughness; a constant see-through layer maps to transmission",
    "Image displacement through a remap, gamma or layered mix; a plain image height bakes at plan time",
    "Render Outputs other than Depth, Shading/Geometric Normal and Diffuse Color; material value outputs (this scene's reasons name them)",
    "Region rendering",
    "Light group render passes and per-group AOVs; a light's group name is kept for tetopath's Light Group items",
    "Portal lights, IES profiles and light gobos",
    "Environment stacks with more than one image, light probes, and blended, inverted or tilted images",
    "Panoramic cameras",
    "OSL pattern programs: a pattern produces outputs, not a shading description",
    "The CPU oracle has no OSL interpreter; OSL programs need the Metal backend",
];

/// The Preview's renderer. This fork is tetopath-only: there is no engine
/// picker and no fallback (docs/additions/tetopath-replaces-cycles.md).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum Engine {
    Tetopath,
    /// Tests only: the stand-in renderer in `tests::fake` keeps the preview
    /// lifecycle tests fast and deterministic. The app never offers or
    /// selects it.
    #[cfg(test)]
    StandIn,
}

/// The Render Device preference's CPU choice (Preferences > Rendering),
/// applied by the settings page every frame.
static PREFER_CPU: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

/// Sets the backend every later tetopath render uses.
pub(crate) fn set_tetopath_cpu(cpu: bool) {
    PREFER_CPU.store(cpu, std::sync::atomic::Ordering::Relaxed);
}

/// The backend the tetopath engine renders on. Metal is the product path;
/// `OPERANDI_TETOPATH_BACKEND=cpu` selects the CPU oracle for QA (and wins
/// over the preference), as does `=metal`; otherwise the Render Device
/// preference decides.
pub(crate) fn tetopath_backend() -> operandi_tetopath::Backend {
    match std::env::var("OPERANDI_TETOPATH_BACKEND").as_deref() {
        Ok("cpu") | Ok("CPU") => operandi_tetopath::Backend::Cpu,
        Ok("metal") | Ok("METAL") => operandi_tetopath::Backend::Metal,
        _ if PREFER_CPU.load(std::sync::atomic::Ordering::Relaxed) => {
            operandi_tetopath::Backend::Cpu
        }
        _ => operandi_tetopath::Backend::Metal,
    }
}

impl Engine {
    /// The engine the Preview opens with: tetopath is the fork's only
    /// renderer.
    fn default_engine() -> Self {
        Self::Tetopath
    }

    /// Whether tetopath renders only through a scene camera. It does (plan
    /// of record §5.1). The test stand-in keeps the old viewport-camera
    /// behaviour so lifecycle tests don't need a scene camera.
    fn needs_scene_camera(self) -> bool {
        match self {
            Engine::Tetopath => true,
            #[cfg(test)]
            Engine::StandIn => false,
        }
    }

    /// Whether this build can render with the engine.
    fn available(self) -> bool {
        match self {
            Engine::Tetopath => operandi_tetopath::LiveSession::available(),
            #[cfg(test)]
            Engine::StandIn => true, // the test stand-in always runs
        }
    }
}

/// What the render thread sends back.
enum Message {
    /// The test stand-in's coarse pass, to show while its full pass renders.
    #[cfg(test)]
    Coarse(Image),
    /// A progressive tetopath frame: full extent, samples accumulating.
    Frame(Image),
    Done(Result<Image, String>),
    /// tetopath's translation report: a one-line summary for the warning
    /// badge and every entry for the capabilities panel.
    Report {
        summary: String,
        entries: Vec<String>,
    },
    /// tetopath's denoise status: the filter that actually ran, or its named
    /// fallback (W7).
    Denoise(String),
    /// tetopath's PC4 fog status: the last depth-fog result, in its own
    /// words (a missing depth guide is named, never silent).
    Fog(String),
    /// tetopath's S1 light-vote summary for the finished generation.
    LightVotes(String),
}

struct Job {
    control: Arc<RenderControl>,
    rx: mpsc::Receiver<Message>,
    /// The full-size pass has begun (a frame or the stand-in's coarse pass
    /// arrived).
    full: bool,
    #[cfg(test)]
    seen: u64,
}

/// The picture shown: linear RGBA, top row first.
struct Picture {
    width: u32,
    height: u32,
    rgba: Vec<f32>,
    /// Coarse pixels are drawn as big squares (nearest filtering); only the
    /// test stand-in produces a coarse picture.
    coarse: bool,
    /// The Render Output AOVs tetopath returned with the final film (Q2);
    /// empty for an in-progress picture.
    passes: Vec<(operandi_render::Pass, Vec<f32>)>,
}

/// Lock: what the picture keeps while locked.
#[derive(Clone, Copy)]
struct Locked {
    view: operandi_render::View,
    width: u32,
    height: u32,
    /// The camera the locked view came from (its lens rides on the request).
    camera: Option<u64>,
    /// The lock turned on Final Render Quality (Ctrl+click), and unlocking
    /// turns it off again.
    final_quality: bool,
}

pub(crate) struct PreviewState {
    pub(crate) open: bool,
    pub(crate) saved: Saved,
    saved_changed: Option<Instant>,
    pub(crate) options: Options,
    pub(crate) effect: Effect,
    /// The renderer: tetopath, this fork's only engine.
    engine: Engine,
    /// The last tetopath translation report's summary, for the warning badge.
    note: Option<String>,
    /// Every entry of the last tetopath report, for the capabilities panel.
    report: Option<Vec<String>>,
    /// tetopath's last denoise line (W7): the filter that ran, or its named
    /// fallback. The status bar shows it; cleared when a render restarts.
    denoise: Option<String>,
    fog: Option<String>,
    light_votes: Option<String>,
    /// The capabilities panel is open.
    capabilities_open: bool,
    /// Structured tetopath events (starts, report entries, denoise/fog
    /// lines, outcomes), oldest first, for the Tetopath Log window. Kept
    /// across renders: it is a history, not a status.
    log_events: VecDeque<String>,
    /// The renderer's own native lines (`shader.load`, `publish.stats`,
    /// warnings), drained from `operandi-tetopath` each poll.
    log_native: VecDeque<String>,
    /// The Tetopath Log window is open, and which tab it shows.
    log_open: bool,
    log_tab: LogTab,
    pub(crate) lut: Lut,
    pub(crate) shading: Shading,
    /// Camera popup: `None` is "(Render Camera)".
    pub(crate) camera: Option<u64>,
    /// The preview camera after navigating in the picture (RP-Q8); `None`
    /// looks through the chosen camera as it is.
    nav: Option<Camera>,
    locked: Option<Locked>,
    job: Option<Job>,
    picture: Option<Picture>,
    texture: Option<TextureHandle>,
    texture_stale: bool,
    /// The last render ran to its sample target.
    finished: bool,
    /// What the job (or the finished picture) is for.
    request: Option<Request>,
    /// A wanted request differing from `request`, and since when.
    pending: Option<(Request, Instant)>,
    /// The picture is out of date but the preview is paused: start over on
    /// Resume rather than carrying on.
    stale: bool,
    elapsed: Elapsed,
    /// Scene change tracking.
    scene_serial: u64,
    applied_serial: u64,
    last_scene: Option<operandi_core::Scene>,
    last_check: Option<Instant>,
    /// Phase C2: when the last playback follow restarted the render, so a
    /// fast UI frame rate cannot start generations faster than
    /// `preview::PLAYBACK_INTERVAL`.
    playback_restart: Option<Instant>,
    /// A final render paused the preview; resume it when that ends.
    pub(crate) held_for_final: bool,
    /// Shift+wheel image zoom (picture pixels to screen pixels), `None` =
    /// fit; and the image pan in points.
    image_zoom: Option<f32>,
    image_pan: Vec2,
    settings_open: bool,
    /// The Kernel palette is open (tetopath's ray budgets and GI clamp).
    kernel_open: bool,
    /// The Post FX palette is open (denoise toggles and the Render
    /// item's post layers beside the Kernel button).
    postfx_open: bool,
    /// The drag gesture that folds the Kernel palette's values into one undo
    /// step (RI-04), like the Render item's own rows.
    kernel_gesture: Option<u64>,
    /// Where the picture went last frame, in points (for tests and picks).
    pub(crate) picture_rect: Rect,
    /// The picture area's size in device pixels last frame.
    area_pixels: [u32; 2],
    pub(crate) error: Option<String>,
    /// The Live Render strip's short-lived confirmation or failure, shown
    /// over the status line for a few seconds (Phase 4).
    pub(crate) strip_note: Option<(String, Instant)>,
    /// Bring the window to the front on the next frame.
    focus: bool,
    /// Start rendering once the window has drawn (OPERANDI_QA_PREVIEW).
    pub(crate) autostart: bool,
    /// The stand-in renderer for the lifecycle tests (test builds only).
    #[cfg(test)]
    renderer: PreviewRenderer,
}

impl Default for PreviewState {
    fn default() -> Self {
        Self {
            open: false,
            saved: Saved::default(),
            saved_changed: None,
            options: Options::default(),
            effect: Effect::Shading,
            engine: Engine::default_engine(),
            note: None,
            report: None,
            denoise: None,
            fog: None,
            light_votes: None,
            capabilities_open: false,
            log_events: VecDeque::new(),
            log_native: VecDeque::new(),
            log_open: false,
            log_tab: LogTab::Events,
            lut: Lut::Srgb,
            shading: Shading::Full,
            camera: None,
            nav: None,
            locked: None,
            job: None,
            picture: None,
            texture: None,
            texture_stale: false,
            finished: false,
            request: None,
            pending: None,
            stale: false,
            elapsed: Elapsed::default(),
            scene_serial: 0,
            applied_serial: 0,
            last_scene: None,
            last_check: None,
            playback_restart: None,
            held_for_final: false,
            image_zoom: None,
            image_pan: Vec2::ZERO,
            settings_open: false,
            kernel_open: false,
            postfx_open: false,
            kernel_gesture: None,
            picture_rect: Rect::NOTHING,
            area_pixels: [640, 400],
            error: None,
            strip_note: None,
            focus: false,
            autostart: false,
            // The test stand-in: cheap and only read by the lifecycle
            // tests' fake path.
            #[cfg(test)]
            renderer: tests::fake,
        }
    }
}

impl PreviewState {
    /// A preview render is running.
    pub(crate) fn busy(&self) -> bool {
        self.job.is_some()
    }
    #[cfg(test)]
    pub(crate) fn set_renderer(&mut self, renderer: PreviewRenderer) {
        self.renderer = renderer;
    }

    /// Paused (never started, held, or held for a final render),
    /// Rendering, or Finished.
    pub(crate) fn status(&self) -> Status {
        match &self.job {
            Some(job) if job.control.pause_requested() => Status::Paused,
            Some(_) => Status::Rendering,
            None if self.finished && !self.stale => Status::Finished,
            None => Status::Paused,
        }
    }

    /// Samples done and the target, for the status bar.
    pub(crate) fn samples(&self) -> (u32, u32) {
        let target = self
            .request
            .as_ref()
            .map_or(self.saved.samples, |r| r.samples);
        match &self.job {
            Some(job) if job.full => {
                let p = job.control.progress();
                (
                    p.samples_done,
                    if p.samples_total > 0 {
                        p.samples_total
                    } else {
                        target
                    },
                )
            }
            Some(_) => (0, target),
            None if self.finished => (target, target),
            None => (0, target),
        }
    }

    pub(crate) fn has_picture(&self) -> bool {
        self.picture.is_some()
    }

    pub(crate) fn locked(&self) -> bool {
        self.locked.is_some()
    }

    pub(crate) fn mark_saved(&mut self) {
        self.saved_changed = Some(Instant::now());
    }

    /// Moves any native renderer lines collected since the last poll into
    /// the log's Native tab. Called at the top of every preview poll, so
    /// lines from a final still render land here too, not only the live
    /// Preview's.
    fn drain_native_log(&mut self) {
        let stamp = log_stamp();
        for line in operandi_tetopath::drain_native_log() {
            log_push(&mut self.log_native, &stamp, line);
        }
    }

    /// Narrates one structured event into the log's Events tab.
    fn event(&mut self, text: String) {
        let stamp = log_stamp();
        log_push(&mut self.log_events, &stamp, text);
    }

    /// The lines of the Tetopath Log tab currently showing.
    fn log_lines(&self) -> &VecDeque<String> {
        match self.log_tab {
            LogTab::Events => &self.log_events,
            LogTab::Native => &self.log_native,
        }
    }

    /// Stop the render thread (it finishes on its own) and forget it.
    fn drop_job(&mut self) {
        if let Some(job) = self.job.take() {
            job.control.cancel();
        }
    }
}

/// The view the Preview looks through before navigation, and the scene
/// camera that supplied it.
struct PreviewBase {
    view: operandi_render::View,
    /// Picture width / height of the camera's render frame.
    aspect: f64,
    /// The camera item; `None` for the viewport-camera fallback.
    camera: Option<u64>,
}

/// An orbit camera placed at `view`, aimed `distance` ahead.
fn orbit_from(view: &operandi_render::View, distance: f64) -> Camera {
    let toward = -view.forward.normalize_or(-DVec3::Z);
    Camera {
        view: View::Perspective,
        target: view.position - toward * distance,
        distance,
        yaw: Camera::yaw_pitch_of(toward).0,
        pitch: Camera::yaw_pitch_of(toward).1,
        roll: 0.,
        lens: 0.5 / view.half_height_tan.max(1e-6),
        through: false,
        synced: None,
        settling: None,
        through_item: None,
        light: None,
        near_depth: f64::INFINITY,
        near_distance: f64::INFINITY,
        own_view: None,
    }
}

/// `view` moved to where `camera` looks from; lens, film and clipping stay.
fn view_through(base: operandi_render::View, camera: &Camera) -> operandi_render::View {
    let (position, right, up, forward) = camera.basis();
    operandi_render::View {
        position,
        right,
        up,
        forward,
        ..base
    }
}

/// One navigation step on the preview camera, as a viewport would take it.
fn navigate(camera: &mut Camera, kind: NavigationKind, delta: Vec2, height: f32, zoom: f64) {
    match kind {
        NavigationKind::Pan => {
            let (_, right, up, _) = camera.basis();
            camera.target += (-right * delta.x as f64 + up * delta.y as f64) * camera.distance
                / (height.max(1.0) as f64 * camera.lens);
        }
        NavigationKind::Zoom => camera.distance = (camera.distance * zoom).clamp(0.03, 1e7),
        NavigationKind::Orbit => camera.orbit_by(delta.x as f64, delta.y as f64),
        NavigationKind::Look => camera.look_around(delta.x as f64, delta.y as f64),
        // The Preview window keeps its three gestures.
        NavigationKind::Roll | NavigationKind::PanVertical | NavigationKind::BoxZoom => {}
    }
}

/// Small drawn glyphs for the Preview's own controls (no icon artwork for
/// these yet; RP-Q10).
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Glyph {
    Pan,
    Orbit,
    Zoom,
    Maximise,
    Cog,
    Triangle,
    Padlock,
}

fn paint_glyph(painter: &egui::Painter, rect: Rect, glyph: Glyph, color: Color32) {
    let c = rect.center();
    let r = rect.width().min(rect.height()) * 0.38;
    let stroke = Stroke::new(1.3_f32, color);
    match glyph {
        Glyph::Pan => {
            for dir in [vec2(1., 0.), vec2(-1., 0.), vec2(0., 1.), vec2(0., -1.)] {
                let tip = c + dir * r;
                painter.line_segment([c, tip], stroke);
                let side = vec2(-dir.y, dir.x) * r * 0.3;
                painter.line_segment([tip, tip - dir * r * 0.35 + side], stroke);
                painter.line_segment([tip, tip - dir * r * 0.35 - side], stroke);
            }
        }
        Glyph::Orbit => {
            let points: Vec<Pos2> = (0..=20)
                .map(|i| {
                    let a = 0.4 + i as f32 / 20. * 5.2;
                    c + vec2(a.cos(), a.sin()) * r
                })
                .collect();
            let tip = *points.last().unwrap_or(&c);
            painter.add(egui::Shape::line(points, stroke));
            painter.line_segment([tip, tip + vec2(r * 0.45, -r * 0.1)], stroke);
            painter.line_segment([tip, tip + vec2(r * 0.05, r * 0.45)], stroke);
        }
        Glyph::Zoom => {
            let lens = c - vec2(r * 0.25, r * 0.25);
            painter.circle_stroke(lens, r * 0.6, stroke);
            painter.line_segment([lens + vec2(r * 0.43, r * 0.43), c + vec2(r, r)], stroke);
        }
        Glyph::Maximise => {
            painter.rect_stroke(
                Rect::from_center_size(c, Vec2::splat(r * 1.7)),
                1.,
                stroke,
                egui::StrokeKind::Middle,
            );
        }
        Glyph::Cog => {
            for i in 0..8 {
                let a = i as f32 * std::f32::consts::FRAC_PI_4;
                let d = vec2(a.cos(), a.sin());
                painter.line_segment([c + d * r * 0.6, c + d * r], Stroke::new(2.0_f32, color));
            }
            painter.circle_stroke(c, r * 0.6, stroke);
        }
        Glyph::Triangle => {
            painter.add(egui::Shape::convex_polygon(
                vec![
                    c + vec2(-r * 0.4, -r * 0.6),
                    c + vec2(r * 0.6, 0.),
                    c + vec2(-r * 0.4, r * 0.6),
                ],
                color,
                Stroke::NONE,
            ));
        }
        Glyph::Padlock => {
            let body = Rect::from_center_size(c + vec2(0., r * 0.3), vec2(r * 1.5, r * 1.1));
            painter.rect_filled(body, 1.5, color);
            let points: Vec<Pos2> = (0..=12)
                .map(|i| {
                    let a = std::f32::consts::PI + i as f32 / 12. * std::f32::consts::PI;
                    c + vec2(0., -r * 0.25) + vec2(a.cos(), a.sin()) * r * 0.5
                })
                .collect();
            painter.add(egui::Shape::line(points, stroke));
        }
    }
}

/// A flat square button showing `glyph`.
fn glyph_button(ui: &mut Ui, glyph: Glyph, selected: bool, tip: &str) -> egui::Response {
    let (rect, response) = ui.allocate_exact_size(Vec2::splat(20.), Sense::click_and_drag());
    let visuals = ui.style().interact_selectable(&response, selected);
    if response.hovered() || selected || response.dragged() {
        ui.painter().rect_filled(rect, 3., visuals.weak_bg_fill);
    }
    paint_glyph(ui.painter(), rect, glyph, visuals.fg_stroke.color);
    response.on_hover_text(tip)
}

impl Operandi {
    /// F8 / Preview button: open the Preview, or bring it to the front.
    /// It never closes it.
    pub(crate) fn open_preview(&mut self) {
        self.preview.focus = self.preview.open;
        // Preferences > Rendering > Preview > Start Paused off: a newly
        // opened Preview starts rendering at once.
        if !self.preview.open && !self.render_preferences.preview_start_paused {
            self.preview.autostart = true;
        }
        self.preview.open = true;
    }

    /// The viewport header's Preview button (Pview): open the Preview
    /// and bring its docked copy to the front. In a layout that docks
    /// the Preview (the Tetopath layout's centre Preview tab, behind
    /// the 3D view) merely opening was invisible from the view: the
    /// button lit, the floating window stayed suppressed while the
    /// panel existed (`preview_window`), and the tab stayed in back.
    /// The layout's own open command still only starts the session
    /// (this is not called there), so that layout opens on its 3D view.
    pub(crate) fn show_preview(&mut self) {
        self.open_preview();
        let preview = crate::panel_registry::PanelKind::Preview;
        let docked = self.registry_dock_pane(preview).is_some()
            || self.upper_frame.contains(preview)
            || self.lower_frame.contains(preview);
        if docked && let Err(e) = self.reveal_registry_panel(preview) {
            self.status = e.to_string();
        }
    }

    /// F9 / Render button: start a final render, or, while one runs, bring
    /// the Render window to the front.
    pub(crate) fn render_key(&mut self) {
        if self.render.busy() {
            self.render.open = true;
            self.render.focus = true;
        } else {
            self.begin_render(self.render.pixels_per_point);
        }
    }

    /// Closing the Preview stops its render and lets go of the picture.
    pub(crate) fn close_preview(&mut self) {
        let p = &mut self.preview;
        p.drop_job();
        p.open = false;
        p.picture = None;
        p.texture = None;
        p.request = None;
        p.note = None;
        p.report = None;
        p.denoise = None;
        p.fog = None;
        p.light_votes = None;
        p.capabilities_open = false;
        p.log_open = false;
        p.pending = None;
        p.finished = false;
        p.stale = false;
        p.nav = None;
        p.locked = None;
        p.held_for_final = false;
        p.image_zoom = None;
        p.image_pan = Vec2::ZERO;
        p.settings_open = false;
        p.kernel_open = false;
        p.postfx_open = false;
        p.last_scene = None;
        p.playback_restart = None;
        p.elapsed.reset();
        self.save_preview_settings();
    }

    pub(crate) fn save_preview_settings(&mut self) {
        self.preview.saved_changed = None;
        if let Err(e) = self
            .preview
            .saved
            .save(&self.environment.paths().preview_window())
        {
            self.status = format!("Preview settings changed; could not save them: {e}");
        }
    }

    /// A final render is starting: hold a running preview until it ends.
    pub(crate) fn hold_preview_for_final(&mut self) {
        let p = &mut self.preview;
        if let Some(job) = &p.job
            && !job.control.pause_requested()
        {
            job.control.pause();
            p.elapsed.stop(Instant::now());
            p.held_for_final = true;
        }
    }

    /// The final render ended: carry on with a preview it held.
    pub(crate) fn release_preview_after_final(&mut self) {
        if !std::mem::take(&mut self.preview.held_for_final) {
            return;
        }
        if self.preview.stale || self.preview.job.is_none() {
            self.restart_preview();
        } else if let Some(job) = &self.preview.job {
            job.control.resume();
            self.preview.elapsed.run(Instant::now());
        }
    }

    /// The camera the Preview looks through: the popup's choice while it is
    /// still a scene camera, else the Render item's camera.
    fn preview_camera_id(&self) -> Option<u64> {
        let scene = &self.editor.scene;
        self.preview
            .camera
            .filter(|id| {
                scene
                    .items
                    .iter()
                    .any(|i| i.id == *id && i.camera.is_some())
            })
            .or_else(|| scene.render_camera())
    }

    /// Whether the scene (or the Preview's camera popup) names a camera the
    /// preview can look through.
    fn preview_has_scene_camera(&self) -> bool {
        self.preview_camera_id().is_some()
    }

    /// The view the preview looks through before navigation, and the
    /// aspect of its render frame.
    fn preview_base_view(&self) -> Option<PreviewBase> {
        let scene = &self.editor.scene;
        let id = self.preview_camera_id();
        let [w, h] = id.map_or(scene.render.frame, |id| {
            crate::camera_light_ui::camera_render_size(scene, id)
        });
        let aspect = f64::from(w) / f64::from(h.max(1));
        if let Some(view) = id.and_then(|id| operandi_render::camera_view(scene, id, aspect)) {
            return Some(PreviewBase {
                view,
                aspect,
                camera: id,
            });
        }
        // No camera: the viewport camera, in the viewport's shape.
        let view = crate::render_ui::render_view(&self.camera).ok()?;
        let r = self.viewport_rect;
        let aspect = if r.height() > 1.0 {
            f64::from(r.width() / r.height())
        } else {
            aspect
        };
        Some(PreviewBase {
            view,
            aspect: aspect.clamp(0.1, 10.0),
            camera: None,
        })
    }

    /// Phase C2: the Preview follows the playhead while the timeline plays.
    /// Automatic Updates must be on and Follow Playhead ticked; it also
    /// turns on the Playback Samples cap for every request.
    fn following_playback(&self) -> bool {
        self.preview.options.automatic_updates
            && self.preview.options.follow_playhead
            && self.editor.anim.playing.is_some()
    }

    /// What the preview should render now, from the window, the options
    /// and the scene.
    pub(crate) fn preview_request(&self) -> Option<Request> {
        let p = &self.preview;
        // Plan of record §5.1: tetopath looks through a scene camera or
        // shows nothing.
        if p.engine.needs_scene_camera() && !self.preview_has_scene_camera() {
            return None;
        }
        let base = self.preview_base_view()?;
        let aspect = base.aspect;
        let (view, width, height) = if let Some(l) = p.locked {
            (l.view, l.width, l.height)
        } else {
            let view = p
                .nav
                .as_ref()
                .map_or(base.view, |nav| view_through(base.view, nav));
            let (w, h) = if p.options.full_resolution {
                let [fw, fh] = self.editor.scene.render.frame;
                if (f64::from(fw) / f64::from(fh) - aspect).abs() < 1e-6 {
                    (fw, fh)
                } else {
                    (fh.max(fw), (f64::from(fh.max(fw)) / aspect) as u32)
                }
            } else {
                let [aw, ah] = p.area_pixels;
                let fit = preview::letterbox(
                    Rect::from_min_size(Pos2::ZERO, vec2(aw as f32, ah as f32)),
                    aspect as f32,
                );
                (fit.width() as u32, fit.height() as u32)
            };
            (view, w.clamp(16, 8192), h.clamp(16, 8192))
        };
        let cores = std::thread::available_parallelism().map_or(1, |n| n.get());
        // Phase C2: a playing timeline gets quick generations. The cap is a
        // ceiling, so a lower Samples setting still wins, and the adaptive
        // minimum can never ask for more than the cap.
        let following = self.following_playback();
        let asked = if following {
            p.saved.playback_samples.min(p.saved.samples)
        } else {
            p.saved.samples
        };
        let samples = self.editor.scene.render.preview_samples(asked.max(1));
        let adaptive_min_samples = if following {
            p.saved.adaptive_min_samples.min(samples)
        } else {
            p.saved.adaptive_min_samples
        };
        Some(Request {
            width,
            height,
            view,
            camera: p.locked.as_ref().map_or(base.camera, |l| l.camera),
            // RI-P01/P02: the Render item's Convergence Target and Max
            // Render Time.
            samples,
            threshold: p.saved.threshold,
            adaptive_min_samples,
            denoise: p.saved.denoise,
            denoise_method: p.saved.denoise_method,
            denoise_settings: p.saved.denoise_settings(),
            time_limit: self.editor.scene.render.preview_seconds() as f32,
            light_paths: p.options.light_paths,
            threads: p.options.threads.count(cores),
            transparent: p.effect == Effect::Alpha,
            render_subdivision: p.options.render_subdivision(),
            only_selected: p.options.only_selected,
            only_visible: p.options.only_visible,
            scene_serial: if p.options.automatic_updates {
                p.scene_serial
            } else {
                p.applied_serial
            },
        })
    }

    /// Start over from coarse with the current request, running.
    pub(crate) fn restart_preview(&mut self) {
        self.preview.drop_job();
        self.preview.pending = None;
        self.preview.note = None;
        self.preview.report = None;
        self.preview.denoise = None;
        self.preview.fog = None;
        self.preview.light_votes = None;
        self.preview.applied_serial = self.preview.scene_serial;
        let engine = self.preview.engine;
        if engine == Engine::Tetopath && !engine.available() {
            self.preview
                .event(format!("failed: {}", operandi_tetopath::NOT_INCLUDED));
            self.preview.error = Some(operandi_tetopath::NOT_INCLUDED.into());
            return;
        }
        let Some(request) = self.preview_request() else {
            let reason = "tetopath live preview needs a scene camera";
            self.preview.event(format!("failed: {reason}"));
            self.preview.error = Some(reason.into());
            return;
        };
        self.preview.request = Some(request.clone());
        self.preview.finished = false;
        self.preview.stale = false;
        self.preview.elapsed.reset();
        self.preview.error = None;
        if self.render.busy() {
            // A final render runs: start once it ends.
            self.preview
                .event("render deferred: a final render is running".into());
            self.preview.stale = true;
            self.preview.held_for_final = true;
            return;
        }
        let scene = preview::filtered_scene(
            &self
                .editor
                .evaluated(operandi_core::evaluate::Purpose::Final),
            &self.preview.options,
        );
        let control = Arc::new(RenderControl::default());
        let (tx, rx) = mpsc::channel();
        #[cfg(test)]
        let renderer = self.preview.renderer;
        let thread_control = Arc::clone(&control);
        let spawned = std::thread::Builder::new()
            .name("tetopath-preview".into())
            .spawn(move || {
                let meshes =
                    match operandi_render::scene_meshes_at(&scene, request.render_subdivision) {
                        Ok(m) => m,
                        Err(e) => {
                            let _ = tx.send(Message::Done(Err(e)));
                            return;
                        }
                    };
                #[cfg(test)]
                if engine == Engine::StandIn {
                    // The stand-in's old two-pass lifecycle, for the preview
                    // lifecycle tests: coarse, then the full pass.
                    match renderer(&meshes, &request.coarse(&scene), None, &thread_control) {
                        Ok(image) => {
                            if tx.send(Message::Coarse(image)).is_err() {
                                return;
                            }
                        }
                        Err(e) => {
                            let _ = tx.send(Message::Done(Err(e)));
                            return;
                        }
                    }
                    let result =
                        renderer(&meshes, &request.settings(&scene), None, &thread_control);
                    let _ = tx.send(Message::Done(result));
                    return;
                }
                // M1: progressive linear frames from the same packet the
                // surface export builds. The Preview owns exposure and
                // display. The scene's Render Outputs ride along so the
                // packet can ask for the AOVs tetopath can produce (Q2).
                let settings = request.tetopath_settings(&scene);
                let backend = tetopath_backend();
                let mut send_note = |report: &operandi_tetopath::packet::Report| {
                    // Always send, even when empty: a new render must clear
                    // the previous scene's warnings.
                    let _ = tx.send(Message::Report {
                        summary: report.summary(),
                        entries: report.unsupported.clone(),
                    });
                };
                let mut send_frame = |film: operandi_tetopath::Film| {
                    match operandi_tetopath::preview::film_to_image(film, &settings, backend) {
                        Ok(image) => {
                            let _ = tx.send(Message::Frame(image));
                        }
                        Err(e) => {
                            let _ = tx.send(Message::Done(Err(e)));
                        }
                    }
                };
                let mut sent_denoise = String::new();
                let mut sent_fog = String::new();
                let mut sent_light_votes = String::new();
                let mut send_status = |status: &operandi_tetopath::Status| {
                    // The live loop reports every new pass too; only the
                    // denoise and fog lines need the UI's channel.
                    if !status.denoise.is_empty() && status.denoise != sent_denoise {
                        sent_denoise = status.denoise.clone();
                        let _ = tx.send(Message::Denoise(status.denoise.clone()));
                    }
                    if !status.fog.is_empty() && status.fog != sent_fog {
                        sent_fog = status.fog.clone();
                        let _ = tx.send(Message::Fog(status.fog.clone()));
                    }
                    // Sent even when it clears (switching back to Uniform),
                    // so the strip never keeps a stale vote line.
                    if status.light_votes != sent_light_votes {
                        sent_light_votes = status.light_votes.clone();
                        let _ = tx.send(Message::LightVotes(status.light_votes.clone()));
                    }
                };
                let result = operandi_tetopath::preview::render_preview_live(
                    &meshes,
                    &settings,
                    &thread_control,
                    backend,
                    &mut send_note,
                    &mut send_frame,
                    &mut send_status,
                );
                let _ = tx.send(Message::Done(result));
            });
        match spawned {
            Ok(_) => {
                self.preview.job = Some(Job {
                    control,
                    rx,
                    full: false,
                    #[cfg(test)]
                    seen: 0,
                });
                self.preview.elapsed.run(Instant::now());
                let started = self
                    .preview
                    .request
                    .as_ref()
                    .map(|r| (r.width, r.height, r.samples));
                if let Some((width, height, samples)) = started {
                    self.preview.event(format!(
                        "render started: {width}x{height} at {samples} samples (tetopath)"
                    ));
                }
            }
            Err(e) => {
                self.preview
                    .event(format!("failed to start the preview thread: {e}"));
                self.preview.error = Some(e.to_string());
            }
        }
    }

    /// The Status button (and Pause Render's tick): pause, resume or
    /// restart.
    pub(crate) fn preview_status_click(&mut self) {
        match self.preview.status().click() {
            StatusClick::Pause => {
                if let Some(job) = &self.preview.job {
                    job.control.pause();
                }
                self.preview.held_for_final = false;
                self.preview.elapsed.stop(Instant::now());
            }
            StatusClick::Resume => {
                let carry_on = !self.preview.stale && self.preview.job.is_some();
                if carry_on && !self.render.busy() {
                    if let Some(job) = &self.preview.job {
                        job.control.resume();
                    }
                    self.preview.elapsed.run(Instant::now());
                } else {
                    self.restart_preview();
                }
            }
            StatusClick::Restart => self.restart_preview(),
        }
    }

    /// Lock: freeze the camera, view and size. Ctrl+click also turns on
    /// Final Render Quality; unlocking puts it back.
    pub(crate) fn preview_lock(&mut self, with_final_quality: bool) {
        if let Some(l) = self.preview.locked.take() {
            if l.final_quality {
                self.preview.options.set_final_quality(false);
            }
            return;
        }
        let turn_on = with_final_quality && !self.preview.options.final_quality;
        if turn_on {
            self.preview.options.set_final_quality(true);
        }
        if let Some(r) = self.preview_request() {
            self.preview.locked = Some(Locked {
                view: r.view,
                width: r.width,
                height: r.height,
                camera: r.camera,
                final_quality: turn_on,
            });
        }
    }

    /// Once a frame while the Preview is open: watch the scene, start over
    /// when what it shows changed, take in new pictures.
    pub(crate) fn poll_preview(&mut self, ctx: &egui::Context) {
        if !self.preview.open {
            return;
        }
        let now = Instant::now();
        if let Some(t) = self.preview.saved_changed
            && now.duration_since(t) > Duration::from_millis(500)
        {
            self.save_preview_settings();
        }
        // Phase C2: while the timeline plays, follow the playhead on its own
        // quick generations. The 200 ms scene check and settle wait would
        // make the picture step at about 5 Hz; the follow path only restarts
        // once the generation on screen has a frame, so a slow scene still
        // shows something. A paused Preview keeps its picture and catches up
        // on Resume through the ordinary path.
        if self.following_playback() && self.preview.status() != Status::Paused {
            self.take_preview_pictures(ctx, now);
            self.follow_playhead(ctx, now);
            return;
        }
        self.preview.playback_restart = None;
        // Scene changes.
        if self
            .preview
            .last_check
            .is_none_or(|t| now.duration_since(t) >= SCENE_CHECK)
        {
            self.preview.last_check = Some(now);
            self.note_preview_scene_change();
        }
        // Start over when the wanted render differs, once it has settled.
        if self.preview.request.is_some()
            && let Some(want) = self.preview_request()
            && Some(&want) != self.preview.request.as_ref()
        {
            let since = match &self.preview.pending {
                Some((p, since)) if *p == want => *since,
                _ => {
                    self.preview.pending = Some((want, now));
                    now
                }
            };
            if self.preview.status() == Status::Paused {
                self.preview.stale = true;
            } else if now.duration_since(since) >= SETTLE {
                self.restart_preview();
            }
            ctx.request_repaint_after(SETTLE);
        }
        self.take_preview_pictures(ctx, now);
    }

    /// Notes the scene the Preview shows. True when it differs from the last
    /// one noted; the playback follower only calls it when it may restart,
    /// so a change it cannot show yet is not lost.
    fn note_preview_scene_change(&mut self) -> bool {
        let changed = self
            .preview
            .last_scene
            .as_ref()
            .is_none_or(|s| preview::renders_differently(s, &self.editor.scene));
        if changed {
            if self.preview.last_scene.is_some() {
                self.preview.scene_serial += 1;
            }
            self.preview.last_scene = Some(self.editor.scene.clone());
        }
        changed
    }

    /// Phase C2: start a quick generation on the newest posed scene. It waits
    /// until the generation on screen has a frame (replacing a blank window
    /// with another blank one helps nobody) and never restarts faster than
    /// `preview::PLAYBACK_INTERVAL`.
    fn follow_playhead(&mut self, ctx: &egui::Context, now: Instant) {
        if self.render.busy() {
            // A final render holds the Preview; release_preview_after_final
            // restarts it at the current pose.
            return;
        }
        if let Some(job) = &self.preview.job
            && !job.full
        {
            return;
        }
        if let Some(since) = self.preview.playback_restart {
            let elapsed = now.saturating_duration_since(since);
            if elapsed < preview::PLAYBACK_INTERVAL {
                ctx.request_repaint_after(preview::PLAYBACK_INTERVAL - elapsed);
                return;
            }
        }
        if !self.note_preview_scene_change() {
            return;
        }
        self.preview.playback_restart = Some(now);
        self.restart_preview();
    }

    fn take_preview_pictures(&mut self, ctx: &egui::Context, now: Instant) {
        self.preview.drain_native_log();
        let p = &mut self.preview;
        let stamp = log_stamp();
        let Some(job) = &mut p.job else {
            return;
        };
        // In-progress pictures of the stand-in's full pass.
        #[cfg(test)]
        if job.full
            && let Some(request) = &p.request
            && let Some((generation, area)) = job.control.preview_since(job.seen)
        {
            job.seen = generation;
            if area.len() == request.width as usize * request.height as usize * 4 {
                p.picture = Some(Picture {
                    width: request.width,
                    height: request.height,
                    rgba: area,
                    coarse: false,
                    passes: Vec::new(),
                });
                p.texture_stale = true;
            }
        }
        let progress = job.control.progress();
        if job.control.pause_requested() || progress.paused {
            p.elapsed.stop(now);
        }
        loop {
            let Some(job) = &mut p.job else {
                return;
            };
            match job.rx.try_recv() {
                Ok(Message::Report { summary, entries }) => {
                    // Entries verbatim, with no summary line before them:
                    // the report mixes what tetopath left out with what it
                    // approximated or clamped ("is drawn as …; approximated"
                    // is not "unsupported"), and the summary is only the
                    // first entry again, so logging both says one thing
                    // twice.
                    for entry in &entries {
                        log_push(&mut p.log_events, &stamp, entry.clone());
                    }
                    if entries.len() >= operandi_tetopath::packet::REPORT_CAP {
                        log_push(
                            &mut p.log_events,
                            &stamp,
                            format!(
                                "Only the first {} reasons are listed",
                                operandi_tetopath::packet::REPORT_CAP
                            ),
                        );
                    }
                    p.note = (!summary.is_empty()).then_some(summary);
                    p.report = Some(entries);
                }
                Ok(Message::Denoise(text)) => {
                    log_push(&mut p.log_events, &stamp, format!("denoise: {text}"));
                    p.denoise = Some(text);
                }
                Ok(Message::Fog(text)) => {
                    log_push(&mut p.log_events, &stamp, format!("fog: {text}"));
                    p.fog = Some(text);
                }
                Ok(Message::LightVotes(text)) => {
                    if !text.is_empty() {
                        log_push(&mut p.log_events, &stamp, format!("light votes: {text}"));
                    }
                    p.light_votes = Some(text);
                }
                #[cfg(test)]
                Ok(Message::Coarse(image)) => {
                    job.full = true;
                    job.seen = job.control.progress().preview_generation;
                    p.picture = Some(Picture {
                        width: image.width,
                        height: image.height,
                        rgba: image.rgba,
                        coarse: true,
                        passes: image.passes,
                    });
                    p.texture_stale = true;
                }
                Ok(Message::Frame(image)) => {
                    // tetopath's frames are already at the full extent and in
                    // linear RGBA, so they are not a coarse pass.
                    job.full = true;
                    #[cfg(test)]
                    {
                        job.seen = 0;
                    }
                    p.picture = Some(Picture {
                        width: image.width,
                        height: image.height,
                        rgba: image.rgba,
                        coarse: false,
                        passes: image.passes,
                    });
                    p.texture_stale = true;
                }
                Ok(Message::Done(Ok(image))) => {
                    log_push(&mut p.log_events, &stamp, "finished".into());
                    p.picture = Some(Picture {
                        width: image.width,
                        height: image.height,
                        rgba: image.rgba,
                        coarse: false,
                        passes: image.passes,
                    });
                    p.texture_stale = true;
                    p.finished = true;
                    p.job = None;
                    p.elapsed.stop(now);
                    return;
                }
                Ok(Message::Done(Err(e))) => {
                    if !job.control.cancelled() {
                        log_push(&mut p.log_events, &stamp, format!("failed: {e}"));
                        p.error = Some(e);
                    }
                    p.job = None;
                    p.elapsed.stop(now);
                    return;
                }
                Err(mpsc::TryRecvError::Empty) => {
                    ctx.request_repaint_after(Duration::from_millis(100));
                    return;
                }
                Err(mpsc::TryRecvError::Disconnected) => {
                    log_push(
                        &mut p.log_events,
                        &stamp,
                        "the preview render stopped".into(),
                    );
                    p.error = Some("The preview render stopped".into());
                    p.job = None;
                    p.elapsed.stop(now);
                    return;
                }
            }
        }
    }

    /// The Preview window: its own OS window (see native::install).
    pub(crate) fn preview_window(&mut self, ctx: &egui::Context) {
        if !self.preview.open {
            return;
        }
        // Shown in a viewport zone instead (window_pie.rs): never both.
        // Mere existence is not enough: an inactive Preview tab (the
        // Tetopath layout's centre tab, behind the 3D view) suppressed
        // this window while nothing drew the panel, so Pview lit and
        // nothing appeared. Only a Preview actually showing counts.
        let preview = crate::panel_registry::PanelKind::Preview;
        if self.dock_tab_visible(preview)
            || self.upper_frame.front() == Some(preview)
            || self.lower_frame.front() == Some(preview)
        {
            return;
        }
        let saved = self.preview.saved;
        // Opening size and place only, so a resize isn't fought (floating.rs).
        let (size, position) =
            crate::floating::opening_place(ctx, preview_id(), saved.size, saved.position);
        let mut builder = egui::ViewportBuilder::default()
            .with_title("Preview")
            .with_inner_size(size)
            .with_min_inner_size([320., 240.])
            // UIC-189: above the main window, not above other apps.
            .with_window_level(self.floating_window_level());
        if let Some(p) = position {
            builder = builder.with_position(p);
        }
        ctx.show_viewport_immediate(preview_id(), builder, |ctx, _class| {
            // A field's Tab moves to the next field (UIC-51), never a shortcut.
            crate::numeric_tab::take_tab_in_window(ctx);
            if std::mem::take(&mut self.preview.focus) {
                ctx.send_viewport_cmd(ViewportCommand::Focus);
            }
            egui::CentralPanel::default()
                .frame(egui::Frame::new().fill(Color32::BLACK))
                .show(ctx, |ui| self.preview_ui(ui));
            if self.preview.settings_open {
                self.preview_settings_window(ctx);
            }
            if self.preview.capabilities_open {
                self.preview_capabilities_window(ctx);
            }
            if self.preview.log_open {
                self.preview_tetopath_log_window(ctx);
            }
            // The Kernel palette is tetopath's.
            if self.preview.kernel_open {
                self.preview_kernel_window(ctx);
            }
            if self.preview.postfx_open {
                self.preview_postfx_window(ctx);
            }
            let (inner, outer) = ctx.input(|i| (i.viewport().inner_rect, i.viewport().outer_rect));
            if let Some(r) = inner {
                let size = [r.width(), r.height()];
                if size != self.preview.saved.size && size.iter().all(|v| *v >= 100.) {
                    self.preview.saved.size = size;
                    self.preview.mark_saved();
                }
            }
            if let Some(r) = outer {
                let at = Some([r.left(), r.top()]);
                if at != self.preview.saved.position {
                    self.preview.saved.position = at;
                    self.preview.mark_saved();
                }
            }
            // App shortcuts work while the Preview has the focus.
            if ctx.input(|i| i.viewport().focused == Some(true)) {
                self.keyboard(ctx);
            }
            if ctx.input(|i| i.viewport().close_requested()) {
                self.close_preview();
            } else if std::mem::take(&mut self.preview.autostart) {
                self.preview_status_click();
            }
        });
    }

    /// The Preview docked in a viewport zone (`PanelKind::Preview`,
    /// window_pie.rs): the same render, header and settings as its own
    /// window, drawn in the zone; its window stays shut meanwhile. Showing
    /// it starts the Preview as opening its window does.
    pub(crate) fn preview_panel(&mut self, ui: &mut Ui) {
        if !self.preview.open {
            self.open_preview();
        }
        self.preview.focus = false;
        let rect = ui.max_rect();
        ui.painter().rect_filled(rect, 0., Color32::BLACK);
        let mut child = ui.new_child(
            egui::UiBuilder::new()
                .max_rect(rect)
                .id_salt("preview-zone"),
        );
        self.preview_ui(&mut child);
        let ctx = ui.ctx().clone();
        if self.preview.settings_open {
            self.preview_settings_window(&ctx);
        }
        // The Kernel and Post FX palettes are floating windows over the
        // docked Preview too (their buttons live in its toolbar).
        if self.preview.kernel_open {
            self.preview_kernel_window(&ctx);
        }
        if self.preview.postfx_open {
            self.preview_postfx_window(&ctx);
        }
        if self.preview.log_open {
            self.preview_tetopath_log_window(&ctx);
        }
        if std::mem::take(&mut self.preview.autostart) {
            self.preview_status_click();
        }
    }

    fn preview_ui(&mut self, ui: &mut Ui) {
        ui.visuals_mut().override_text_color = Some(Color32::from_gray(210));
        let full = ui.max_rect();
        let mut area = full;
        if self.preview.saved.show_header {
            let header = egui::Frame::new()
                .fill(Color32::from_gray(28))
                .inner_margin(egui::Margin::symmetric(6, 3))
                .show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    self.preview_header(ui);
                });
            area.min.y = header.response.rect.bottom();
        }
        if self.preview.saved.show_status_bar {
            area.max.y -= STATUS_BAR_H;
            self.preview_status_bar(
                ui,
                Rect::from_min_max(pos2(full.left(), area.bottom()), full.max),
            );
        }
        // The render controls sit in a bar under the picture (UIC-11 puts
        // the layout bar at the top; these are view controls, so they live
        // by the status bar and leave the header for the render itself).
        let bar_h = toolbar_height(full.width());
        let bar = Rect::from_min_max(
            pos2(full.left(), (area.max.y - bar_h).max(area.min.y)),
            pos2(full.right(), area.max.y),
        );
        area.max.y = bar.top();
        self.preview_picture(ui, area);
        self.preview_corner(ui, area);
        // After the picture, so a wrapped row paints over it, never under.
        self.preview_toolbar(ui, bar);
    }

    /// The header: what the render is doing, and its options.
    fn preview_header(&mut self, ui: &mut Ui) {
        let status = self.preview.status();
        ui.horizontal(|ui| {
            // Activity dot.
            let (dot, _) = ui.allocate_exact_size(vec2(10., 18.), Sense::hover());
            let lit = status == Status::Rendering;
            ui.painter().circle_filled(
                dot.center(),
                4.,
                if lit {
                    crate::theme::orange()
                } else {
                    Color32::from_gray(70)
                },
            );
            ui.menu_button("Options", |ui| self.preview_options_menu(ui));
            let effect = self.preview.effect;
            egui::ComboBox::from_id_salt("preview-effect")
                .selected_text(format!("Effect: {}", effect.label()))
                .truncate()
                .width(130.)
                .show_ui(ui, |ui| {
                    for e in Effect::ALL {
                        if ui.selectable_label(effect == e, e.label()).clicked() {
                            self.preview.effect = e;
                            self.preview.texture_stale = true;
                        }
                    }
                });
            let label = status.label();
            if ui
                .add(egui::Button::new(label).min_size(vec2(110., 0.)))
                .on_hover_text(match status {
                    Status::Rendering => "Pause the preview",
                    Status::Paused => "Carry on rendering",
                    Status::Finished => "Render again from the start",
                })
                .clicked()
            {
                self.preview_status_click();
            }
            let locked = self.preview.locked();
            let lock = glyph_button(
                ui,
                Glyph::Padlock,
                locked,
                "Lock the camera, view and size · Ctrl+click: also Final Render Quality",
            );
            if lock.clicked() {
                let ctrl = ui.input(|i| i.modifiers.ctrl || i.modifiers.command);
                self.preview_lock(ctrl);
            }
        });
    }

    /// The render toolbar under the picture: engine, camera, shading, the
    /// display chain and the tetopath kernel.
    fn preview_toolbar(&mut self, ui: &mut Ui, rect: Rect) {
        // Fill the whole reserved strip, so a shorter wrapped row leaves no
        // black band between itself and the status bar.
        ui.painter().rect_filled(rect, 0.0, Color32::from_gray(28));
        let mut child = ui.new_child(
            egui::UiBuilder::new()
                .max_rect(rect)
                .layout(egui::Layout::top_down(egui::Align::Min)),
        );
        egui::Frame::new()
            .fill(Color32::from_gray(28))
            .inner_margin(egui::Margin::symmetric(6, 3))
            .show(&mut child, |ui| {
                ui.set_width(ui.available_width());
                ui.horizontal_wrapped(|ui| {
                    self.engine_control(ui);
                    self.camera_control(ui);
                    self.shading_control(ui);
                    self.lut_control(ui);
                    self.exposure_control(ui);
                    self.kernel_control(ui);
                    self.postfx_control(ui);
                });
            });
    }

    /// The Render popover's button (viewport header): open it for `view`,
    /// retarget it, or close it.
    pub(crate) fn toggle_render_popover(&mut self, view: u32) {
        // UIC-181: one unpinned popover at a time.
        if self.snapping_options.is_some() && !self.snapping_pinned {
            self.close_snapping_options();
        }
        if self.mesh_constraint_popover.is_some() && !self.mesh_constraint_pinned {
            self.close_mesh_constraint_popover();
        }
        if self.corner.properties.view.is_some() {
            self.close_view_properties();
        }
        match self.corner.render_popover {
            Some(open) if open == view => {
                self.corner.render_popover = None;
                self.corner.popover_rect = None;
            }
            _ => self.corner.render_popover = Some(view),
        }
    }

    /// Draw the Render popover for `view` while it is open. It stays open
    /// until its button, Escape or a click outside: the Preview is a
    /// separate window you watch while you tweak, and a roll-off popover
    /// would close as soon as the pointer left it (maintainer's call,
    /// 2026-12-03). Show Viewport Controls off closes it with the header.
    pub(crate) fn render_popover(&mut self, ui: &Ui, view: u32) {
        if self.corner.render_popover != Some(view) {
            return;
        }
        if !self.display.settings.drawing.controls {
            self.corner.render_popover = None;
            return;
        }
        self.corner.render_rows.clear();
        let Some(anchor) = self
            .corner
            .rects
            .get(&(view, crate::viewport_buttons::Corner::Render))
            .copied()
        else {
            return;
        };
        let ctx = ui.ctx().clone();
        let screen = ctx.content_rect();
        // Room under the button; taller content scrolls.
        let room = (screen.bottom() - anchor.bottom() - 60.).max(200.);
        let area = egui::Area::new(egui::Id::new("render-popover"))
            .order(egui::Order::Foreground)
            .constrain_to(screen)
            .pivot(egui::Align2::RIGHT_TOP)
            .fixed_pos(anchor.right_bottom() + vec2(0., 4.));
        let shown = area.show(&ctx, |ui| {
            egui::Frame::popup(&ctx.style())
                .fill(crate::theme::popup_fill())
                .show(ui, |ui| {
                    ui.set_width(330.);
                    egui::ScrollArea::vertical()
                        .max_height(room)
                        .show(ui, |ui| self.render_popover_ui(ui));
                })
                .inner
        });
        let rect = shown.response.rect;
        self.corner.popover_rect = Some(rect);
        // A field's own popup (a combo, the colour picker) is not "outside".
        if egui::Popup::is_any_open(&ctx) || crate::colour_picker::is_open() {
            return;
        }
        if ctx.input_mut(|i| i.consume_key(egui::Modifiers::NONE, egui::Key::Escape)) {
            self.corner.render_popover = None;
            self.corner.popover_rect = None;
            return;
        }
        let near = |p: Pos2| rect.expand(8.).contains(p) || anchor.expand(4.).contains(p);
        let clicked_outside = ctx
            .input(|i| i.pointer.any_click() && i.pointer.interact_pos().is_some_and(|q| !near(q)));
        if clicked_outside {
            self.corner.render_popover = None;
            self.corner.popover_rect = None;
        }
    }

    /// The Render popover: engine, playback, quality, exposure/LUT and the
    /// tetopath kernel, all writing the same values as the Preview window.
    fn render_popover_ui(&mut self, ui: &mut Ui) {
        ui.horizontal(|ui| {
            ui.label(RichText::new("Render").strong());
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                let label = if self.preview.open {
                    "Show Preview"
                } else {
                    "Open Preview"
                };
                let response = ui
                    .button(label)
                    .on_hover_text(format!("The Preview window{}", self.shortcut("Preview")));
                self.corner
                    .render_rows
                    .insert("preview".into(), response.rect);
                if response.clicked() {
                    self.open_preview();
                }
            });
        });
        if !self.preview.open {
            ui.label(RichText::new("The Preview is closed; open it to render.").weak());
        } else if let Some(error) = &self.preview.error {
            ui.label(RichText::new(error).color(crate::theme::orange()));
        }
        ui.add_space(2.);
        ui.horizontal(|ui| self.engine_control(ui));
        ui.add_space(2.);
        if self.preview.open {
            ui.horizontal(|ui| {
                let (label, tip) = match self.preview.status() {
                    Status::Rendering => ("Pause", "Pause the preview"),
                    Status::Paused => ("Resume", "Carry on rendering"),
                    Status::Finished => ("Render again", "Render again from the start"),
                };
                let play = ui.button(label).on_hover_text(tip);
                self.corner.render_rows.insert("play".into(), play.rect);
                if play.clicked() {
                    self.preview_status_click();
                }
                if ui
                    .button("Reset")
                    .on_hover_text("Start over from the coarse pass")
                    .clicked()
                {
                    self.restart_preview();
                }
            });
        }
        ui.separator();
        self.render_quality_rows(ui);
        ui.separator();
        ui.horizontal(|ui| {
            self.exposure_control(ui);
            self.lut_control(ui);
        });
        ui.separator();
        ui.label(
            RichText::new("tetopath Kernel")
                .strong()
                .color(crate::theme::orange()),
        );
        ui.label(RichText::new("The Render item's ray and clamp values").small());
        self.kernel_rows(ui);
    }

    /// Samples and Full Resolution: applied live (a restart) while the
    /// Preview is open, like the Preview's own settings.
    fn render_quality_rows(&mut self, ui: &mut Ui) {
        let mut samples = self.preview.saved.samples;
        ui.horizontal(|ui| {
            ui.label("Samples");
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                let r = ui.add(
                    crate::numeric_tab::DragValue::new(&mut samples)
                        .range(1..=65_536)
                        .speed(1.0),
                );
                if r.changed() {
                    self.preview.saved.samples = samples;
                    self.preview.mark_saved();
                    // Apply when the drag ends, or at once for typing: a
                    // drag must not restart the render at every step.
                    let settled = r.drag_stopped() || !ui.input(|i| i.pointer.any_down());
                    if settled && self.preview.open {
                        self.restart_preview();
                    }
                }
                self.corner.render_rows.insert("samples".into(), r.rect);
                r.on_hover_text("Samples per pixel the Preview refines to");
            });
        });
        let mut full = self.preview.options.full_resolution;
        let checkbox = ui
            .checkbox(&mut full, "Full Resolution")
            .on_hover_text("Render at the scene's render frame size, scaled to fit");
        self.corner
            .render_rows
            .insert("full_resolution".into(), checkbox.rect);
        if checkbox.changed() {
            self.preview.options.full_resolution = full;
            self.preview.image_zoom = None;
            self.preview.image_pan = Vec2::ZERO;
            if self.preview.open {
                self.restart_preview();
            }
        }
    }

    /// The renderer row: this fork's only engine and its capability badge.
    fn engine_control(&mut self, ui: &mut Ui) {
        ui.label("Engine: tetopath");
        // tetopath reports its own translation gaps; the badge counts them.
        let caveats = self.preview.report.clone().unwrap_or_default();
        let count = caveats.len();
        let text = if count > 0 {
            format!("⚠ {count}")
        } else {
            "Capabilities".to_string()
        };
        let hover = self
            .preview
            .note
            .clone()
            .unwrap_or_else(|| "Engine capabilities and unsupported features".to_string());
        if ui.button(text).on_hover_text(hover).clicked() {
            // The capabilities window lives in the Preview window.
            self.open_preview();
            self.preview.capabilities_open = true;
        }
        if ui
            .button("Log")
            .on_hover_text("Tetopath log: render events and the renderer's native output")
            .clicked()
        {
            // The log window lives in the Preview window, like capabilities.
            self.open_preview();
            self.preview.log_open = !self.preview.log_open;
        }
    }

    fn camera_control(&mut self, ui: &mut Ui) {
        let cameras: Vec<(u64, String)> = self
            .editor
            .scene
            .items
            .iter()
            .filter(|i| i.camera.is_some())
            .map(|i| (i.id, i.name.clone()))
            .collect();
        let chosen = self.preview.camera;
        let name = chosen
            .and_then(|id| cameras.iter().find(|(c, _)| *c == id))
            .map_or("(Render Camera)".to_string(), |(_, n)| n.clone());
        egui::ComboBox::from_id_salt("preview-camera")
            .selected_text(name)
            .truncate()
            .width(140.)
            .show_ui(ui, |ui| {
                if ui
                    .selectable_label(chosen.is_none(), "(Render Camera)")
                    .clicked()
                {
                    self.preview.camera = None;
                    self.preview.nav = None;
                }
                for (id, name) in &cameras {
                    if ui.selectable_label(chosen == Some(*id), name).clicked() {
                        self.preview.camera = Some(*id);
                        self.preview.nav = None;
                    }
                }
            });
    }

    fn shading_control(&mut self, ui: &mut Ui) {
        let shading = self.preview.shading;
        egui::ComboBox::from_id_salt("preview-shading")
            .selected_text(match shading {
                Shading::Full => "Shading: Full",
                Shading::Fast => "Shading: Fast",
            })
            .width(110.)
            .show_ui(ui, |ui| {
                ui.selectable_value(&mut self.preview.shading, Shading::Full, "Full");
                ui.selectable_value(&mut self.preview.shading, Shading::Fast, "Fast")
                    .on_hover_text("Renders like Full for now");
            });
    }

    fn lut_control(&mut self, ui: &mut Ui) {
        let lut = self.preview.lut;
        egui::ComboBox::from_id_salt("preview-lut")
            .selected_text(format!("LUT: {}", lut.label()))
            .width(88.)
            .show_ui(ui, |ui| {
                for l in [Lut::Srgb, Lut::Aces, Lut::Linear] {
                    if ui.selectable_label(lut == l, l.label()).clicked() {
                        self.preview.lut = l;
                        self.preview.texture_stale = true;
                    }
                }
            });
    }

    pub(crate) fn exposure_control(&mut self, ui: &mut Ui) {
        // Physical exposure: stops on the linear film, before the LUT.
        // The same control serves both engines; changing it only re-displays
        // the frame, it does not restart the render.
        let mut ev = self.preview.saved.exposure_ev;
        let response = ui.add(
            crate::numeric_tab::DragValue::new(&mut ev)
                .speed(0.01)
                .range(-20.0..=20.0)
                .prefix("Exposure ")
                .suffix(" EV")
                .max_decimals(2),
        );
        if response.changed() {
            self.preview.saved.exposure_ev = ev;
            self.preview.saved_changed = Some(Instant::now());
            self.preview.texture_stale = true;
        }
        response.on_hover_text(
            "Display exposure in stops (EV): +1 doubles the light. Applies without re-rendering",
        );
    }

    /// tetopath's kernel rows the scene already stores. There is one Render
    /// item, not a second copy of these values (RI-04). The button toggles a
    /// floating palette like Preview Settings and Engine Capabilities, not a
    /// popup.
    fn kernel_control(&mut self, ui: &mut Ui) {
        let open = ui
            .selectable_label(self.preview.kernel_open, "Kernel")
            .on_hover_text("tetopath's kernel knobs, saved with the Render item");
        if open.clicked() {
            self.preview.kernel_open = !self.preview.kernel_open;
        }
    }

    /// The Kernel palette: tetopath's ray budgets and GI clamp, on a floating
    /// palette like the Preview Settings and Engine Capabilities windows.
    fn preview_kernel_window(&mut self, ctx: &egui::Context) {
        let (still_open, _) = self.palette_window(
            ctx,
            "preview-kernel",
            "tetopath Kernel",
            [320., 340.],
            None,
            |app, ui| {
                ui.set_width(290.);
                ui.label(
                    RichText::new("tetopath Kernel")
                        .strong()
                        .color(crate::theme::orange()),
                );
                ui.label(RichText::new("These are the Render item's kernel values").small());
                ui.separator();
                app.kernel_rows(ui);
            },
        );
        if !still_open {
            self.preview.kernel_open = false;
        }
    }

    /// Post FX button beside Kernel: toggles the Post FX palette
    /// (denoise toggles and the Render item's post layers).
    fn postfx_control(&mut self, ui: &mut Ui) {
        let open = ui
            .selectable_label(self.preview.postfx_open, "Post FX")
            .on_hover_text("Denoise and post effects for the Preview");
        if open.clicked() {
            self.preview.postfx_open = !self.preview.postfx_open;
        }
    }

    /// The Preview's denoise toggles (PFX-2): the master switch, the
    /// one-hot method (Auto / OIDN / À-trous / MetalFX) and the knobs
    /// tetopath's Denoise layer accepts. Checking an explicit method turns
    /// the master on and switches to it; checking the active method again
    /// returns to Auto. Shared by Preview Settings and the Post FX palette,
    /// so both menus toggle the same saved values the same way.
    fn denoise_rows(ui: &mut Ui, s: &mut crate::preview::Saved) {
        use operandi_core::post_effects::{
            DenoiseDevice, DenoiseGuides, DenoiseMethod, DenoiseQuality,
        };
        let d = crate::preview::Saved::default();
        crate::form::rows::check_d(
            ui,
            "Denoise",
            &mut s.denoise,
            d.denoise,
            "Clean up the picture's noise once it settles",
        );
        for method in DenoiseMethod::ALL {
            let active = s.denoise_method == method;
            let tip = match method {
                DenoiseMethod::Auto => {
                    "Let the engine choose (OIDN when built in, the bilateral \
                     filter otherwise). Checking an explicit method switches \
                     to it and turns Denoise on; checking the active method \
                     again returns to Auto"
                }
                DenoiseMethod::Oidn => {
                    "OpenImageDenoise explicitly (falls back to the bilateral \
                     filter with a named status when unavailable). Checking \
                     this turns Denoise on; checking it again returns to Auto"
                }
                DenoiseMethod::Atrous => {
                    "tetopath's clean-room guided à-trous CPU filter. Checking \
                     this turns Denoise on; checking it again returns to Auto"
                }
                DenoiseMethod::MetalFx => {
                    "MetalFX temporal denoise instead of the engine's own \
                     filter (opt-in; macOS 26 and an M3 or newer; falls back \
                     with a named status when unavailable). Checking this turns \
                     Denoise on; checking it again returns to Auto"
                }
            };
            let mut on = active;
            let r = crate::form::rows::check_d(ui, method.label(), &mut on, false, tip);
            if r.changed() {
                if on {
                    s.denoise_method = method;
                    s.denoise = true;
                } else if s.denoise_method == method {
                    s.denoise_method = DenoiseMethod::Auto;
                }
            }
        }
        // Strength is the OIDN/à-trous blend weight; MetalFX has no blend.
        let strength_gate = if !s.denoise {
            Some("Denoise is off")
        } else if s.denoise_method == DenoiseMethod::MetalFx {
            Some("MetalFX denoises temporally with its own strength")
        } else {
            None
        };
        ui.gated_ui(strength_gate, |ui| {
            crate::form::rows::number_d(
                ui,
                "Denoise Strength",
                &mut s.denoise_strength,
                d.denoise_strength,
                crate::form::Unit::Scalar,
                0.0..=1.0,
                "Blend weight of the clean picture: 0 keeps the raw film, 1 \
                 the full denoised output",
            );
        });
        // Quality and device select the OIDN filter (Auto may pick OIDN).
        let oidn_gate = if !s.denoise {
            Some("Denoise is off")
        } else if !matches!(s.denoise_method, DenoiseMethod::Auto | DenoiseMethod::Oidn) {
            Some("Only OIDN uses quality and device (À-trous is fixed)")
        } else {
            None
        };
        ui.gated_ui(oidn_gate, |ui| {
            let quality: Vec<(DenoiseQuality, &str)> = DenoiseQuality::ALL
                .iter()
                .map(|q| (*q, q.label()))
                .collect();
            crate::form::rows::choice_d(
                ui,
                "Denoise Quality",
                &mut s.denoise_quality,
                &d.denoise_quality,
                &quality,
                "OIDN filter quality (fast, balanced or high)",
            );
            let device: Vec<(DenoiseDevice, &str)> =
                DenoiseDevice::ALL.iter().map(|v| (*v, v.label())).collect();
            crate::form::rows::choice_d(
                ui,
                "Denoise Device",
                &mut s.denoise_device,
                &d.denoise_device,
                &device,
                "Compute device for OIDN: Auto, CPU or Metal",
            );
        });
        // Guides: albedo/normal guide policy (OIDN and à-trous).
        let guide_gate = if !s.denoise {
            Some("Denoise is off")
        } else if s.denoise_method == DenoiseMethod::MetalFx {
            Some("MetalFX uses its own temporal history and guides")
        } else {
            None
        };
        ui.gated_ui(guide_gate, |ui| {
            let guides: Vec<(DenoiseGuides, &str)> =
                DenoiseGuides::ALL.iter().map(|g| (*g, g.label())).collect();
            crate::form::rows::choice_d(
                ui,
                "Denoise Guides",
                &mut s.denoise_guides,
                &d.denoise_guides,
                &guides,
                "Albedo/normal guides: Auto uses them when the render \
                 supplies them, On asks explicitly, Off forces the \
                 colour-only filter",
            );
        });
    }

    /// The Post FX palette: the Preview's denoise toggles over the
    /// Render item's post layers, like the Kernel palette beside it.
    /// Denoise rows edit the Preview's saved settings and restart the
    /// Preview; post rows edit the scene's Render item (one undo step
    /// per drag, as in the Render window's Image Processing tab).
    fn preview_postfx_window(&mut self, ctx: &egui::Context) {
        let (still_open, _) = self.palette_window(
            ctx,
            "preview-postfx",
            "Post FX",
            [340., 560.],
            None,
            |app, ui| {
                ui.set_width(310.);
                ui.label(
                    RichText::new("Post FX")
                        .strong()
                        .color(crate::theme::orange()),
                );
                ui.label(
                    RichText::new("Denoise for this Preview; post layers from the Render item")
                        .small(),
                );
                ui.separator();
                let before = app.preview.saved;
                crate::form::rows::scope(ui, "preview-postfx", |ui| {
                    Self::denoise_rows(ui, &mut app.preview.saved);
                });
                if app.preview.saved.denoise != before.denoise
                    || app.preview.saved.denoise_method != before.denoise_method
                    || app.preview.saved.denoise_strength != before.denoise_strength
                    || app.preview.saved.denoise_quality != before.denoise_quality
                    || app.preview.saved.denoise_device != before.denoise_device
                    || app.preview.saved.denoise_guides != before.denoise_guides
                {
                    app.preview.mark_saved();
                    if app.preview.open {
                        app.restart_preview();
                    }
                }
                ui.separator();
                app.postfx_sections(ui);
            },
        );
        if !still_open {
            self.preview.postfx_open = false;
        }
    }

    /// The Post FX palette's post layers: the Render item's post
    /// settings edited like the Image Processing tab's.
    fn postfx_sections(&mut self, ui: &mut Ui) {
        let before = self.editor.scene.render.clone();
        let mut s = before.clone();
        let changed = self.post_sections(ui, &mut s);
        self.apply_post_edit(ui, &before, s, changed);
    }

    /// The Render item's ray and clamp rows: the Kernel palette and the
    /// viewport's Render popover share them, so both write the same values
    /// and the same one undo step.
    fn kernel_rows(&mut self, ui: &mut Ui) {
        let before = self.editor.scene.render.clone();
        let mut s = before.clone();
        let mut changed = false;
        let mut int_row = |ui: &mut Ui, label: &str, value: &mut u32, tip: &str| {
            ui.horizontal(|ui| {
                ui.label(label).on_hover_text(tip);
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    let r = ui.add(
                        crate::numeric_tab::DragValue::new(value)
                            .range(0..=MAX_DEPTH)
                            .speed(0.2),
                    );
                    changed |= r.changed();
                    r.on_hover_text(tip);
                });
            });
        };
        int_row(
            ui,
            "Diffuse Depth",
            &mut s.diffuse_depth,
            "Most diffuse bounces (tetopath maxDiffuseDepth)",
        );
        int_row(
            ui,
            "Reflection Depth",
            &mut s.reflection_depth,
            "Most glossy bounces (tetopath maxGlossyDepth)",
        );
        int_row(
            ui,
            "Refraction Depth",
            &mut s.refraction_depth,
            "Most transmission bounces (tetopath maxSpecularDepth)",
        );
        ui.horizontal(|ui| {
            ui.label("Path Termination Power").on_hover_text(
                "tetopath's path termination (pathTerminationPower). 0 keeps its estimator's own Russian roulette",
            );
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                let r = ui.add(
                    crate::numeric_tab::DragValue::new(&mut s.path_termination_power)
                        .range(0.0..=MAX_PATH_TERMINATION_POWER)
                        .speed(0.01)
                        .max_decimals(2),
                );
                changed |= r.changed();
            });
        });
        ui.horizontal(|ui| {
            ui.label("Maximum Radiance").on_hover_text(
                "Indirect light brighter than this is clamped (tetopath giClamp). 0 is off; direct light is never clamped",
            );
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                let r = ui.add(
                    crate::numeric_tab::DragValue::new(&mut s.max_radiance)
                        .range(0.0..=1e6)
                        .speed(0.1)
                        .max_decimals(3),
                );
                changed |= r.changed();
            });
        });
        ui.horizontal(|ui| {
            ui.label("Adaptive Min Samples").on_hover_text(
                "Fewest samples the adaptive gate takes before a pixel may stop (tetopath adaptiveMinSamples); only used while Noise Threshold is above 0",
            );
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                let r = ui.add(
                    crate::numeric_tab::DragValue::new(&mut s.adaptive_min_samples)
                        .range(MIN_ADAPTIVE_SAMPLES..=MAX_ADAPTIVE_SAMPLES)
                        .speed(1.0),
                );
                changed |= r.changed();
            });
        });
        let ray_cone = ui.checkbox(&mut s.ray_cone_filtering, "Ray-Cone Filtering (Metal)");
        changed |= ray_cone.changed();
        ray_cone.on_hover_text(
            "Filter textures by the ray's footprint instead of sampling level 0 (tetopath rayConeFiltering)",
        );
        ui.horizontal(|ui| {
            ui.label("Film Scale").on_hover_text(
                "tetopath renders at this multiple of the picture size and box-resolves back down; trades render time for antialiasing",
            );
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                egui::ComboBox::from_id_salt("preview-film-scale")
                    .selected_text(format!("{}×", s.film_scale))
                    .show_ui(ui, |ui| {
                        for scale in FILM_SCALES {
                            if ui
                                .selectable_label(s.film_scale == scale, format!("{scale}×"))
                                .clicked()
                            {
                                s.film_scale = scale;
                                changed = true;
                            }
                        }
                    });
            });
        });
        self.light_kernel_rows(ui, &mut s);
        ui.label(RichText::new("Depth and clamp are one Render item, one undo step").small());
        if s == before {
            if !ui.input(|i| i.pointer.any_down()) {
                self.preview.kernel_gesture = None;
            }
            return;
        }
        let dragging = ui.input(|i| i.pointer.any_down());
        let gesture = match self.preview.kernel_gesture {
            Some(g) if dragging => g,
            _ => crate::colour_field::next_gesture(),
        };
        self.preview.kernel_gesture = dragging.then_some(gesture);
        let previous = self.editor.history.undo_fold.replace(gesture);
        self.run(Command::SetRenderSettings(s));
        self.editor.history.undo_fold = previous;
    }

    /// The Kernel palette's light rows (design/43 §4 S1): how tetopath
    /// picks lights, whether the vote table keeps updating, its EMA
    /// strength, and the firefly clamp. Mutates `s`; the caller commits
    /// it as the same one undo step (its `s == before` check).
    fn light_kernel_rows(
        &mut self,
        ui: &mut Ui,
        s: &mut operandi_core::render_settings::RenderSettings,
    ) {
        ui.horizontal(|ui| {
            ui.label("Light Sampling").on_hover_text(
                "How tetopath picks lights: Uniform keeps its power table; AI votes \
                 folds the luminance each light actually contributes into the choice \
                 (identical below 16 lights)",
            );
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                egui::ComboBox::from_id_salt("preview-light-sampling")
                    .selected_text(s.light_sampling.label())
                    .show_ui(ui, |ui| {
                        for sampling in LightSampling::ALL {
                            if ui
                                .selectable_label(s.light_sampling == sampling, sampling.label())
                                .clicked()
                            {
                                s.light_sampling = sampling;
                            }
                        }
                    });
            });
        });
        // UIC-117: the vote update rows grey out with the reason while
        // sampling is Uniform (they would do nothing).
        ui.gated_ui(
            crate::unavailable::unless(s.light_sampling.is_ai(), "Only with AI light sampling"),
            |ui| {
                let updates = ui.checkbox(&mut s.light_ai_update, "AI Light Updates");
                updates.on_hover_text(
                    "Keep rebuilding the vote table from each batch of samples \
                     (tetopath light.ai_update)",
                );
                ui.horizontal(|ui| {
                    ui.label("AI Update Strength").on_hover_text(
                        "How fast the vote table follows new samples: smaller is \
                         steadier (tetopath light.ai_update_strength)",
                    );
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        ui.add(
                            crate::numeric_tab::DragValue::new(&mut s.light_ai_update_strength)
                                .range(0.01..=1.0)
                                .speed(0.01)
                                .max_decimals(2),
                        );
                    });
                });
            },
        );
        ui.horizontal(|ui| {
            ui.label("Firefly Clamp").on_hover_text(
                "Absolute luminance ceiling per sample, direct light included \
                 (tetopath clampFirefly). 0 is off; quieter than Maximum Radiance \
                 but it can dull real highlights",
            );
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                ui.add(
                    crate::numeric_tab::DragValue::new(&mut s.clamp_firefly)
                        .range(0.0..=MAX_CLAMP_FIREFLY)
                        .speed(0.25)
                        .max_decimals(2),
                );
            });
        });
    }

    /// The Preview's own windows, opened from the Options menu.
    fn preview_window_items(&mut self, ui: &mut Ui) {
        if ui.button("Capabilities…").clicked() {
            self.preview.capabilities_open = true;
            ui.close();
        }
        if ui.button("Tetopath Log…").clicked() {
            self.preview.log_open = true;
            ui.close();
        }
    }

    fn preview_options_menu(&mut self, ui: &mut Ui) {
        self.menu_owned_input = true;
        let later = |ui: &mut Ui, label: &str, ticked: bool| {
            let mut t = ticked;
            ui.gated(
                Some("Not available yet"),
                egui::Checkbox::new(&mut t, label),
            );
        };
        let later_item = |ui: &mut Ui, label: &str| {
            ui.gated(Some("Not available yet"), egui::Button::new(label));
        };
        ui.set_min_width(220.);
        self.preview_window_items(ui);
        ui.separator();
        // Geometry.
        let _ = ui.radio(true, "Scene Preview");
        for label in ["Sphere", "Plane", "Preset Sphere", "Environment"] {
            ui.gated(
                Some("Not available yet"),
                egui::RadioButton::new(false, label),
            );
        }
        ui.separator();
        // Quality.
        let mut final_quality = self.preview.options.final_quality;
        if ui
            .checkbox(&mut final_quality, "Final Render Quality")
            .on_hover_text("Full resolution, every light path and render-level subdivision")
            .changed()
        {
            self.preview.options.set_final_quality(final_quality);
        }
        let o = &mut self.preview.options;
        if ui
            .checkbox(&mut o.full_resolution, "Full Resolution")
            .on_hover_text("Render at the scene's render frame size, scaled to fit")
            .changed()
        {
            self.preview.image_zoom = None;
            self.preview.image_pan = Vec2::ZERO;
        }
        later(ui, "Render All Outputs", false);
        ui.separator();
        // Light paths: tetopath's own.
        let o = &mut self.preview.options;
        ui.checkbox(&mut o.light_paths.shadows, "Shadows");
        ui.checkbox(&mut o.light_paths.diffuse, "Global Illumination");
        ui.checkbox(&mut o.light_paths.glossy, "Reflections");
        ui.checkbox(&mut o.light_paths.transmission, "Refractions");
        for (label, ticked) in [
            ("Displacements", true),
            ("Draft Displacements", true),
            ("Fur", true),
            ("Draft Fur", false),
            ("Volumetrics", true),
            ("Motion Blur", false),
            ("Render Proxy", true),
        ] {
            later(ui, label, ticked);
        }
        ui.separator();
        ui.checkbox(
            &mut self.preview.options.automatic_updates,
            "Automatic Geometry Updates",
        )
        .on_hover_text("Off: edits show after Reset Render, or pausing and resuming");
        ui.gated_ui(
            crate::unavailable::unless(
                self.preview.options.automatic_updates,
                "Turn on Automatic Geometry Updates first",
            ),
            |ui| {
                ui.checkbox(
                    &mut self.preview.options.follow_playhead,
                    "Follow Playhead While Playing",
                )
                .on_hover_text(
                    "While the timeline plays, restart the Preview on each pose at Playback Samples",
                );
            },
        );
        ui.separator();
        let threads = &mut self.preview.options.threads;
        ui.radio_value(threads, Threads::Multiple, "Use Multiple Threads")
            .on_hover_text("Every core but one");
        ui.radio_value(threads, Threads::All, "Use All Threads");
        ui.separator();
        ui.checkbox(
            &mut self.preview.options.only_selected,
            "Show Only Selected Items",
        );
        ui.checkbox(
            &mut self.preview.options.only_visible,
            "Show Only Visible Items",
        );
        ui.separator();
        let mut paused = self.preview.status() == Status::Paused;
        if ui.checkbox(&mut paused, "Pause Render").changed() {
            if paused {
                self.preview_status_click();
            } else {
                // Unticking starts again from scratch.
                self.restart_preview();
            }
        }
        if ui.button("Reset Render").clicked() {
            self.restart_preview();
            ui.close();
        }
        ui.separator();
        later_item(ui, "Load Progressive Render…");
        later_item(ui, "Save Progressive Render…");
        if ui
            .gated(
                crate::unavailable::unless(self.preview.has_picture(), "Render a picture first"),
                egui::Button::new("Save Image…"),
            )
            .on_hover_text("PNG or JPEG, through the LUT")
            .clicked()
        {
            self.preview_save_image();
            ui.close();
        }
        later_item(ui, "Save Layered Image…");
        ui.separator();
        later(ui, "Update Under Mouse", true);
        ui.menu_button("Trackball Rotation", |ui| {
            let _ = ui.radio(true, "Off");
            ui.gated(
                Some("Not available yet"),
                egui::RadioButton::new(false, "On"),
            );
        });
        later(ui, "Tool Activation", true);
        ui.separator();
        let render = format!("Render{}", self.shortcut("Render"));
        if ui
            .gated(
                crate::unavailable::unless(!self.render.busy(), "A render is already running"),
                egui::Button::new(render),
            )
            .clicked()
        {
            let ctx = ui.ctx().clone();
            self.start_render(&ctx);
            ui.close();
        }
        later_item(ui, "Render Animation");
    }

    fn preview_settings_window(&mut self, ctx: &egui::Context) {
        let mut open = true;
        let before = self.preview.saved;
        // A Quality pick is applied after the window closure, which holds
        // the settings' borrow (it also restarts a running Preview).
        let mut chosen_quality = None;
        let (still_open, _) = self.palette_window(
            ctx,
            "preview-settings",
            "Preview Settings",
            [330., 440.],
            None,
            |app, ui| {
                // Every row here is tetopath's now.
                let no_gate: Option<&str> = None;
                let s = &mut app.preview.saved;
                let d = crate::preview::Saved::default();
                use crate::form::{Unit, rows};
                ui.set_width(300.);
                rows::scope(ui, "preview-settings", |ui| {
                    ui.gated_ui(no_gate, |ui| {
                        let mut quality = Quality::of_saved(s);
                        let mut options: Vec<(Option<Quality>, &str)> = vec![(None, "Custom")];
                        options.extend(Quality::ALL.into_iter().map(|q| (Some(q), q.label())));
                        if rows::choice_d(
                            ui,
                            "Quality",
                            &mut quality,
                            &None,
                            &options,
                            "The Preview's sampling preset; a final render keeps the Render item's values",
                        )
                        .changed()
                            && let Some(q) = quality
                        {
                            q.apply(s);
                            chosen_quality = Some(q);
                        }
                        rows::number_d(
                            ui,
                            "Samples",
                            &mut s.samples,
                            d.samples,
                            Unit::Count,
                            1..=65_536,
                            "Samples per pixel the Preview refines to",
                        );
                        rows::number_d(
                            ui,
                            "Noise Threshold",
                            &mut s.threshold,
                            d.threshold,
                            Unit::Scalar,
                            0.0..=1.0,
                            "Adaptive sampling stops where noise is below this; 0 = off",
                        );
                        rows::number_d(
                            ui,
                            "Adaptive Min Samples",
                            &mut s.adaptive_min_samples,
                            d.adaptive_min_samples,
                            Unit::Count,
                            1..=1_000_000,
                            "Fewest samples the adaptive gate takes before a pixel may stop; only used while Noise Threshold is above 0",
                        );
                        rows::number_d(
                            ui,
                            "Playback Samples",
                            &mut s.playback_samples,
                            d.playback_samples,
                            Unit::Count,
                            1..=65_536,
                            "While the timeline plays, the Preview follows the playhead at this many samples; 16 keeps it quick, a higher value is smoother per pose",
                        );
                    });
                    rows::check_d(
                        ui,
                        "Show Viewport Controls",
                        &mut s.show_controls,
                        d.show_controls,
                        "Show the view's header buttons over the Preview",
                    );
                    Self::denoise_rows(ui, s);
                    rows::check_d(
                        ui,
                        "Dither",
                        &mut s.dither,
                        d.dither,
                        "Break up banding in smooth gradients with an ordered pattern when the picture is shown or saved at 8 bits",
                    );
                    ui.gated_ui(
                        crate::unavailable::unless(s.dither, "Turn on Dither first"),
                        |ui| {
                            rows::number_d(
                                ui,
                                "Dither Strength",
                                &mut s.dither_strength,
                                d.dither_strength,
                                Unit::Scalar,
                                0.0..=1.0,
                                "How far the pattern moves a pixel: 0 = none, 1 = one 8-bit step",
                            );
                        },
                    );
                    rows::check_d(
                        ui,
                        "Show Status Bar",
                        &mut s.show_status_bar,
                        d.show_status_bar,
                        "Show samples and time under the picture",
                    );
                    // Heat Map, Bake Mode and Layer Overlay are left out until
                    // built (UIC-117).
                });
            },
        );
        open = open && still_open;
        if self.preview.saved != before {
            // Dither changes the displayed picture only: redraw it from the
            // frame already in hand instead of rendering again.
            if self.preview.saved.dither != before.dither
                || self.preview.saved.dither_strength != before.dither_strength
            {
                self.preview.texture_stale = true;
            }
            self.preview.mark_saved();
        }
        if let Some(quality) = chosen_quality {
            // Applies all three rows and starts over at the new stop.
            self.preview_set_quality(quality);
        } else {
            // A hand-edited sampling stop applies like the toolbar's: once
            // the drag or typing settles, not at every step.
            let sampling_changed = self.preview.saved.samples != before.samples
                || self.preview.saved.threshold != before.threshold
                || self.preview.saved.adaptive_min_samples != before.adaptive_min_samples;
            // PFX-2: a denoise toggle or knob applies once the click or drag
            // settles, like the sampling rows.
            let denoise_changed = self.preview.saved.denoise != before.denoise
                || self.preview.saved.denoise_method != before.denoise_method
                || self.preview.saved.denoise_strength != before.denoise_strength
                || self.preview.saved.denoise_quality != before.denoise_quality
                || self.preview.saved.denoise_device != before.denoise_device
                || self.preview.saved.denoise_guides != before.denoise_guides;
            if (sampling_changed || denoise_changed)
                && self.preview.open
                && !ctx.input(|i| i.pointer.any_down())
            {
                self.restart_preview();
            }
        }
        if !open {
            self.preview.settings_open = false;
        }
    }

    /// What the tetopath engine can and cannot draw (the ⚠ badge and the
    /// Options menu open it). The scene-specific part is the last render's
    /// translation report; the rest is the engine's standing limits.
    fn preview_capabilities_window(&mut self, ctx: &egui::Context) {
        let (still_open, _) = self.palette_window(
            ctx,
            "preview-capabilities",
            "Engine Capabilities",
            [440., 480.],
            None,
            |app, ui| {
                ui.set_width(410.);
                ui.label(
                    RichText::new("tetopath")
                        .strong()
                        .color(crate::theme::orange()),
                );
                ui.label(
                    "The Preview's path tracer. Anything below is approximated by a \
                     fallback or left out, never silently.",
                );
                ui.add_space(6.);
                ui.label(RichText::new("This scene").strong());
                match &app.preview.report {
                    Some(entries) if !entries.is_empty() => {
                        for entry in entries {
                            ui.label(format!("• {entry}"));
                        }
                        if entries.len() >= operandi_tetopath::packet::REPORT_CAP {
                            ui.label(format!(
                                "• Only the first {} reasons are listed",
                                operandi_tetopath::packet::REPORT_CAP
                            ));
                        }
                    }
                    Some(_) => {
                        ui.label("Everything in this scene is represented.");
                    }
                    None => {
                        ui.label("No render has run yet.");
                    }
                }
                ui.add_space(6.);
                ui.collapsing("Supported", |ui| {
                    for item in TETOPATH_SUPPORTS {
                        ui.label(format!("• {item}"));
                    }
                });
                ui.collapsing("Not supported yet", |ui| {
                    for item in TETOPATH_LIMITS {
                        ui.label(format!("• {item}"));
                    }
                });
            },
        );
        if !still_open {
            self.preview.capabilities_open = false;
        }
    }

    /// The tetopath log (the toolbar's Log button and the Options menu):
    /// two tabs in one floating window (UIC-183). Events narrates what the
    /// app asked tetopath for and what came back; Native is the renderer's
    /// own stderr lines, forwarded by the v7 `on_log` callback.
    fn preview_tetopath_log_window(&mut self, ctx: &egui::Context) {
        let (still_open, _) = self.palette_window(
            ctx,
            "preview-tetopath-log",
            "Tetopath Log",
            [560., 420.],
            None,
            |app, ui| {
                ui.set_width(530.);
                ui.horizontal(|ui| {
                    if ui
                        .selectable_label(app.preview.log_tab == LogTab::Events, "Events")
                        .clicked()
                    {
                        app.preview.log_tab = LogTab::Events;
                    }
                    if ui
                        .selectable_label(app.preview.log_tab == LogTab::Native, "Native")
                        .clicked()
                    {
                        app.preview.log_tab = LogTab::Native;
                    }
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        if ui.button("Clear").clicked() {
                            match app.preview.log_tab {
                                LogTab::Events => app.preview.log_events.clear(),
                                LogTab::Native => app.preview.log_native.clear(),
                            }
                        }
                        if ui.button("Copy").clicked() {
                            let text = app
                                .preview
                                .log_lines()
                                .iter()
                                .cloned()
                                .collect::<Vec<_>>()
                                .join("\n");
                            ui.ctx().copy_text(text);
                        }
                    });
                });
                ui.separator();
                let tab = app.preview.log_tab;
                if app.preview.log_lines().is_empty() {
                    ui.label(match tab {
                        LogTab::Events => {
                            "No render events yet. Start a preview \
                            render: its translation report, denoise and fog lines, \
                            and outcome appear here."
                        }
                        LogTab::Native => "No native lines yet.",
                    });
                }
                for line in app.preview.log_lines().iter() {
                    ui.add(
                        egui::Label::new(RichText::new(line).monospace().size(11.))
                            .selectable(true)
                            .wrap(),
                    );
                }
                if tab == LogTab::Native {
                    ui.add_space(6.);
                    ui.label(
                        RichText::new(
                            "Native lines are the renderer's own output \
                             (shader.load, publish.stats, archive and evaluator \
                             warnings) — the same lines it writes to stderr. The \
                             shader-load and publish stats only print when \
                             TETOPATH_SHADER_STATS=1 or TETOPATH_PUBLISH_STATS=1 \
                             is set in Operandi's environment.",
                        )
                        .weak(),
                    );
                }
            },
        );
        if !still_open {
            self.preview.log_open = false;
        }
    }

    fn preview_status_bar(&mut self, ui: &mut Ui, rect: Rect) {
        let painter = ui.painter_at(rect);
        painter.rect_filled(rect, 0., Color32::from_gray(24));
        let status = self.preview.status();
        let (done, total) = self.preview.samples();
        let left = match &self.preview.error {
            Some(e) => e.clone(),
            None => preview::status_text(status, done, total),
        };
        // W7: tetopath names the filter that actually denoised, including a
        // named fallback.
        let left = match preview::denoise_note(self.preview.denoise.as_deref()) {
            Some(note) => format!("{left} · denoise: {note}"),
            None => left,
        };
        let left = match preview::fog_note(self.preview.fog.as_deref()) {
            Some(note) => format!("{left} · fog: {note}"),
            None => left,
        };
        let left = match preview::light_votes_note(self.preview.light_votes.as_deref()) {
            Some(note) => format!("{left} · light votes: {note}"),
            None => left,
        };
        let color = Color32::from_gray(200);
        let font = egui::FontId::proportional(12.);
        painter.text(
            rect.left_center() + vec2(8., -1.),
            egui::Align2::LEFT_CENTER,
            left,
            font.clone(),
            color,
        );
        painter.text(
            rect.right_center() + vec2(-8., -1.),
            egui::Align2::RIGHT_CENTER,
            preview::hms(self.preview.elapsed.at(Instant::now())),
            font,
            color,
        );
        if total > 0 {
            let fill = (done as f32 / total as f32).clamp(0.0, 1.0);
            let strip = Rect::from_min_max(pos2(rect.left(), rect.bottom() - 2.), rect.max);
            painter.rect_filled(
                Rect::from_min_size(strip.min, vec2(strip.width() * fill, 2.)),
                0.,
                crate::theme::orange(),
            );
        }
        if self.preview.elapsed.running() {
            ui.ctx().request_repaint_after(Duration::from_millis(500));
        }
    }

    fn preview_picture(&mut self, ui: &mut Ui, area: Rect) {
        let ppp = ui.ctx().pixels_per_point();
        let area_pixels = [
            (area.width() * ppp).max(16.) as u32,
            (area.height() * ppp).max(16.) as u32,
        ];
        self.preview.area_pixels = area_pixels;
        let response = ui.interact(
            area,
            egui::Id::new("preview-picture"),
            Sense::click_and_drag(),
        );
        let aspect = self
            .preview
            .request
            .as_ref()
            .map(|r| r.width as f32 / r.height.max(1) as f32)
            .or_else(|| self.preview_base_view().map(|base| base.aspect as f32))
            .unwrap_or(1.5);
        // Where the picture goes: fitted, or at the Shift+wheel zoom.
        let rect = match (self.preview.image_zoom, &self.preview.request) {
            (Some(z), Some(r)) => Rect::from_center_size(
                area.center() + self.preview.image_pan,
                vec2(r.width as f32, r.height as f32) * z / ppp,
            ),
            _ => preview::letterbox(area, aspect).translate(self.preview.image_pan),
        };
        self.preview.picture_rect = rect;
        if self.preview.texture_stale
            && let Some(p) = &self.preview.picture
        {
            let image = egui::ColorImage::from_rgba_unmultiplied(
                [p.width as usize, p.height as usize],
                &preview::display_pixels(
                    &p.rgba,
                    p.width as usize,
                    self.preview.effect,
                    self.preview.lut,
                    self.preview.saved.exposure_ev,
                    self.preview.saved.display_dither(),
                ),
            );
            let options = if p.coarse {
                egui::TextureOptions::NEAREST
            } else {
                egui::TextureOptions::LINEAR
            };
            match &mut self.preview.texture {
                Some(t) => t.set(image, options),
                None => {
                    self.preview.texture =
                        Some(ui.ctx().load_texture("operandi-preview", image, options))
                }
            }
            self.preview.texture_stale = false;
        }
        let painter = ui.painter_at(area);
        if let (Some(t), true) = (&self.preview.texture, self.preview.picture.is_some()) {
            painter.image(
                t.id(),
                rect,
                Rect::from_min_max(Pos2::ZERO, pos2(1., 1.)),
                Color32::WHITE,
            );
        } else {
            // Opens paused: a big Play triangle.
            let r = area.width().min(area.height()) * 0.12;
            let c = area.center();
            painter.add(egui::Shape::convex_polygon(
                vec![
                    c + vec2(-r * 0.7, -r),
                    c + vec2(r, 0.),
                    c + vec2(-r * 0.7, r),
                ],
                Color32::from_gray(if response.hovered() { 220 } else { 190 }),
                Stroke::NONE,
            ));
            if response.clicked() && self.preview.status() != Status::Rendering {
                self.preview_status_click();
            }
        }
        // Navigation and image pan/zoom.
        let (shift, ctrl, delta) = ui.input(|i| {
            (
                i.modifiers.shift,
                i.modifiers.ctrl || i.modifiers.command,
                i.pointer.delta(),
            )
        });
        if response.dragged() && delta != Vec2::ZERO {
            if self.preview.options.full_resolution || self.preview.image_zoom.is_some() {
                self.preview.image_pan += delta;
            } else if !self.preview.locked() {
                let kind = if shift {
                    NavigationKind::Pan
                } else if ctrl {
                    NavigationKind::Zoom
                } else {
                    NavigationKind::Orbit
                };
                self.preview_navigate(kind, delta, rect.height());
            }
        }
        if response.hovered() {
            let scroll = ui.input(|i| i.raw_scroll_delta);
            if scroll != Vec2::ZERO {
                if shift {
                    let current = self.preview.image_zoom.unwrap_or_else(|| {
                        self.preview
                            .request
                            .as_ref()
                            .map_or(1.0, |r| rect.width() * ppp / r.width.max(1) as f32)
                    });
                    let zoom_in = scroll.x + scroll.y > 0.0;
                    self.preview.image_zoom = Some(preview::zoom_step(current, zoom_in));
                } else if !self.preview.locked() && !self.preview.options.full_resolution {
                    let factor = self.input_preferences.options.wheel_zoom_factor(scroll.y);
                    self.preview_zoom(factor);
                }
            }
        }
        if response.double_clicked() {
            self.preview.image_zoom = None;
            self.preview.image_pan = Vec2::ZERO;
        }
    }

    fn preview_nav_camera(&mut self) -> Option<&mut Camera> {
        if self.preview.nav.is_none() {
            let base = self.preview_base_view()?;
            // Aim at the origin's depth, or 5 m ahead when it's behind.
            let depth = (-base.view.position).dot(base.view.forward);
            self.preview.nav = Some(orbit_from(
                &base.view,
                if depth > 0.1 { depth } else { 5.0 },
            ));
        }
        self.preview.nav.as_mut()
    }

    fn preview_navigate(&mut self, kind: NavigationKind, delta: Vec2, height: f32) {
        let zoom = self.input_preferences.options.drag_zoom_factor(delta);
        if let Some(camera) = self.preview_nav_camera() {
            navigate(camera, kind, delta, height, zoom);
        }
    }

    fn preview_zoom(&mut self, factor: f64) {
        if let Some(camera) = self.preview_nav_camera() {
            camera.distance = (camera.distance * factor).clamp(0.03, 1e7);
        }
    }

    /// Top-right corner controls, like a 3D viewport's.
    fn preview_corner(&mut self, ui: &mut Ui, area: Rect) {
        let show = self.preview.saved.show_controls;
        let count = if show { 6. } else { 2. };
        let rect = Rect::from_min_size(
            pos2(area.right() - count * 22. - 6., area.top() + 4.),
            vec2(count * 22., 22.),
        );
        let mut child = ui.new_child(
            egui::UiBuilder::new()
                .max_rect(rect)
                .layout(egui::Layout::left_to_right(egui::Align::Center)),
        );
        child.spacing_mut().item_spacing.x = 2.;
        let height = self.preview.picture_rect.height();
        if show {
            let free = !self.preview.locked() && !self.preview.options.full_resolution;
            for (glyph, kind, tip) in [
                (
                    Glyph::Pan,
                    NavigationKind::Pan,
                    "Drag to pan the preview camera",
                ),
                (
                    Glyph::Orbit,
                    NavigationKind::Orbit,
                    "Drag to orbit the preview camera",
                ),
                (
                    Glyph::Zoom,
                    NavigationKind::Zoom,
                    "Drag to zoom the preview camera",
                ),
            ] {
                let r = glyph_button(&mut child, glyph, false, tip);
                let delta = child.input(|i| i.pointer.delta());
                if r.dragged() && free && delta != Vec2::ZERO {
                    self.preview_navigate(kind, delta, height);
                }
            }
            let maximised = child.input(|i| i.viewport().maximized.unwrap_or(false));
            if glyph_button(&mut child, Glyph::Maximise, maximised, "Maximise").clicked() {
                child
                    .ctx()
                    .send_viewport_cmd(ViewportCommand::Maximized(!maximised));
            }
        }
        if glyph_button(
            &mut child,
            Glyph::Cog,
            self.preview.settings_open,
            "Preview Settings",
        )
        .clicked()
        {
            self.preview.settings_open = !self.preview.settings_open;
        }
        let header = self.preview.saved.show_header;
        if glyph_button(
            &mut child,
            Glyph::Triangle,
            !header,
            if header {
                "Hide the header"
            } else {
                "Show the header"
            },
        )
        .clicked()
        {
            self.preview.saved.show_header = !header;
            self.preview.mark_saved();
        }
    }

    /// Options > Save Image: PNG or JPEG through the effect and LUT.
    fn preview_save_image(&mut self) {
        let folder = self
            .project_folder(crate::project_files::RENDERS)
            .or_else(|| crate::render_ui::render_folder().ok())
            .unwrap_or_default();
        let extension = self.file_io_preferences.image_format.extension();
        let name = format!("Preview.{extension}");
        if !self.choose(
            crate::file_chooser::Choose::RenderImage { folder, name },
            crate::file_chooser::Purpose::PreviewImage,
        ) {
            match crate::render_ui::numbered_path(None, "Preview", extension) {
                Ok(path) => self.preview_save_to(path),
                Err(e) => self.status = e,
            }
        }
    }

    pub(crate) fn preview_save_to(&mut self, path: std::path::PathBuf) {
        let Some(p) = &self.preview.picture else {
            self.status = "The Preview has no picture to save yet".into();
            return;
        };
        let (width, height, rgba, passes) = (p.width, p.height, p.rgba.clone(), p.passes.clone());
        let pixels = preview::display_pixels(
            &rgba,
            width as usize,
            self.preview.effect,
            self.preview.lut,
            self.preview.saved.exposure_ev,
            self.preview.saved.display_dither(),
        );
        let result = crate::file_io_preferences::save_rgba(
            &path,
            &pixels,
            width,
            height,
            self.file_io_preferences.image(),
        );
        // Q2: the Render Outputs tetopath produced save beside the picture,
        // as F9's outputs do. A picture from before the render finished has
        // no AOVs yet; say so rather than write nothing silently.
        let outputs = if result.is_ok() {
            let outputs = self.editor.scene.shading_tree().render_outputs();
            let samples = self
                .preview
                .request
                .as_ref()
                .map_or(1, |request| request.samples.max(1));
            preview::save_render_outputs(
                &outputs,
                &path,
                preview::OutputPicture {
                    width,
                    height,
                    rgba: &rgba,
                    samples,
                    passes: &passes,
                },
                self.file_io_preferences.image(),
            )
        } else {
            Ok(Vec::new())
        };
        let wants_outputs = self
            .editor
            .scene
            .shading_tree()
            .render_outputs()
            .iter()
            .any(|output| {
                operandi_tetopath::output_supported(output.effect, output.in_group)
                    && !matches!(
                        output.effect,
                        operandi_core::shader_tree::OutputEffect::FinalColor
                            | operandi_core::shader_tree::OutputEffect::Alpha
                    )
            });
        self.status = match (result, outputs) {
            (Err(e), _) => format!("Couldn't save the Preview picture: {e}"),
            (Ok(()), Err(e)) => format!(
                "Saved the Preview picture as {}; a Render Output failed: {e}",
                path.display()
            ),
            (Ok(()), Ok(files)) if !files.is_empty() => format!(
                "Saved the Preview picture as {} and {} Render Output{}",
                path.display(),
                files.len(),
                if files.len() == 1 { "" } else { "s" }
            ),
            (Ok(()), Ok(_)) if wants_outputs && passes.is_empty() => format!(
                "Saved the Preview picture as {} (Render Outputs are written when the Preview finishes)",
                path.display()
            ),
            (Ok(()), Ok(_)) => format!("Saved the Preview picture as {}", path.display()),
        };
    }

    /// Top bar, right of Work Plane: Render (F9), styled like the other
    /// top-bar buttons. (Preview moved to the viewport header, next to
    /// Shader Nodes, at the maintainer's request 2026-12-10.)
    pub(crate) fn render_buttons(&mut self, ui: &mut Ui) {
        let key = self
            .bindings
            .get("Render")
            .filter(|b| !b.is_empty())
            .cloned()
            .unwrap_or_default();
        let mut job = egui::text::LayoutJob::default();
        let style = ui.style().clone();
        RichText::new("Render").append_to(
            &mut job,
            &style,
            egui::FontSelection::Default,
            egui::Align::Center,
        );
        if !key.is_empty() {
            RichText::new(format!("  {key}")).weak().append_to(
                &mut job,
                &style,
                egui::FontSelection::Default,
                egui::Align::Center,
            );
        }
        // The button takes the width its icon, label and hint need, even
        // when the bar is short of room (Jason's QA).
        let render = ui
            .add(
                crate::icons::button_with(ui, crate::icons::Icon::Render, job.into())
                    .wrap_mode(egui::TextWrapMode::Extend),
            )
            .on_hover_text(format!("Render{}", self.shortcut_hint("Render")));
        if render.clicked() {
            self.render_key();
        }
    }

    /// " (F9)" for a tooltip, or nothing when the action is unbound.
    fn shortcut_hint(&self, action: &str) -> String {
        self.bindings
            .get(action)
            .filter(|b| !b.is_empty())
            .map(|b| format!(" ({b})"))
            .unwrap_or_default()
    }
}

pub(crate) fn preview_id() -> egui::ViewportId {
    egui::ViewportId::from_hash_of("operandi-preview-window")
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::tests::{box_app, draw, key};
    use operandi_render::{Region, RenderMesh, Settings};

    /// Stands in for the renderer: a flat picture of the asked size; with
    /// more than one sample it waits to be cancelled (or finished) when
    /// `SLOW` is set, so tests can watch a running preview.
    pub(super) fn fake(
        _meshes: &[RenderMesh],
        s: &Settings,
        _base: Option<Vec<f32>>,
        control: &RenderControl,
    ) -> operandi_core::Result<Image> {
        if s.samples > 1 && SLOW.load(std::sync::atomic::Ordering::SeqCst) {
            while !control.finish_requested() {
                if control.cancelled() {
                    return Err("Cancelled".into());
                }
                std::thread::sleep(Duration::from_millis(2));
            }
        }
        if control.cancelled() {
            return Err("Cancelled".into());
        }
        let value = if s.samples == 1 { 0.25 } else { 0.5 };
        let mut rgba = vec![value; s.width as usize * s.height as usize * 4];
        operandi_render::paste_region(&mut rgba, s.width, Region::whole(s.width, s.height), &[]);
        Ok(Image {
            width: s.width,
            height: s.height,
            rgba,
            device: "Test".into(),
            used_gpu: false,
            denoised: s.denoise,
            samples: s.samples,
            light_groups: Vec::new(),
            passes: Vec::new(),
            values: Vec::new(),
            cryptomatte_manifests: Vec::new(),
        })
    }

    static SLOW: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
    /// Tests that use SLOW run one at a time.
    static SERIAL: std::sync::Mutex<()> = std::sync::Mutex::new(());

    fn app() -> (Operandi, egui::Context) {
        let mut a = box_app();
        a.camera.view = View::Perspective;
        // The product Preview is tetopath-only. These lifecycle tests drive
        // the test stand-in (the `Engine::StandIn` variant exists in test
        // builds only) so they stay fast and do not need a scene camera.
        a.preview.engine = Engine::StandIn;
        a.preview.set_renderer(fake);
        let ctx = egui::Context::default();
        for _ in 0..2 {
            draw(&mut a, &ctx, Vec2::new(1000., 700.), vec![]);
        }
        (a, ctx)
    }

    /// Polls until `until` holds. The limit is generous because a busy
    /// machine (a merge check beside other builds) once took over 2 s; a
    /// passing run returns within milliseconds either way.
    fn settle(a: &mut Operandi, ctx: &egui::Context, until: impl Fn(&Operandi) -> bool) {
        const POLLS: u32 = 5_000; // 20 s at 4 ms
        for _ in 0..POLLS {
            a.poll_preview(ctx);
            if until(a) {
                return;
            }
            std::thread::sleep(Duration::from_millis(4));
        }
        panic!("preview never got there: {:?}", a.preview.status());
    }

    #[test]
    fn opens_paused_then_renders_and_finishes() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        SLOW.store(false, std::sync::atomic::Ordering::SeqCst);
        let (mut a, ctx) = app();
        a.open_preview();
        a.poll_preview(&ctx);
        assert!(a.preview.open);
        assert_eq!(a.preview.status(), Status::Paused);
        assert!(!a.preview.has_picture());
        a.preview_status_click();
        assert_eq!(a.preview.status(), Status::Rendering);
        settle(&mut a, &ctx, |a| a.preview.status() == Status::Finished);
        let p = a.preview.picture.as_ref().unwrap();
        assert!(!p.coarse && p.rgba.iter().all(|&v| v == 0.5));
        let r = a.preview.request.clone().unwrap();
        assert_eq!((p.width, p.height), (r.width, r.height));
        assert_eq!(a.preview.samples(), (256, 256));
        // Finished: the Status button starts over.
        a.preview_status_click();
        assert_eq!(a.preview.status(), Status::Rendering);
        settle(&mut a, &ctx, |a| a.preview.status() == Status::Finished);
        // Closing lets go of everything; reopening is paused again.
        a.close_preview();
        assert!(!a.preview.open && !a.preview.has_picture());
        a.open_preview();
        assert_eq!(a.preview.status(), Status::Paused);
    }

    #[test]
    fn postfx_palette_opens_and_closes_with_the_preview() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let (mut a, ctx) = app();
        a.open_preview();
        a.poll_preview(&ctx);
        a.preview.postfx_open = true;
        a.poll_preview(&ctx);
        assert!(a.preview.postfx_open, "the Post FX palette stays open");
        a.close_preview();
        assert!(!a.preview.postfx_open, "closing the Preview closes Post FX");
    }

    #[test]
    fn pause_keeps_samples_and_edits_restart() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        SLOW.store(true, std::sync::atomic::Ordering::SeqCst);
        let (mut a, ctx) = app();
        a.open_preview();
        a.poll_preview(&ctx);
        a.preview_status_click();
        settle(&mut a, &ctx, |a| {
            a.preview.picture.as_ref().is_some_and(|p| p.coarse)
        });
        // Pause and resume the same job. The test holds each job's control
        // (not just its address) so a restarted job can never be handed the
        // freed allocation's address and look like the old one.
        let first = Arc::clone(&a.preview.job.as_ref().unwrap().control);
        a.preview_status_click();
        assert_eq!(a.preview.status(), Status::Paused);
        a.preview_status_click();
        assert_eq!(a.preview.status(), Status::Rendering);
        assert!(Arc::ptr_eq(
            &a.preview.job.as_ref().unwrap().control,
            &first
        ));
        // An edit restarts it (after the settle time).
        a.editor.scene.items[0].transform.translation.x += 1.0;
        a.preview.last_check = None;
        settle(&mut a, &ctx, |a| {
            a.preview
                .job
                .as_ref()
                .is_some_and(|j| !Arc::ptr_eq(&j.control, &first))
        });
        // A light path change restarts it too.
        let second = Arc::clone(&a.preview.job.as_ref().unwrap().control);
        a.preview.options.light_paths.glossy = false;
        settle(&mut a, &ctx, |a| {
            a.preview
                .job
                .as_ref()
                .is_some_and(|j| !Arc::ptr_eq(&j.control, &second))
        });
        assert!(!a.preview.request.as_ref().unwrap().light_paths.glossy);
        a.close_preview();
        SLOW.store(false, std::sync::atomic::Ordering::SeqCst);
    }

    #[test]
    fn automatic_updates_off_waits_for_reset() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        SLOW.store(false, std::sync::atomic::Ordering::SeqCst);
        let (mut a, ctx) = app();
        a.open_preview();
        a.preview.options.automatic_updates = false;
        a.poll_preview(&ctx);
        a.preview_status_click();
        settle(&mut a, &ctx, |a| a.preview.status() == Status::Finished);
        a.editor.scene.items[0].transform.translation.x += 1.0;
        a.preview.last_check = None;
        for _ in 0..50 {
            a.poll_preview(&ctx);
            std::thread::sleep(Duration::from_millis(4));
        }
        assert_eq!(a.preview.status(), Status::Finished, "edit ignored");
        a.restart_preview();
        assert_eq!(a.preview.status(), Status::Rendering);
        assert_eq!(
            a.preview.request.as_ref().unwrap().scene_serial,
            a.preview.scene_serial
        );
        a.close_preview();
    }

    #[test]
    fn playback_follows_the_playhead_at_the_playback_cap() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        SLOW.store(true, std::sync::atomic::Ordering::SeqCst);
        let (mut a, ctx) = app();
        a.open_preview();
        a.poll_preview(&ctx);
        a.preview_status_click();
        settle(&mut a, &ctx, |a| {
            a.preview.picture.as_ref().is_some_and(|p| p.coarse)
        });
        assert_eq!(a.preview.request.as_ref().unwrap().samples, 256);

        let old = Arc::clone(&a.preview.job.as_ref().unwrap().control);
        a.editor.anim.playing = Some(false);
        a.editor.scene.items[0].transform.translation.x += 1.0;
        a.poll_preview(&ctx);

        // One generation in flight: the picture on screen was replaced.
        assert!(old.cancelled(), "the superseded generation is cancelled");
        let job = a.preview.job.as_ref().expect("the follow started a job");
        assert!(!Arc::ptr_eq(&job.control, &old));
        let request = a.preview.request.as_ref().unwrap();
        assert_eq!(
            request.samples,
            preview::DEFAULT_PLAYBACK_SAMPLES,
            "playback restarts on the quick generation"
        );
        assert!(
            request.adaptive_min_samples <= request.samples,
            "the adaptive minimum cannot outlast the cap"
        );
        assert!(!a.preview.finished, "the new generation is running");

        a.editor.anim.playing = None;
        a.close_preview();
        SLOW.store(false, std::sync::atomic::Ordering::SeqCst);
    }

    /// The follow coalesces: a generation that has not shown a frame yet is
    /// left alone, so a slow scene keeps showing the previous pose instead of
    /// a blank window.
    #[test]
    fn playback_follow_waits_for_the_first_frame() {
        let (mut a, ctx) = app();
        a.preview.request = Some(a.preview_request().unwrap());
        let (_tx, rx) = mpsc::channel();
        let control = Arc::new(RenderControl::default());
        a.preview.job = Some(Job {
            control: Arc::clone(&control),
            rx,
            full: false,
            seen: 0,
        });
        a.editor.anim.playing = Some(false);
        a.editor.scene.items[0].transform.translation.x += 1.0;
        a.poll_preview(&ctx);
        assert!(!control.cancelled(), "the first frame is still coming");
        assert!(a.preview.job.is_some());
    }

    /// Playback Samples is a ceiling, and only while the timeline plays with
    /// Follow Playhead and Automatic Updates on.
    #[test]
    fn playback_samples_is_a_cap_not_a_new_target() {
        let (mut a, _ctx) = app();
        a.preview.area_pixels = [640, 360];
        a.preview.saved.samples = 256;
        a.preview.saved.playback_samples = 12;
        a.preview.saved.adaptive_min_samples = 32;
        assert_eq!(a.preview_request().unwrap().samples, 256);
        assert_eq!(a.preview_request().unwrap().adaptive_min_samples, 32);

        a.editor.anim.playing = Some(false);
        let capped = a.preview_request().unwrap();
        assert_eq!(capped.samples, 12);
        assert_eq!(capped.adaptive_min_samples, 12);
        // A lower Samples setting still wins.
        a.preview.saved.samples = 8;
        assert_eq!(a.preview_request().unwrap().samples, 8);
        // Either switch turns the follow and its cap off.
        a.preview.saved.samples = 256;
        a.preview.options.follow_playhead = false;
        assert_eq!(a.preview_request().unwrap().samples, 256);
        a.preview.options.follow_playhead = true;
        a.preview.options.automatic_updates = false;
        assert_eq!(a.preview_request().unwrap().samples, 256);
    }

    #[test]
    fn lock_freezes_the_size_and_ctrl_lock_restores_quality() {
        let (mut a, _ctx) = app();
        a.open_preview();
        a.preview.area_pixels = [600, 400];
        let before = a.preview_request().unwrap();
        // Plain lock: resizing and navigating change nothing.
        a.preview_lock(false);
        a.preview.area_pixels = [300, 200];
        a.preview_navigate(NavigationKind::Orbit, vec2(40., 0.), 400.);
        assert_eq!(a.preview_request().unwrap(), before);
        a.preview_lock(false);
        assert!(!a.preview.locked());
        a.preview.nav = None;
        a.preview.area_pixels = [600, 400];
        // Ctrl+click: lock at Final Render Quality (full resolution).
        a.preview_lock(true);
        assert!(a.preview.locked() && a.preview.options.final_quality);
        let locked = a.preview_request().unwrap();
        a.preview.area_pixels = [300, 200];
        assert_eq!(a.preview_request().unwrap(), locked);
        a.preview_lock(false);
        assert!(!a.preview.locked() && !a.preview.options.final_quality);
        let after = a.preview_request().unwrap();
        assert!(after.width < before.width);
    }

    #[test]
    fn f9_holds_the_preview_and_resumes_it() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        SLOW.store(true, std::sync::atomic::Ordering::SeqCst);
        let (mut a, ctx) = app();
        a.open_preview();
        a.poll_preview(&ctx);
        a.preview_status_click();
        a.hold_preview_for_final();
        assert!(a.preview.held_for_final);
        assert_eq!(a.preview.status(), Status::Paused);
        a.release_preview_after_final();
        assert_eq!(a.preview.status(), Status::Rendering);
        a.close_preview();
        SLOW.store(false, std::sync::atomic::Ordering::SeqCst);
    }

    #[test]
    fn navigation_moves_the_preview_camera_not_the_scene() {
        let (mut a, _ctx) = app();
        a.open_preview();
        a.preview.area_pixels = [600, 400];
        let scene = a.editor.scene.clone();
        let before = a.preview_request().unwrap().view;
        a.preview_navigate(NavigationKind::Orbit, vec2(40., 0.), 400.);
        let after = a.preview_request().unwrap().view;
        assert!((after.position - before.position).length() > 1e-3);
        assert!(!preview::renders_differently(&scene, &a.editor.scene));
        // An orbit camera made from a view looks the same way.
        let cam = orbit_from(&before, 5.0);
        let (pos, _, _, fwd) = cam.basis();
        assert!((pos - before.position).length() < 1e-6);
        assert!((fwd - before.forward).length() < 1e-6);
    }

    /// A tetopath progressive frame is already a full linear picture: it is
    /// not a coarse pass, and it must leave the job running until Done.
    #[test]
    fn tetopath_frame_is_a_full_picture_and_keeps_the_job_alive() {
        let (mut a, ctx) = app();
        let (tx, rx) = mpsc::channel();
        a.preview.job = Some(Job {
            control: Arc::new(RenderControl::default()),
            rx,
            full: false,
            seen: 9,
        });
        tx.send(Message::Frame(Image {
            width: 2,
            height: 2,
            rgba: vec![0.25; 16],
            device: "tetopath (CPU)".into(),
            used_gpu: false,
            denoised: false,
            samples: 4,
            light_groups: Vec::new(),
            passes: Vec::new(),
            values: Vec::new(),
            cryptomatte_manifests: Vec::new(),
        }))
        .expect("send the frame");
        a.take_preview_pictures(&ctx, Instant::now());

        let p = a.preview.picture.as_ref().expect("the frame is shown");
        assert_eq!((p.width, p.height), (2, 2));
        assert!(!p.coarse, "a tetopath frame is not a coarse pass");
        assert!(a.preview.texture_stale);
        let job = a.preview.job.as_ref().expect("the job keeps rendering");
        assert!(job.full);
        assert_eq!(job.seen, 0, "a tetopath frame never fills the preview slot");
        assert_eq!(a.preview.status(), Status::Rendering);
    }

    /// This fork has one Preview renderer: tetopath. There is no picker and
    /// no fallback engine.
    #[test]
    fn tetopath_is_the_only_preview_engine() {
        assert_eq!(PreviewState::default().engine, Engine::Tetopath);
    }

    /// A tetopath report carries every reason (not just the summary) to the
    /// capability panel, and an empty report clears the previous badge.
    #[test]
    fn a_tetopath_report_reaches_the_capability_panel() {
        let (mut a, ctx) = app();
        let (tx, rx) = mpsc::channel();
        a.preview.job = Some(Job {
            control: Arc::new(RenderControl::default()),
            rx,
            full: true,
            seen: 0,
        });
        tx.send(Message::Report {
            summary: "tetopath: a (+1 more)".into(),
            entries: vec!["a".into(), "b".into()],
        })
        .expect("send the report");
        a.take_preview_pictures(&ctx, Instant::now());
        assert_eq!(a.preview.note.as_deref(), Some("tetopath: a (+1 more)"));
        assert_eq!(
            a.preview.report.as_deref(),
            Some(["a".to_string(), "b".to_string()].as_slice())
        );

        tx.send(Message::Report {
            summary: String::new(),
            entries: Vec::new(),
        })
        .expect("send the empty report");
        a.take_preview_pictures(&ctx, Instant::now());
        assert!(a.preview.note.is_none());
        assert_eq!(a.preview.report.as_ref().map(Vec::len), Some(0));
    }

    /// A log stamp is the wall clock (`HH:MM:SS`), never the render
    /// timer's zero-filled first second.
    #[test]
    fn log_stamp_is_a_wall_clock_time() {
        let stamp = log_stamp();
        let bytes = stamp.as_bytes();
        assert_eq!(stamp.len(), 8, "HH:MM:SS: {stamp}");
        assert!(bytes[2] == b':' && bytes[5] == b':', "HH:MM:SS: {stamp}");
        assert!(
            stamp.split(':').all(|part| part.parse::<u32>().is_ok()),
            "numeric fields: {stamp}"
        );
    }

    /// The structured tetopath stream narrates into the log's Events tab in
    /// order: translation report, denoise and fog lines, then the outcome.
    /// A light-vote line that clears (empty) is not an event.
    #[test]
    fn tetopath_events_reach_the_log() {
        let (mut a, ctx) = app();
        let (tx, rx) = mpsc::channel();
        a.preview.job = Some(Job {
            control: Arc::new(RenderControl::default()),
            rx,
            full: true,
            seen: 0,
        });
        tx.send(Message::Report {
            summary: "tetopath: a 4 Color Gradient environment is drawn as a \
                      two-colour sky (+1 more)"
                .into(),
            entries: vec![
                "a 4 Color Gradient environment is drawn as a two-colour sky; \
                 its horizon colours and exponents are approximated"
                    .into(),
                "a material is left out".into(),
            ],
        })
        .expect("send the report");
        tx.send(Message::Denoise("off".into()))
            .expect("send denoise");
        tx.send(Message::Fog("depth".into())).expect("send fog");
        tx.send(Message::LightVotes(String::new()))
            .expect("send the light-vote clear");
        tx.send(Message::Done(Err("boom".into())))
            .expect("send the failure");
        a.take_preview_pictures(&ctx, Instant::now());

        let events = &a.preview.log_events;
        let at = |needle: &str| events.iter().position(|line| line.contains(needle));
        for needle in [
            "a 4 Color Gradient environment is drawn as a two-colour sky; \
             its horizon colours and exponents are approximated",
            "a material is left out",
            "denoise: off",
            "fog: depth",
            "failed: boom",
        ] {
            assert!(at(needle).is_some(), "{needle} in the log: {events:?}");
        }
        assert!(
            !events.iter().any(|line| line.contains("unsupported:")),
            "an approximated entry is not labelled unsupported: {events:?}"
        );
        assert_eq!(
            events
                .iter()
                .filter(|line| line.contains("4 Color Gradient"))
                .count(),
            1,
            "the first entry is not repeated as a summary line: {events:?}"
        );
        assert!(
            at("4 Color Gradient").unwrap() < at("failed:").unwrap(),
            "events stay in render order: {events:?}"
        );
        assert!(
            !events.iter().any(|line| line.contains("light votes")),
            "a cleared light-vote line narrates nothing: {events:?}"
        );
    }

    /// Native renderer lines land in the log's Native tab (not Events), and
    /// each tab's queue wraps at LOG_CAP instead of growing without bound.
    #[test]
    fn native_lines_reach_the_log_native_tab() {
        let (mut a, _ctx) = app();
        a.preview
            .event("render started: 2x2 at 4 samples (tetopath)".into());
        let stamp = log_stamp();
        log_push(
            &mut a.preview.log_native,
            &stamp,
            "shader.load: archive=off".into(),
        );
        assert!(
            a.preview
                .log_events
                .iter()
                .any(|line| line.contains("render started: 2x2")),
            "the start event is in Events"
        );
        assert_eq!(
            a.preview.log_lines().len(),
            1,
            "the Events tab does not show native lines"
        );
        a.preview.log_tab = LogTab::Native;
        assert!(
            a.preview
                .log_lines()
                .iter()
                .any(|line| line.contains("shader.load: archive=off"))
        );

        for i in 0..LOG_CAP + 5 {
            log_push(&mut a.preview.log_native, &stamp, format!("line-{i}"));
        }
        assert_eq!(a.preview.log_native.len(), LOG_CAP);
        assert!(
            a.preview
                .log_native
                .back()
                .is_some_and(|line| line.contains(&format!("line-{}", LOG_CAP + 4))),
            "the newest line survives the wrap"
        );
    }

    /// A click: move, press, release, move away.
    fn click_at(a: &mut Operandi, ctx: &egui::Context, size: Vec2, at: Pos2) {
        let button = |pressed| egui::Event::PointerButton {
            pos: at,
            button: egui::PointerButton::Primary,
            pressed,
            modifiers: egui::Modifiers::NONE,
        };
        draw(a, ctx, size, vec![egui::Event::PointerMoved(at)]);
        draw(a, ctx, size, vec![button(true)]);
        draw(a, ctx, size, vec![button(false)]);
        draw(a, ctx, size, vec![egui::Event::PointerMoved(pos2(1., 1.))]);
    }

    #[test]
    fn the_render_popover_opens_from_the_viewport_header() {
        let (mut a, ctx) = app();
        let size = Vec2::new(1000., 700.);
        let view = a.active_view;
        let button = a.corner.rects[&(view, crate::viewport_buttons::Corner::Render)];
        // Opening it closes the other unpinned popover (UIC-181).
        a.toggle_view_properties(view, None);
        click_at(&mut a, &ctx, size, button.center());
        assert_eq!(a.corner.render_popover, Some(view));
        assert_eq!(a.corner.properties.view, None);
        assert!(a.corner.popover_rect.is_some(), "the popover drew");
        // Its Open Preview row opens the Preview; the popover stays.
        assert!(!a.preview.open);
        let preview = a.corner.render_rows["preview"];
        click_at(&mut a, &ctx, size, preview.center());
        assert!(a.preview.open);
        assert_eq!(a.corner.render_popover, Some(view));
        // The header button closes it.
        click_at(&mut a, &ctx, size, button.center());
        assert_eq!(a.corner.render_popover, None);
    }

    #[test]
    fn escape_and_a_click_outside_close_the_render_popover() {
        let (mut a, ctx) = app();
        let size = Vec2::new(1000., 700.);
        let view = a.active_view;
        a.corner.render_popover = Some(view);
        draw(&mut a, &ctx, size, vec![]);
        draw(&mut a, &ctx, size, vec![key(egui::Key::Escape)]);
        assert_eq!(a.corner.render_popover, None);
        // And a click in the viewport, away from the popover.
        a.corner.render_popover = Some(view);
        draw(&mut a, &ctx, size, vec![]);
        click_at(&mut a, &ctx, size, pos2(size.x * 0.2, size.y * 0.9));
        assert_eq!(a.corner.render_popover, None);
    }

    #[test]
    fn the_window_and_buttons_draw() {
        let (mut a, ctx) = app();
        a.open_preview();
        for _ in 0..3 {
            draw(&mut a, &ctx, Vec2::new(1000., 700.), vec![]);
        }
        assert!(a.preview.open);
    }

    /// The bottom render toolbar keeps one row when the controls fit and
    /// wraps to two on a narrow Preview; the picture area always excludes it.
    #[test]
    fn the_render_toolbar_wraps_before_its_controls_collide() {
        assert_eq!(toolbar_height(1000.), TOOLBAR_ROW_H);
        assert_eq!(toolbar_height(640.), 2.0 * TOOLBAR_ROW_H);
        assert_eq!(toolbar_height(TOOLBAR_ONE_ROW), TOOLBAR_ROW_H);
        assert_eq!(toolbar_height(TOOLBAR_ONE_ROW - 1.), 2.0 * TOOLBAR_ROW_H);
    }
}
