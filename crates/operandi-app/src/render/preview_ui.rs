//! The Preview window (F8; RP-*): a floating OS window with a progressive
//! Cycles render of the scene that starts over whenever something it shows
//! changes. It opens paused; Play (or the Status button) starts it.
//!
//! Each start renders a coarse pass first (an eighth of the pixels across,
//! one sample) so something shows at once, then the full-size pass with
//! adaptive sampling up to the sample target and denoising at the end
//! (RP-Q3). Both run on their own thread, so the main window never waits.
//! A final render (F9) pauses the Preview and resumes it afterwards, so two
//! Cycles renders never run flat out together.
//!
//! With a kit's live renderer chosen in the Render item (Storm, or another
//! Hydra renderer), the Preview draws with that instead (preview_kit.rs).
use crate::camera::View;
use crate::input::NavigationKind;
use crate::preview::{
    self, Effect, Elapsed, Lut, Options, Request, Saved, Shading, Status, StatusClick, Threads,
};
use crate::render::preview_kit::{self, KitPreview};
use crate::unavailable::Gate;
use crate::{Camera, Operandi};
use eframe::egui::{
    self, Color32, Pos2, Rect, RichText, Sense, Stroke, TextureHandle, Ui, Vec2, ViewportCommand,
    pos2, vec2,
};
use glam::DVec3;
use operandi_core::Command;
use operandi_core::kit_render::KitRenderer;
use operandi_core::render_settings::{
    FILM_SCALES, MAX_ADAPTIVE_SAMPLES, MAX_DEPTH, MAX_PATH_TERMINATION_POWER, MIN_ADAPTIVE_SAMPLES,
};
use operandi_cycles::{Image, RenderControl, RenderMesh, Settings};
use std::sync::{Arc, mpsc};
use std::time::{Duration, Instant};

/// The renderer the preview calls; tests swap in a stand-in.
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
/// case is tetopath with its capabilities badge: about 810 points.
const TOOLBAR_ONE_ROW: f32 = 840.;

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
    "One image or Checker/Noise texture on Base Color or Roughness",
    "Procedural displacement: one Checker or Noise height on Displacement, baked into the mesh at plan time",
    "UV-mapped Bump and Normal images, including clear-coat relief",
    "Sun, point, spot and area lights, in Cycles' physical units",
    "Object light linking (a light's Item Group as Include/Exclude object names; the preview renders this packet on the CPU)",
    "Denoising: auto, OIDN, bilateral and atrous, plus the opt-in MetalFX temporal filter; the status line names the filter that ran",
    "Environment layers: HDRI, Constant and 2 Color Gradient, with per-ray visibility",
    "Inline OSL surface and closure programs (Metal backend only)",
    "Progressive linear frames; pause, resume, finish and cancel",
    "Depth, Shading/Geometric Normal and Diffuse Color Render Outputs, saved beside the Preview picture",
    "Kernel rows: ray depths, Maximum Radiance, path termination, adaptive minimum samples, ray-cone filtering (Metal) and a 1×/2×/4× internal film scale",
];

/// What tetopath cannot draw yet, in any scene. The scene-specific reasons
/// are the report above; this is the engine's own limit list.
const TETOPATH_LIMITS: &[&str] = &[
    "Arbitrary shader node graphs; the Principled constant or one texture per channel is used",
    "A Specular Ior Level texture; tetopath's specular is F0, so the constant F0 is used",
    "Glass and transparency modes; the surface renders opaque",
    "Image displacement; tetopath loads plan images after dicing the mesh, so a Checker or Noise height is used instead and a reason is reported",
    "Render Outputs other than Depth, Shading/Geometric Normal and Diffuse Color; material value outputs (this scene's reasons name them)",
    "Region rendering",
    "Light group render passes and per-group AOVs; a light's group name is kept for tetopath's Light Group items",
    "Portal lights, IES profiles and light gobos",
    "Environment stacks with more than one image, light probes, and blended, inverted or tilted images",
    "Panoramic cameras",
    "OSL pattern programs: a pattern produces outputs, not a shading description",
    "The CPU oracle has no OSL interpreter; OSL programs need the Metal backend",
];

/// What Cycles will not draw in `scene`, one entry per item: the capability
/// panel and its badge name each one, so the picture is never silently
/// incomplete. tetopath's own reasons arrive with its translation report;
/// Cycles needs no report for anything else it draws.
fn cycles_caveats(scene: &operandi_core::Scene) -> Vec<String> {
    scene
        .items
        .iter()
        .filter(|item| item.sdf.is_some() && scene.shows(item))
        .map(|item| {
            format!(
                "{}: an SDF item is not drawn by Cycles (tetopath raymarches it)",
                item.name
            )
        })
        .collect()
}

/// The Preview's renderer choice.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum Engine {
    Cycles,
    Tetopath,
}

/// The backend the tetopath engine renders on. Metal is the product path;
/// `OPERANDI_TETOPATH_BACKEND=cpu` selects the CPU oracle for QA.
fn tetopath_backend() -> operandi_tetopath::Backend {
    match std::env::var("OPERANDI_TETOPATH_BACKEND").as_deref() {
        Ok("cpu") | Ok("CPU") => operandi_tetopath::Backend::Cpu,
        _ => operandi_tetopath::Backend::Metal,
    }
}

impl Engine {
    const ALL: [Engine; 2] = [Engine::Cycles, Engine::Tetopath];

    /// Cycles is turned off as a Preview engine for now (the maintainer,
    /// 2026-12-04): tetopath is the only choice while it is the main
    /// renderer. A build without tetopath falls back to Cycles anyway (see
    /// [`Engine::offered`]), so the Preview still works there. The variant
    /// and its render path stay so turning Cycles back on is one line.
    const CYCLES_PREVIEW: bool = false;

    fn label(self) -> &'static str {
        match self {
            Engine::Cycles => "Cycles",
            Engine::Tetopath => "tetopath",
        }
    }

    /// The engine the Preview opens with: tetopath where the build has it,
    /// the kept Cycles path otherwise (feature-off and release builds).
    fn default_engine() -> Self {
        if Self::Tetopath.available() {
            Self::Tetopath
        } else {
            Self::Cycles
        }
    }

    /// Whether the engine is offered in the Preview's engine picker. Cycles
    /// comes back when tetopath is not in the build, so a feature-off build
    /// keeps a working Preview. tetopath stays listed while unavailable so
    /// the picker can grey it out and say "not in this build".
    fn offered(self) -> bool {
        match self {
            Engine::Cycles => Self::CYCLES_PREVIEW || !Self::Tetopath.available(),
            Engine::Tetopath => true,
        }
    }

    /// Whether this build can render with the engine.
    fn available(self) -> bool {
        match self {
            Engine::Cycles => operandi_cycles::available(),
            Engine::Tetopath => operandi_tetopath::LiveSession::available(),
        }
    }
}

/// What the render thread sends back.
enum Message {
    /// The coarse pass, to show while the full pass renders.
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
}

struct Job {
    control: Arc<RenderControl>,
    rx: mpsc::Receiver<Message>,
    /// The full-size pass has begun (the coarse picture arrived).
    full: bool,
    seen: u64,
}

/// The picture shown: linear RGBA, top row first.
struct Picture {
    width: u32,
    height: u32,
    rgba: Vec<f32>,
    /// Coarse pixels are drawn as big squares (nearest filtering).
    coarse: bool,
    /// The Render Output AOVs tetopath returned with the final film (Q2);
    /// empty for a coarse or in-progress picture and for the other engines.
    passes: Vec<(operandi_cycles::Pass, Vec<f32>)>,
}

/// Lock: what the picture keeps while locked.
#[derive(Clone, Copy)]
struct Locked {
    view: operandi_cycles::View,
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
    /// Which renderer draws the picture (the maintainer chose tetopath as a
    /// permanent second engine, docs/additions/TRACKER.md).
    engine: Engine,
    /// The last tetopath translation report's summary, for the warning badge.
    note: Option<String>,
    /// Every entry of the last tetopath report, for the capabilities panel.
    report: Option<Vec<String>>,
    /// tetopath's last denoise line (W7): the filter that ran, or its named
    /// fallback. The status bar shows it; cleared when a render restarts.
    denoise: Option<String>,
    /// The capabilities panel is open.
    capabilities_open: bool,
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
    /// A final render paused the preview; resume it when that ends.
    pub(crate) held_for_final: bool,
    /// Shift+wheel image zoom (picture pixels to screen pixels), `None` =
    /// fit; and the image pan in points.
    image_zoom: Option<f32>,
    image_pan: Vec2,
    settings_open: bool,
    /// The Kernel palette is open (tetopath's ray budgets and GI clamp).
    kernel_open: bool,
    /// The drag gesture that folds the Kernel palette's values into one undo
    /// step (RI-04), like the Render item's own rows.
    kernel_gesture: Option<u64>,
    /// Where the picture went last frame, in points (for tests and picks).
    pub(crate) picture_rect: Rect,
    /// The picture area's size in device pixels last frame.
    area_pixels: [u32; 2],
    pub(crate) error: Option<String>,
    /// Bring the window to the front on the next frame.
    focus: bool,
    /// Start rendering once the window has drawn (OPERANDI_QA_PREVIEW).
    pub(crate) autostart: bool,
    renderer: PreviewRenderer,
    /// Drawing with a kit's live renderer instead of Cycles (preview_kit.rs).
    kit: Option<KitPreview>,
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
            capabilities_open: false,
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
            held_for_final: false,
            image_zoom: None,
            image_pan: Vec2::ZERO,
            settings_open: false,
            kernel_open: false,
            kernel_gesture: None,
            picture_rect: Rect::NOTHING,
            area_pixels: [640, 400],
            error: None,
            focus: false,
            autostart: false,
            // One Cycles kept while the Preview is open: a restart only
            // rebuilds what changed (operandi_cycles::Session).
            renderer: operandi_cycles::render_kept,
            kit: None,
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
        if let Some(kit) = &self.kit {
            return kit.status();
        }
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

    /// The kit renderer the Preview draws with, if not Cycles.
    pub(crate) fn kit_label(&self) -> Option<&str> {
        self.kit.as_ref().map(KitPreview::label)
    }

    /// The live session's folder (tests).
    #[cfg(test)]
    pub(crate) fn kit_folder(&self) -> Option<std::path::PathBuf> {
        self.kit.as_ref().map(KitPreview::folder)
    }

    /// The live session's builder has sent its scene (tests).
    #[cfg(test)]
    pub(crate) fn kit_scene_sent(&self) -> bool {
        self.kit.as_ref().is_some_and(KitPreview::scene_sent)
    }

    /// The picture's top-left pixel, linear RGBA (tests).
    #[cfg(test)]
    pub(crate) fn first_pixel(&self) -> Option<[f32; 4]> {
        let p = self.picture.as_ref()?;
        p.rgba.first_chunk::<4>().copied()
    }

    fn mark_saved(&mut self) {
        self.saved_changed = Some(Instant::now());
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
    view: operandi_cycles::View,
    /// Picture width / height of the camera's render frame.
    aspect: f64,
    /// The camera item; `None` for the viewport-camera fallback.
    camera: Option<u64>,
}

/// An orbit camera placed at `view`, aimed `distance` ahead.
fn orbit_from(view: &operandi_cycles::View, distance: f64) -> Camera {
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
fn view_through(base: operandi_cycles::View, camera: &Camera) -> operandi_cycles::View {
    let (position, right, up, forward) = camera.basis();
    operandi_cycles::View {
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

/// The Preview's note when the scene renders with a kit's renderer that
/// can't draw live (no `live = true`): the Preview keeps using Cycles.
pub(crate) fn preview_kit_note(scene: &operandi_core::Scene) -> Option<String> {
    let id = &scene.render.renderer;
    let no_note =
        operandi_core::kit_render::is_built_in(id) || preview_kit::live_renderer(scene).is_some();
    (!no_note).then(|| {
        format!(
            "Preview uses Cycles; {} previews come in a later update.",
            operandi_core::kit_render::label_of(id)
        )
    })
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

    /// F9 / Render button: start a final render, or, while one runs, bring
    /// the Render window to the front.
    pub(crate) fn render_key(&mut self) {
        if self.render.busy() {
            self.render.open = true;
            self.render.focus = true;
        } else {
            self.begin_render(self.render.pixels_per_point, false);
        }
    }

    /// Closing the Preview stops its render and lets go of the picture.
    pub(crate) fn close_preview(&mut self) {
        let p = &mut self.preview;
        p.drop_job();
        p.kit = None;
        // Let go of the kept renderer once the cancelled render is out of
        // it, off the UI thread (that can take a moment).
        std::thread::spawn(operandi_cycles::release_kept);
        p.open = false;
        p.picture = None;
        p.texture = None;
        p.request = None;
        p.note = None;
        p.report = None;
        p.denoise = None;
        p.capabilities_open = false;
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
        p.last_scene = None;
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
        if let Some(kit) = &mut p.kit
            && kit.status() == Status::Rendering
        {
            kit.pause();
            p.elapsed.stop(Instant::now());
            p.held_for_final = true;
        }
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
        if let Some(view) = id.and_then(|id| operandi_cycles::camera_view(scene, id, aspect)) {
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

    /// What the preview should render now, from the window, the options
    /// and the scene.
    pub(crate) fn preview_request(&self) -> Option<Request> {
        let p = &self.preview;
        // Plan of record §5.1: tetopath looks through a scene camera or
        // shows nothing. The viewport-camera fallback is a Cycles
        // convenience, not a scene-camera render. A live kit renderer draws
        // from the viewport camera itself (restart_preview hands it the
        // request), so the tetopath gate doesn't apply to it.
        if p.engine == Engine::Tetopath
            && preview_kit::live_renderer(&self.editor.scene).is_none()
            && !self.preview_has_scene_camera()
        {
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
        Some(Request {
            width,
            height,
            view,
            camera: p.locked.as_ref().map_or(base.camera, |l| l.camera),
            // RI-P01/P02: the Render item's Convergence Target and Max
            // Render Time.
            samples: self.editor.scene.render.preview_samples(p.saved.samples),
            threshold: p.saved.threshold,
            denoise: p.saved.denoise,
            denoise_metalfx: p.saved.denoise_metalfx,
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
        self.preview.applied_serial = self.preview.scene_serial;
        let engine = self.preview.engine;
        let Some(request) = self.preview_request() else {
            self.preview.error = Some(match engine {
                Engine::Tetopath => "tetopath live preview needs a scene camera".into(),
                Engine::Cycles => "Nothing to look through: no camera and no view".into(),
            });
            return;
        };
        self.preview.request = Some(request.clone());
        self.preview.finished = false;
        self.preview.stale = false;
        self.preview.elapsed.reset();
        self.preview.error = None;
        if self.render.busy() {
            // A final render runs: start once it ends.
            self.preview.stale = true;
            self.preview.held_for_final = true;
            return;
        }
        if let Some(renderer) = preview_kit::live_renderer(&self.editor.scene) {
            self.push_kit_preview(&request, renderer);
            return;
        }
        self.preview.kit = None;
        let scene = preview::filtered_scene(
            &self
                .editor
                .evaluated(operandi_core::evaluate::Purpose::Final),
            &self.preview.options,
        );
        let control = Arc::new(RenderControl::default());
        let (tx, rx) = mpsc::channel();
        let renderer = self.preview.renderer;
        let thread_control = Arc::clone(&control);
        let spawned = std::thread::Builder::new()
            .name(if engine == Engine::Tetopath {
                "tetopath-preview".into()
            } else {
                "cycles-preview".into()
            })
            .spawn(move || {
                let meshes =
                    match operandi_cycles::scene_meshes_at(&scene, request.render_subdivision) {
                        Ok(m) => m,
                        Err(e) => {
                            let _ = tx.send(Message::Done(Err(e)));
                            return;
                        }
                    };
                if engine == Engine::Tetopath {
                    // M1: progressive linear frames from the same packet
                    // Cycles renders. The Preview owns exposure and display.
                    // The scene's Render Outputs ride along so the packet can
                    // ask for the AOVs tetopath can produce (Q2).
                    let settings = request.tetopath_settings(&scene);
                    let backend = tetopath_backend();
                    let mut send_note = |report: &operandi_tetopath::packet::Report| {
                        // Always send, even when empty: a new render must
                        // clear the previous scene's warnings.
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
                    let mut send_status = |status: &operandi_tetopath::Status| {
                        if !status.denoise.is_empty() {
                            let _ = tx.send(Message::Denoise(status.denoise.clone()));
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
                    return;
                }
                // Render fix F6: no polygons still shows the environment.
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
                let result = renderer(&meshes, &request.settings(&scene), None, &thread_control);
                let _ = tx.send(Message::Done(result));
            });
        match spawned {
            Ok(_) => {
                self.preview.job = Some(Job {
                    control,
                    rx,
                    full: false,
                    seen: 0,
                });
                self.preview.elapsed.run(Instant::now());
            }
            Err(e) => self.preview.error = Some(e.to_string()),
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
                if let Some(kit) = &mut self.preview.kit {
                    kit.pause();
                }
                self.preview.held_for_final = false;
                self.preview.elapsed.stop(Instant::now());
            }
            StatusClick::Resume => {
                let carry_on = !self.preview.stale && self.preview.job.is_some();
                if self.preview.kit.is_some() && !self.preview.stale && !self.render.busy() {
                    self.resume_kit_preview();
                } else if carry_on && !self.render.busy() {
                    if let Some(job) = &self.preview.job {
                        job.control.resume();
                    }
                    self.preview.elapsed.run(Instant::now());
                } else {
                    self.restart_preview();
                }
            }
            StatusClick::Restart => {
                // A kit renderer that finished draws again only from a new
                // session.
                self.preview.kit = None;
                self.restart_preview();
            }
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
        // Scene changes.
        if self
            .preview
            .last_check
            .is_none_or(|t| now.duration_since(t) >= SCENE_CHECK)
        {
            self.preview.last_check = Some(now);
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

    fn take_preview_pictures(&mut self, ctx: &egui::Context, now: Instant) {
        if self.preview.kit.is_some() {
            self.take_kit_pictures(ctx, now);
            return;
        }
        let p = &mut self.preview;
        let Some(job) = &mut p.job else {
            return;
        };
        // In-progress pictures of the full pass.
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
                    p.note = (!summary.is_empty()).then_some(summary);
                    p.report = Some(entries);
                }
                Ok(Message::Denoise(text)) => p.denoise = Some(text),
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
                    // linear RGBA, so they are not a coarse pass. Its engine
                    // never fills RenderControl's Cycles preview slot, so
                    // keep `seen` at 0 for `preview_since`.
                    job.full = true;
                    job.seen = 0;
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
                    p.error = Some("The preview render stopped".into());
                    p.job = None;
                    p.elapsed.stop(now);
                    return;
                }
            }
        }
    }

    /// Bring the kit renderer's session to `request` (starting it, or a new
    /// one when the renderer changed or its helper stopped) and carry on.
    fn push_kit_preview(&mut self, request: &Request, renderer: KitRenderer) {
        let p = &mut self.preview;
        if p.kit
            .as_ref()
            .is_some_and(|k| k.renderer_id() != renderer.id || k.stopped().is_some())
        {
            p.kit = None;
        }
        if p.kit.is_none() {
            match KitPreview::start(renderer) {
                Ok(kit) => p.kit = Some(kit),
                Err(e) => {
                    p.error = Some(e);
                    return;
                }
            }
        }
        p.error = None;
        let (options, editor) = (p.options, &self.editor);
        if let Some(kit) = &mut p.kit {
            kit.push(request, || {
                preview::filtered_scene(
                    &editor.evaluated(operandi_core::evaluate::Purpose::Final),
                    &options,
                )
            });
        }
        p.elapsed.run(Instant::now());
    }

    /// Resume a paused kit preview where it was.
    fn resume_kit_preview(&mut self) {
        match (
            self.preview.request.clone(),
            preview_kit::live_renderer(&self.editor.scene),
        ) {
            (Some(request), Some(renderer)) => self.push_kit_preview(&request, renderer),
            _ => self.restart_preview(),
        }
    }

    /// Take in the kit renderer's newest picture; time runs while it draws.
    fn take_kit_pictures(&mut self, ctx: &egui::Context, now: Instant) {
        let p = &mut self.preview;
        let Some(kit) = &mut p.kit else {
            return;
        };
        let polled = kit.poll();
        let status = kit.status();
        if let Some(picture) = polled.picture {
            p.picture = Some(Picture {
                width: picture.width,
                height: picture.height,
                rgba: picture.rgba,
                coarse: false,
                passes: Vec::new(),
            });
            p.texture_stale = true;
        }
        if let Some(why) = polled.stopped {
            p.error = Some(why);
        }
        p.finished = status == Status::Finished;
        if status == Status::Rendering {
            // Pictures come in on their own.
            ctx.request_repaint_after(Duration::from_millis(16));
        } else {
            p.elapsed.stop(now);
        }
    }

    /// The Preview window: its own OS window (see native::install).
    pub(crate) fn preview_window(&mut self, ctx: &egui::Context) {
        if !self.preview.open {
            return;
        }
        // Shown in a viewport zone instead (window_pie.rs): never both.
        if self.registry_panel_open(crate::panel_registry::PanelKind::Preview) {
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
            // The Kernel palette only exists for tetopath; leaving tetopath
            // closes it.
            if self.preview.kernel_open {
                if self.preview.engine == Engine::Tetopath {
                    self.preview_kernel_window(ctx);
                } else {
                    self.preview.kernel_open = false;
                }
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
            if !operandi_cycles::available() {
                ui.label("This build has no Cycles renderer");
                return;
            }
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
        if self.preview.engine == Engine::Tetopath {
            ui.label(
                RichText::new("tetopath Kernel")
                    .strong()
                    .color(crate::theme::orange()),
            );
            ui.label(RichText::new("The Render item's ray and clamp values").small());
            self.kernel_rows(ui);
        } else {
            ui.label(RichText::new("Kernel controls appear with the tetopath engine.").small());
        }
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

    fn engine_control(&mut self, ui: &mut Ui) {
        let engine = self.preview.engine;
        egui::ComboBox::from_id_salt("preview-engine")
            .selected_text(format!("Engine: {}", engine.label()))
            .width(130.)
            .show_ui(ui, |ui| {
                for choice in Engine::ALL {
                    if !choice.offered() {
                        continue;
                    }
                    let available = choice.available();
                    let text = if available {
                        choice.label().to_string()
                    } else {
                        format!("{} (not in this build)", choice.label())
                    };
                    let why = crate::unavailable::unless(
                        available,
                        match choice {
                            Engine::Cycles => {
                                "This build of Operandi doesn't include the Cycles renderer."
                            }
                            Engine::Tetopath => operandi_tetopath::NOT_INCLUDED,
                        },
                    );
                    if ui
                        .gated(why, egui::Button::selectable(engine == choice, text))
                        .clicked()
                        && engine != choice
                    {
                        self.preview.engine = choice;
                        self.preview.capabilities_open = false;
                        // The popover can change the engine while the
                        // Preview is closed; don't render into nothing.
                        if self.preview.open {
                            self.restart_preview();
                        }
                    }
                }
            });
        // Both engines have a capability badge: tetopath reports its own
        // translation gaps, while Cycles has no report and only the item
        // kinds it cannot draw (the SDF item today).
        let shown = self.preview.engine;
        let caveats = match shown {
            Engine::Tetopath => self.preview.report.clone().unwrap_or_default(),
            Engine::Cycles => cycles_caveats(&self.editor.scene),
        };
        let count = caveats.len();
        let text = if count > 0 {
            format!("⚠ {count}")
        } else {
            "Capabilities".to_string()
        };
        let hover = match shown {
            Engine::Tetopath => self
                .preview
                .note
                .clone()
                .unwrap_or_else(|| "Engine capabilities and unsupported features".to_string()),
            Engine::Cycles => caveats
                .first()
                .cloned()
                .unwrap_or_else(|| "Engine capabilities and unsupported features".to_string()),
        };
        if ui.button(text).on_hover_text(hover).clicked() {
            // The capabilities window lives in the Preview window.
            self.open_preview();
            self.preview.capabilities_open = true;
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

    fn exposure_control(&mut self, ui: &mut Ui) {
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
            "Display exposure in stops (EV): +1 doubles the light. Applies to both engines without re-rendering",
        );
    }

    /// tetopath's kernel rows the scene already stores. Cycles changes too:
    /// there is one Render item, not a second copy of these values (RI-04).
    /// The button toggles a floating palette like Preview Settings and Engine
    /// Capabilities, not a popup.
    fn kernel_control(&mut self, ui: &mut Ui) {
        if self.preview.engine != Engine::Tetopath {
            return;
        }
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
                "tetopath renders at this multiple of the picture size and box-resolves back down; trades render time for antialiasing (Cycles renders at 1×)",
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
        ui.label(
            RichText::new("Depth and clamp also drive Cycles: one Render item, one undo step")
                .small(),
        );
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
        if self.preview.engine == Engine::Tetopath {
            if ui.button("Capabilities…").clicked() {
                self.preview.capabilities_open = true;
                ui.close();
            }
            ui.separator();
        }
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
        // Light paths: Cycles' own; a kit renderer has its own settings.
        let cycles_only =
            crate::unavailable::unless(self.preview.kit.is_none(), preview_kit::CYCLES_ONLY);
        let o = &mut self.preview.options;
        ui.gated_ui(cycles_only, |ui| {
            ui.checkbox(&mut o.light_paths.shadows, "Shadows");
            ui.checkbox(&mut o.light_paths.diffuse, "Global Illumination");
            ui.checkbox(&mut o.light_paths.glossy, "Reflections");
            ui.checkbox(&mut o.light_paths.transmission, "Refractions");
        });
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
        ui.separator();
        let threads = &mut self.preview.options.threads;
        ui.gated_ui(cycles_only, |ui| {
            ui.radio_value(threads, Threads::Multiple, "Use Multiple Threads")
                .on_hover_text("Every core but one");
            ui.radio_value(threads, Threads::All, "Use All Threads");
        });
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
                crate::unavailable::unless(
                    operandi_cycles::available() && !self.render.busy(),
                    if !operandi_cycles::available() {
                        "This build has no Cycles renderer"
                    } else {
                        "A render is already running"
                    },
                ),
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
        let (still_open, _) = self.palette_window(
            ctx,
            "preview-settings",
            "Preview Settings",
            [330., 440.],
            None,
            |app, ui| {
                // A kit renderer's own settings are the Render item's.
                let cycles_only =
                    crate::unavailable::unless(app.preview.kit.is_none(), preview_kit::CYCLES_ONLY);
                let s = &mut app.preview.saved;
                let d = crate::preview::Saved::default();
                use crate::form::{Unit, rows};
                ui.set_width(300.);
                rows::scope(ui, "preview-settings", |ui| {
                    ui.gated_ui(cycles_only, |ui| {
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
                        rows::check_d(
                            ui,
                            "Denoise",
                            &mut s.denoise,
                            d.denoise,
                            "Clean up the picture's noise once it settles",
                        );
                    });
                    rows::check_d(
                        ui,
                        "Show Viewport Controls",
                        &mut s.show_controls,
                        d.show_controls,
                        "Show the view's header buttons over the Preview",
                    );
                    if rows::check_d(
                        ui,
                        "MetalFX Denoise",
                        &mut s.denoise_metalfx,
                        d.denoise_metalfx,
                        "Use MetalFX temporal denoise instead of the engine's own filter (opt-in; macOS 26 and an M3 or newer; falls back with a named status when unavailable)",
                    )
                    .changed()
                        && s.denoise_metalfx
                    {
                        // Asking for MetalFX turns the denoise step on.
                        s.denoise = true;
                    }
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
                ui.label(RichText::new("Cycles").strong());
                ui.label(
                    "The Preview's ray-traced engine. Item kinds it cannot draw are listed \
                     here rather than leaving the picture silently incomplete.",
                );
                ui.add_space(4.);
                let caveats = cycles_caveats(&app.editor.scene);
                if caveats.is_empty() {
                    ui.label("Every item in this scene is drawn.");
                } else {
                    for entry in &caveats {
                        ui.label(format!("• {entry}"));
                    }
                }
                ui.add_space(6.);
                ui.separator();
                ui.add_space(6.);
                ui.label(
                    RichText::new("tetopath")
                        .strong()
                        .color(crate::theme::orange()),
                );
                ui.label(
                    "Draws the same scene description Cycles gets. Anything below is \
                     approximated by a fallback or left out, never silently.",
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

    fn preview_status_bar(&mut self, ui: &mut Ui, rect: Rect) {
        let painter = ui.painter_at(rect);
        painter.rect_filled(rect, 0., Color32::from_gray(24));
        let status = self.preview.status();
        let (done, total) = self.preview.samples();
        let left = match (&self.preview.error, self.preview.kit_label()) {
            (Some(e), _) => e.clone(),
            // A kit renderer counts no samples Operandi can see.
            (None, Some(label)) => format!("{} · {label}", status.label()),
            (None, None) => preview::status_text(status, done, total),
        };
        // Renderer kits slice A: the Preview stays Cycles.
        let left = match preview_kit_note(&self.editor.scene) {
            Some(note) => format!("{left} · {note}"),
            None => left,
        };
        // W7: tetopath names the filter that actually denoised, including a
        // named fallback; Cycles has no such status line.
        let left = match (
            self.preview.engine,
            preview::denoise_note(self.preview.denoise.as_deref()),
        ) {
            (Engine::Tetopath, Some(note)) => format!("{left} · denoise: {note}"),
            _ => left,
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
        if total > 0 && self.preview.kit.is_none() {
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

    /// Top bar, right of Work Plane: Render (F9), then Preview (F8), styled
    /// like the other top-bar buttons.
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
        // Both buttons take the width their icon, label and hint need, even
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
        let preview = ui
            .add(
                crate::icons::button(ui, crate::icons::Icon::Sphere, "Preview")
                    .wrap_mode(egui::TextWrapMode::Extend),
            )
            .on_hover_text(format!("Preview{}", self.shortcut_hint("Preview")));
        if preview.clicked() {
            self.open_preview();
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
    use operandi_cycles::Region;

    /// Stands in for Cycles: a flat picture of the asked size; with more
    /// than one sample it waits to be cancelled (or finished) when
    /// `SLOW` is set, so tests can watch a running preview.
    fn fake(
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
        operandi_cycles::paste_region(&mut rgba, s.width, Region::whole(s.width, s.height), &[]);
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
        // The product Preview offers tetopath only; these tests drive the
        // kept Cycles renderer through `fake`, so pin the engine to Cycles.
        a.preview.engine = Engine::Cycles;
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
    fn opens_paused_then_renders_coarse_then_finishes() {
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

    /// The real thing: Cycles renders the coarse pass, then the full pass
    /// to its (small) sample target. `--features cycles` only.
    #[cfg(feature = "cycles")]
    #[test]
    fn cycles_renders_the_preview() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let (mut a, ctx) = app();
        a.preview.set_renderer(operandi_cycles::render_live);
        a.preview.saved.samples = 8;
        a.preview.area_pixels = [96, 64];
        a.open_preview();
        a.preview_status_click();
        for _ in 0..3000 {
            a.poll_preview(&ctx);
            if a.preview.status() == Status::Finished || a.preview.error.is_some() {
                break;
            }
            std::thread::sleep(Duration::from_millis(10));
        }
        assert_eq!(a.preview.error, None);
        assert_eq!(a.preview.status(), Status::Finished);
        let p = a.preview.picture.as_ref().unwrap();
        assert!(!p.coarse && p.rgba.iter().all(|v| v.is_finite()));
        assert!(p.rgba.iter().any(|&v| v > 0.0));
        a.close_preview();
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
        assert_eq!(job.seen, 0, "tetopath does not fill Cycles' preview slot");
        assert_eq!(a.preview.status(), Status::Rendering);
    }

    /// Where the build has tetopath, the Preview offers it only for now; the
    /// test helper above pins Cycles because it drives the kept Cycles
    /// renderer.
    #[test]
    fn tetopath_is_the_default_and_only_offered_preview_engine() {
        if !Engine::Tetopath.available() {
            return; // feature-off build: the fallback test below covers it
        }
        let offered: Vec<Engine> = Engine::ALL.into_iter().filter(|e| e.offered()).collect();
        assert_eq!(offered, [Engine::Tetopath]);
        assert_eq!(PreviewState::default().engine, Engine::Tetopath);
        assert!(Engine::Tetopath.offered());
        assert!(!Engine::Cycles.offered());
    }

    /// P3: a build without tetopath falls back to Cycles, so the Preview
    /// still renders in feature-off and release builds instead of opening on
    /// an engine that isn't there.
    #[test]
    fn cycles_is_the_preview_fallback_when_tetopath_is_not_in_the_build() {
        if Engine::Tetopath.available() {
            return; // tetopath build: the test above covers it
        }
        let offered: Vec<Engine> = Engine::ALL.into_iter().filter(|e| e.offered()).collect();
        assert_eq!(offered, [Engine::Cycles, Engine::Tetopath]);
        assert_eq!(PreviewState::default().engine, Engine::Cycles);
        assert!(Engine::Cycles.offered());
        assert!(
            Engine::Tetopath.offered(),
            "still listed as not in this build"
        );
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

    /// Cycles has no translation report, so the capability panel names the
    /// item kinds it cannot draw from the scene itself: SDF items today.
    #[test]
    fn cycles_capabilities_name_the_sdf_item_it_cannot_draw() {
        let (mut a, _ctx) = app();
        assert!(cycles_caveats(&a.editor.scene).is_empty());
        a.editor
            .dispatch(Command::AddItem(
                operandi_core::item_list::AddItemKind::Mandelbulb,
            ))
            .expect("add a Mandelbulb");
        let id = a.editor.scene.selection.item.expect("the bulb is selected");
        let caveats = cycles_caveats(&a.editor.scene);
        assert_eq!(caveats.len(), 1, "{caveats:?}");
        assert!(
            caveats[0].contains("SDF item") && caveats[0].contains("Cycles"),
            "{caveats:?}"
        );
        // A hidden item is not in the picture, so it is not a caveat.
        a.editor.dispatch(Command::Visibility(id)).expect("hide it");
        assert!(cycles_caveats(&a.editor.scene).is_empty());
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
        click_at(&mut a, &ctx, size, pos2(size.x * 0.4, size.y * 0.6));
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
