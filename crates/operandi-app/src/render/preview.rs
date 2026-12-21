//! Preview window state (RP-*): what the progressive tetopath preview renders
//! and how its controls behave, kept free of egui windows so it can be
//! tested on its own. The window itself is in preview_ui.rs.
//!
//! Every pick here is provisional (docs/SPECIFICATION_QUESTIONS.md RP-Q1..).
use eframe::egui::{Rect, Vec2};
use operandi_render::LightPaths;
use serde::{Deserialize, Serialize};
use std::path::Path;
use std::time::{Duration, Instant};

/// RP-Q3: the sample target a preview refines to.
pub const DEFAULT_SAMPLES: u32 = 256;
/// Phase C2: the quick generation a playing timeline gets. Each posed frame
/// restarts the film, so 16 samples is a compromise: enough to read the
/// shape, little enough to finish between playhead steps.
pub const DEFAULT_PLAYBACK_SAMPLES: u32 = 16;
/// The quickest a playback follow restarts the render. A warm Metal
/// generation shows its first frame in about 30 ms, so 80 ms is roughly
/// twelve poses a second: enough for a slow breath, and never a busy loop.
pub const PLAYBACK_INTERVAL: Duration = Duration::from_millis(80);
/// RP-Q3: adaptive sampling noise threshold.
pub const DEFAULT_THRESHOLD: f32 = 0.05;
/// The Preview's own adaptive minimum; matches the Render item's default
/// (`operandi_core`'s `DEFAULT_ADAPTIVE_MIN_SAMPLES`, 16), so opening the
/// Preview on the Normal preset changes nothing until asked.
pub const DEFAULT_ADAPTIVE_MIN_SAMPLES: u32 = 16;
/// The coarse first pass: this many times fewer pixels across, one sample.
/// Only the lifecycle test stand-in makes a coarse pass; tetopath's frames
/// already arrive at full size.
#[cfg(test)]
pub const COARSE_DIVIDER: u32 = 8;
/// Shift+wheel image zoom steps (RP-Q7).
pub const ZOOM_STEPS: [f32; 5] = [0.25, 0.5, 1.0, 2.0, 4.0];

/// The Status button and status bar text.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Status {
    Paused,
    Rendering,
    Finished,
}

impl Status {
    pub fn label(self) -> &'static str {
        match self {
            Status::Paused => "Paused",
            Status::Rendering => "Rendering",
            Status::Finished => "Finished",
        }
    }

    /// What clicking the Status button does in this state.
    pub fn click(self) -> StatusClick {
        match self {
            Status::Rendering => StatusClick::Pause,
            Status::Paused => StatusClick::Resume,
            Status::Finished => StatusClick::Restart,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum StatusClick {
    /// Hold the render; samples are kept.
    Pause,
    /// Carry on from the samples already rendered (or start, if none).
    Resume,
    /// Throw the picture away and start again from coarse.
    Restart,
}

/// The Live Render strip's Quality presets. They set the Preview's own
/// sampling stop (samples and the adaptive noise threshold) and nothing
/// else: a final still keeps the Render item's values.
///
/// The numbers are provisional and tuned for the live view: Draft trades
/// noise for a quick scene check, Normal is the Preview's default, Extended
/// settles most noise-driven restarts, and High is for judging a still
/// before committing to F9.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Quality {
    Draft,
    Normal,
    Extended,
    High,
}

impl Quality {
    pub const ALL: [Self; 4] = [Self::Draft, Self::Normal, Self::Extended, Self::High];

    pub fn label(self) -> &'static str {
        match self {
            Self::Draft => "Draft",
            Self::Normal => "Normal",
            Self::Extended => "Extended",
            Self::High => "High",
        }
    }

    /// Samples per pixel, the adaptive noise threshold (0 turns the gate
    /// off; the preview then runs to the sample count) and the adaptive
    /// minimum samples.
    pub fn values(self) -> (u32, f32, u32) {
        match self {
            Self::Draft => (32, 0.15, 8),
            Self::Normal => (
                DEFAULT_SAMPLES,
                DEFAULT_THRESHOLD,
                DEFAULT_ADAPTIVE_MIN_SAMPLES,
            ),
            Self::Extended => (1024, 0.02, 32),
            Self::High => (4096, 0.005, 64),
        }
    }

    /// The preset these settings are, or `None` for a hand-tuned set.
    pub fn of(samples: u32, threshold: f32, adaptive_min_samples: u32) -> Option<Self> {
        Self::ALL.into_iter().find(|q| {
            let (s, t, a) = q.values();
            s == samples && (t - threshold).abs() < f32::EPSILON && a == adaptive_min_samples
        })
    }

    pub fn of_saved(saved: &Saved) -> Option<Self> {
        Self::of(saved.samples, saved.threshold, saved.adaptive_min_samples)
    }

    pub fn apply(self, saved: &mut Saved) {
        let (samples, threshold, adaptive_min_samples) = self.values();
        saved.samples = samples;
        saved.threshold = threshold;
        saved.adaptive_min_samples = adaptive_min_samples;
    }
}

/// The status bar's left text.
pub fn status_text(status: Status, samples_done: u32, samples_total: u32) -> String {
    match status {
        Status::Rendering => format!(
            "Rendering – {} / {} samples",
            samples_done.min(samples_total),
            samples_total
        ),
        other => other.label().to_string(),
    }
}

/// The denoise line for the status bar (W7): the engine's own words for the
/// filter that ran, or its named fallback. `None` when nothing ran or before
/// the first status arrives.
pub fn denoise_note(status: Option<&str>) -> Option<&str> {
    status
        .map(str::trim)
        .filter(|s| !s.is_empty() && *s != "off")
}

/// The fog line for the status bar (PC4): tetopath's own words for the last
/// depth-fog result. A missing depth guide is named by tetopath itself
/// ("identity (depth guide unavailable)"), never silent; `None` when fog
/// is off or before the first status arrives.
pub fn fog_note(status: Option<&str>) -> Option<&str> {
    status
        .map(str::trim)
        .filter(|s| !s.is_empty() && *s != "off")
}

/// The light-vote line for the status bar (S1): tetopath's summary of
/// the finished generation's vote statistics. `None` for uniform
/// sampling, below the vote threshold, or before a generation finishes.
pub fn light_votes_note(status: Option<&str>) -> Option<&str> {
    status.map(str::trim).filter(|s| !s.is_empty())
}

/// Elapsed render time: counts only while rendering, freezes while paused
/// or finished, starts over on a restart.
#[derive(Clone, Copy, Debug, Default)]
pub struct Elapsed {
    banked: Duration,
    since: Option<Instant>,
}

impl Elapsed {
    pub fn run(&mut self, now: Instant) {
        if self.since.is_none() {
            self.since = Some(now);
        }
    }
    pub fn stop(&mut self, now: Instant) {
        if let Some(since) = self.since.take() {
            self.banked += now.saturating_duration_since(since);
        }
    }
    pub fn reset(&mut self) {
        *self = Self::default();
    }
    pub fn running(&self) -> bool {
        self.since.is_some()
    }
    pub fn at(&self, now: Instant) -> Duration {
        self.banked
            + self
                .since
                .map_or(Duration::ZERO, |s| now.saturating_duration_since(s))
    }
}

/// HH:MM:SS for the status bar.
pub fn hms(d: Duration) -> String {
    let s = d.as_secs();
    format!("{:02}:{:02}:{:02}", s / 3600, (s / 60) % 60, s % 60)
}

/// The picture's place in `area`: the largest rectangle of `aspect`
/// (width / height) that fits, centred; the rest is black bars.
pub fn letterbox(area: Rect, aspect: f32) -> Rect {
    let aspect = if aspect.is_finite() && aspect > 0.0 {
        aspect
    } else {
        1.0
    };
    let (w, h) = (area.width().max(0.0), area.height().max(0.0));
    let size = if w / h.max(1e-6) > aspect {
        Vec2::new(h * aspect, h)
    } else {
        Vec2::new(w, w / aspect)
    };
    Rect::from_center_size(area.center(), size)
}

/// The next Shift+wheel zoom from `current` (the picture's on-screen scale
/// against its pixels): the nearest step above (in) or below (out).
pub fn zoom_step(current: f32, zoom_in: bool) -> f32 {
    if zoom_in {
        ZOOM_STEPS
            .iter()
            .copied()
            .find(|&z| z > current * 1.001)
            .unwrap_or(ZOOM_STEPS[ZOOM_STEPS.len() - 1])
    } else {
        ZOOM_STEPS
            .iter()
            .rev()
            .copied()
            .find(|&z| z < current * 0.999)
            .unwrap_or(ZOOM_STEPS[0])
    }
}

/// Effect popup (RP-Q5).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Effect {
    Shading,
    FinalColour,
    Alpha,
}

impl Effect {
    pub const ALL: [Effect; 3] = [Effect::Shading, Effect::FinalColour, Effect::Alpha];
    pub fn label(self) -> &'static str {
        match self {
            Effect::Shading => "(Shading)",
            Effect::FinalColour => "Final Colour",
            Effect::Alpha => "Alpha",
        }
    }
}

/// LUT popup: how linear pixels become screen (and saved PNG/JPEG) pixels.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Lut {
    Srgb,
    /// Narkowicz's ACES fit. tetopath's `display = ACES` uses the same
    /// curve, so a picture looks the same from either engine.
    Aces,
    Linear,
}

impl Lut {
    pub fn label(self) -> &'static str {
        match self {
            Lut::Srgb => "sRGB",
            Lut::Aces => "ACES",
            Lut::Linear => "Linear",
        }
    }
}

/// Shading popup. Both render the same in v1 (RP-Q5).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Shading {
    Full,
    Fast,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Threads {
    /// Every core but one, so the app stays responsive.
    Multiple,
    All,
}

impl Threads {
    /// tetopath's thread count: 0 means every core.
    pub fn count(self, cores: usize) -> u32 {
        match self {
            Threads::Multiple => cores.saturating_sub(1).max(1) as u32,
            Threads::All => 0,
        }
    }
}

/// The Options menu's ticks (RP-Q6). Not saved: a new Preview starts from
/// these defaults.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Options {
    pub final_quality: bool,
    pub full_resolution: bool,
    pub light_paths: LightPaths,
    pub automatic_updates: bool,
    /// Phase C2: while the timeline plays, restart the Preview on each pose
    /// at Playback Samples, so an animated fractal breathes instead of
    /// stepping at the 5 Hz scene check.
    pub follow_playhead: bool,
    pub threads: Threads,
    pub only_selected: bool,
    pub only_visible: bool,
    /// What Final Render Quality replaced, put back when it is turned off.
    before_final: Option<(bool, LightPaths)>,
}

impl Default for Options {
    fn default() -> Self {
        Self {
            final_quality: false,
            full_resolution: false,
            light_paths: LightPaths::default(),
            automatic_updates: true,
            follow_playhead: true,
            threads: Threads::Multiple,
            only_selected: false,
            only_visible: true,
            before_final: None,
        }
    }
}

impl Options {
    /// Final Render Quality: on turns on Full Resolution and every light
    /// path (and render-level subdivision); off puts the earlier ticks back.
    pub fn set_final_quality(&mut self, on: bool) {
        if on == self.final_quality {
            return;
        }
        if on {
            self.before_final = Some((self.full_resolution, self.light_paths));
            self.full_resolution = true;
            self.light_paths = LightPaths::default();
        } else if let Some((full, paths)) = self.before_final.take() {
            self.full_resolution = full;
            self.light_paths = paths;
        }
        self.final_quality = on;
    }

    /// Render-level subdivision only at Final Render Quality.
    pub fn render_subdivision(&self) -> bool {
        self.final_quality
    }
}

/// Preview Settings (the cog), saved per user with the window's place.
#[derive(Clone, Copy, Debug, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct Saved {
    pub version: u8,
    pub samples: u32,
    pub threshold: f32,
    /// The Preview's adaptive minimum samples (tetopath `adaptiveMinSamples`);
    /// the Quality presets set it with the other two.
    pub adaptive_min_samples: u32,
    /// Phase C2: while the timeline plays, the Preview follows the playhead
    /// on a quick generation at this many samples. A Preview setting, not a
    /// scene setting.
    pub playback_samples: u32,
    pub denoise: bool,
    /// Legacy MetalFX opt-in (before PFX-2); kept so old JSON loads.
    /// Replaced by `denoise_method` on load (`Saved::normalized`).
    pub denoise_metalfx: bool,
    /// Which denoiser the Preview's Denoise step asks for (PFX-2):
    /// Auto (engine choice), OIDN, À-trous or MetalFX.
    pub denoise_method: operandi_core::post_effects::DenoiseMethod,
    /// Denoiser knobs, mirroring tetopath's Denoise channels.
    pub denoise_strength: f64,
    pub denoise_quality: operandi_core::post_effects::DenoiseQuality,
    pub denoise_device: operandi_core::post_effects::DenoiseDevice,
    pub denoise_guides: operandi_core::post_effects::DenoiseGuides,
    /// Display exposure in stops (EV): +1 doubles the light. Applied to the
    /// linear film before the LUT, for both engines.
    pub exposure_ev: f32,
    /// W7: ordered dither on the 8-bit picture, to break banding in smooth
    /// gradients. Off by default, like the other display extras.
    pub dither: bool,
    /// Dither amount: 0 = none, 1 = one 8-bit step peak to peak.
    pub dither_strength: f32,
    pub show_controls: bool,
    pub show_status_bar: bool,
    /// Header rows shown (the small triangle at the top right).
    pub show_header: bool,
    /// Window inner size in points.
    pub size: [f32; 2],
    /// Window outer position in points, once known.
    pub position: Option<[f32; 2]>,
}

impl Default for Saved {
    fn default() -> Self {
        Self {
            version: 1,
            samples: DEFAULT_SAMPLES,
            threshold: DEFAULT_THRESHOLD,
            adaptive_min_samples: DEFAULT_ADAPTIVE_MIN_SAMPLES,
            playback_samples: DEFAULT_PLAYBACK_SAMPLES,
            denoise: true,
            denoise_metalfx: false,
            denoise_method: operandi_core::post_effects::DenoiseMethod::Auto,
            denoise_strength: operandi_core::post_effects::DEFAULT_DENOISE_STRENGTH,
            denoise_quality: operandi_core::post_effects::DenoiseQuality::Fast,
            denoise_device: operandi_core::post_effects::DenoiseDevice::Auto,
            denoise_guides: operandi_core::post_effects::DenoiseGuides::Auto,
            exposure_ev: 0.0,
            dither: false,
            dither_strength: 1.0,
            show_controls: true,
            show_status_bar: true,
            show_header: true,
            size: [640., 520.],
            position: None,
        }
    }
}

impl Saved {
    pub fn valid(&self) -> bool {
        self.version == 1
            && (1..=1_000_000).contains(&self.samples)
            && (0.0..=1.0).contains(&self.threshold)
            && (1..=1_000_000).contains(&self.adaptive_min_samples)
            && (1..=1_000_000).contains(&self.playback_samples)
            && self.denoise_strength.is_finite()
            && (0.0..=1.0).contains(&self.denoise_strength)
            && self.exposure_ev.is_finite()
            && (-20.0..=20.0).contains(&self.exposure_ev)
            && self.dither_strength.is_finite()
            && (0.0..=1.0).contains(&self.dither_strength)
            && self
                .size
                .iter()
                .all(|v| v.is_finite() && (100.0..=20_000.0).contains(v))
            && self
                .position
                .is_none_or(|p| p.iter().all(|v| v.is_finite()))
    }
    /// Migrate the old `denoise_metalfx` opt-in to `denoise_method` and
    /// keep the compatibility field in step with the method.
    pub fn normalized(mut self) -> Self {
        use operandi_core::post_effects::DenoiseMethod;
        if self.denoise_metalfx && self.denoise_method == DenoiseMethod::Auto {
            self.denoise_method = DenoiseMethod::MetalFx;
            self.denoise = true;
        }
        self.denoise_metalfx = self.denoise_method == DenoiseMethod::MetalFx;
        self
    }
    /// The Preview's denoise knobs as the shared settings record.
    pub fn denoise_settings(&self) -> operandi_core::post_effects::DenoiseSettings {
        operandi_core::post_effects::DenoiseSettings {
            method: self.denoise_method,
            strength: self.denoise_strength,
            quality: self.denoise_quality,
            device: self.denoise_device,
            guides: self.denoise_guides,
        }
    }
    pub fn load(path: &Path) -> Self {
        std::fs::metadata(path)
            .ok()
            .filter(|m| m.len() <= 4096)
            .and_then(|_| std::fs::read(path).ok())
            .and_then(|bytes| serde_json::from_slice::<Self>(&bytes).ok())
            .map(Self::normalized)
            .filter(Self::valid)
            .unwrap_or_default()
    }
    /// The display dither these settings ask for.
    pub fn display_dither(&self) -> Dither {
        Dither {
            on: self.dither,
            strength: self.dither_strength,
        }
    }
    pub fn save(&self, path: &Path) -> std::io::Result<()> {
        let bytes = serde_json::to_vec_pretty(self).map_err(std::io::Error::other)?;
        if let Some(dir) = path.parent() {
            std::fs::create_dir_all(dir)?;
        }
        let temp = path.with_extension(format!("json.tmp-{}", std::process::id()));
        crate::resource_write::write_bytes(path, &temp, &bytes)
    }
}

/// Everything a preview render depends on except the scene itself. A
/// change restarts the preview.
#[derive(Clone, Debug, PartialEq)]
pub struct Request {
    pub width: u32,
    pub height: u32,
    pub view: operandi_render::View,
    /// The scene camera the view came from; `None` for the viewport camera.
    /// Its film back and Lens Distortion ride on `Settings` for tetopath.
    pub camera: Option<u64>,
    pub samples: u32,
    pub threshold: f32,
    /// The Preview's own adaptive minimum, overriding the Render item's
    /// (tetopath `adaptiveMinSamples`).
    pub adaptive_min_samples: u32,
    pub denoise: bool,
    /// Which denoiser the Preview asks for (PFX-2).
    pub denoise_method: operandi_core::post_effects::DenoiseMethod,
    /// Denoiser knobs (strength/quality/device/guides).
    pub denoise_settings: operandi_core::post_effects::DenoiseSettings,
    /// The Render item's Preview tab Max Render Time, seconds (0 none).
    pub time_limit: f32,
    pub light_paths: LightPaths,
    pub threads: u32,
    pub transparent: bool,
    pub render_subdivision: bool,
    pub only_selected: bool,
    pub only_visible: bool,
    /// Bumped when the scene changes in a way the picture shows.
    pub scene_serial: u64,
}

impl Request {
    /// tetopath settings for the full-size pass.
    pub fn settings(&self, scene: &operandi_core::Scene) -> operandi_render::Settings {
        // ENV §6: the scene's environments replace the studio sky.
        let mut s = operandi_render::Settings::studio(self.width, self.height, self.view)
            .with_only_scene_lights(scene)
            .with_scene_world(scene);
        s.sdfs = operandi_render::scene_sdfs(scene);
        s.samples = self.samples.max(1);
        // Camera film back and Lens Distortion are on the camera item, not
        // the View. A camera the scene no longer has leaves the defaults.
        if let Some(camera) = self
            .camera
            .and_then(|id| scene.items.iter().find(|i| i.id == id))
            .and_then(|i| i.camera.as_ref())
        {
            s.film_width_m = camera.film_width;
            s.lens_distortion = camera.lens_distortion;
            s.lens = operandi_render::LensShape::of(camera);
        }
        s.adaptive_threshold = self.threshold;
        s.light_paths = self.light_paths;
        // The Render item's ray depths, clamp and caustics (RI-04); the
        // Preview keeps its own samples and noise threshold (RP spec).
        s.rays = operandi_render::Rays::from_render(&scene.render);
        // PFX-1: the shared scene mapping (post layers, denoise method and
        // knobs) feeds the Preview and final renders alike. Preview-only
        // overrides follow below.
        operandi_render::apply_scene_post(scene, &mut s);
        // The Preview keeps its own denoise master, method and knobs.
        s.denoise = self.denoise;
        s.denoise_method = self.denoise_method.tetopath_name().to_string();
        s.denoise_strength = self.denoise_settings.strength;
        s.denoise_quality = self.denoise_settings.quality.tetopath_name().to_string();
        s.denoise_device = self.denoise_settings.device.tetopath_name().to_string();
        s.denoise_guides = self.denoise_settings.guides.tetopath_name().to_string();
        // The Preview's Quality preset overrides the Render item's adaptive
        // minimum, like its samples and noise threshold (Phase 3).
        s.rays.adaptive_min_samples = self.adaptive_min_samples.max(1);
        // tetopath's internal film scale.
        s.film_scale = scene.render.film_scale;
        s.light_sampling = scene.render.light_sampling;
        s.light_ai_update = scene.render.light_ai_update;
        s.light_ai_update_strength = scene.render.light_ai_update_strength;
        s.clamp_firefly = scene.render.clamp_firefly;
        s.time_limit = self.time_limit;
        s.threads = self.threads;
        s.transparent = self.transparent;
        s
    }

    /// The Preview's settings for the tetopath engine: the scene's Render
    /// Outputs ride along as `passes`/`values`, so the packet can ask for the
    /// AOVs it can produce and report the rest (Q2).
    pub fn tetopath_settings(&self, scene: &operandi_core::Scene) -> operandi_render::Settings {
        let mut s = self.settings(scene);
        let outputs = scene.shading_tree().render_outputs();
        s.passes = operandi_render::output_passes(&outputs);
        s.values = operandi_render::output_values(&outputs);
        s
    }

    /// The coarse first pass: big pixels, one sample. It is used by the test
    /// stand-in only; tetopath's frames arrive at full size.
    #[cfg(test)]
    pub fn coarse(&self, scene: &operandi_core::Scene) -> operandi_render::Settings {
        let mut s = self.settings(scene);
        s.width = (self.width / COARSE_DIVIDER).max(8).min(self.width.max(1));
        s.height = (self.height / COARSE_DIVIDER)
            .max(8)
            .min(self.height.max(1));
        s.samples = 1;
        s.adaptive_threshold = 0.0;
        s
    }
}

/// The scene the preview renders: the Filter options applied. Lights and
/// cameras always stay.
pub fn filtered_scene(scene: &operandi_core::Scene, options: &Options) -> operandi_core::Scene {
    let mut out = scene.clone();
    if !options.only_visible {
        for item in &mut out.items {
            item.visible = true;
        }
    }
    if options.only_selected {
        let selected: Vec<u64> = scene
            .selection
            .item
            .into_iter()
            .chain(scene.selection.also.iter().copied())
            .collect();
        for item in &mut out.items {
            if (item.is_mesh() || item.sdf.is_some()) && !selected.contains(&item.id) {
                item.visible = false;
            }
        }
    }
    out
}

/// True when two scenes would render differently: everything but the
/// selection, the work plane and the import record.
pub fn renders_differently(a: &operandi_core::Scene, b: &operandi_core::Scene) -> bool {
    if a.items.len() != b.items.len()
        || a.smoothing != b.smoothing
        || a.materials != b.materials
        || a.render_camera != b.render_camera
        || a.render != b.render
        || a.shader_tree != b.shader_tree
        || a.images != b.images
    {
        return true;
    }
    a.items.iter().zip(&b.items).any(|(x, y)| {
        x.id != y.id
            || x.visible != y.visible
            || x.hides_children != y.hides_children
            || x.parent != y.parent
            || x.transform != y.transform
            || x.subdivision != y.subdivision
            || x.camera != y.camera
            || x.light != y.light
            || x.sdf != y.sdf
            || x.environment != y.environment
            || !(operandi_core::Shared::same(x.mesh.shared(), y.mesh.shared())
                || *x.mesh == *y.mesh)
    })
}

/// The part of a saved Preview picture the Render Outputs read (Q2): its
/// linear pixels, how many samples they took, and the AOV planes tetopath
/// returned with them.
pub(crate) struct OutputPicture<'a> {
    pub width: u32,
    pub height: u32,
    pub rgba: &'a [f32],
    pub samples: u32,
    pub passes: &'a [(operandi_render::Pass, Vec<f32>)],
}

/// Writes the Render Outputs tetopath produced (its AOVs) beside a saved
/// Preview picture (Q2). Only the outputs
/// [`operandi_tetopath::output_supported`] names are written; the Preview's
/// capability panel names the rest, so nothing is silently black.
pub(crate) fn save_render_outputs(
    outputs: &[operandi_core::render_outputs::RenderOutput],
    path: &std::path::Path,
    picture: OutputPicture<'_>,
    options: crate::file_io_preferences::ImageOptions,
) -> Result<Vec<std::path::PathBuf>, String> {
    use operandi_core::shader_tree::OutputEffect;
    let OutputPicture {
        width,
        height,
        rgba,
        samples,
        passes,
    } = picture;
    let count = width as usize * height as usize;
    let mut rgba = rgba.to_vec();
    // tetopath's depth pass is 0 where the ray missed; the film has no alpha
    // to say so, and the Depth output reads the alpha to choose its far
    // value. Derive it from the depth plane.
    if let Some((_, depth)) = passes
        .iter()
        .find(|(pass, _)| *pass == operandi_render::Pass::Depth)
    {
        for i in 0..count.min(depth.len() / 4) {
            rgba[i * 4 + 3] = if depth[i * 4] > 0.0 { 1.0 } else { 0.0 };
        }
    }
    let image = operandi_render::Image {
        width,
        height,
        rgba,
        device: String::new(),
        used_gpu: false,
        denoised: false,
        samples: samples.max(1),
        light_groups: Vec::new(),
        passes: passes.to_vec(),
        values: Vec::new(),
        cryptomatte_manifests: Vec::new(),
    };
    let pictures = operandi_render::output_pictures_in(outputs, &image, &Default::default());
    let mut written = Vec::new();
    for (output, (_, output_rgba)) in outputs.iter().zip(pictures) {
        if !operandi_tetopath::output_supported(output.effect, output.in_group) {
            continue;
        }
        // The picture already is Final Color and carries Alpha.
        if matches!(
            output.effect,
            OutputEffect::FinalColor | OutputEffect::Alpha
        ) {
            continue;
        }
        let meta = crate::image_viewer::OutputMeta::of(output);
        let (file, format) = crate::render_ui::output_file(path, output);
        match format {
            Some(format) => crate::image_viewer::save_output(
                &file,
                &output_rgba,
                width,
                height,
                format,
                meta,
                crate::image_viewer::ViewTransform::Srgb,
                options,
            )?,
            None => crate::file_io_preferences::save_rgba(
                &file,
                &crate::render_ui::rgba8(
                    &output_rgba,
                    meta.writes_srgb(
                        crate::image_viewer::SaveFormat::Png8,
                        crate::image_viewer::ViewTransform::Srgb,
                    ),
                ),
                width,
                height,
                options,
            )?,
        }
        written.push(file);
    }
    Ok(written)
}

/// Ordered 8×8 Bayer thresholds (0..63): the classic pattern that turns a
/// smooth 8-bit ramp into even texture instead of hard bands.
const BAYER8: [u8; 64] = [
    0, 32, 8, 40, 2, 34, 10, 42, 48, 16, 56, 24, 50, 18, 58, 26, 12, 44, 4, 36, 14, 46, 6, 38, 60,
    28, 52, 20, 62, 30, 54, 22, 3, 35, 11, 43, 1, 33, 9, 41, 51, 19, 59, 27, 49, 17, 57, 25, 15,
    47, 7, 39, 13, 45, 5, 37, 63, 31, 55, 23, 61, 29, 53, 21,
];

/// Display dither (W7): an ordered offset added just before the picture is
/// quantized to 8 bits, so smooth gradients step less visibly.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Dither {
    pub on: bool,
    /// 0 = none, 1 = half a step either side (one 8-bit step peak to peak).
    pub strength: f32,
}

impl Default for Dither {
    fn default() -> Self {
        // Off, but at the strength a switched-on dither starts from.
        Self {
            on: false,
            strength: 1.0,
        }
    }
}

impl Dither {
    /// The offset in 8-bit levels for the pixel at `(x, y)`.
    fn offset(&self, x: usize, y: usize) -> f32 {
        if !self.on || !self.strength.is_finite() {
            return 0.0;
        }
        let threshold = (BAYER8[(y % 8) * 8 + (x % 8)] as f32 + 0.5) / 64.0;
        (threshold - 0.5) * self.strength.clamp(0.0, 1.0)
    }
}

/// Linear RGBA to 8-bit RGBA for the screen and saved PNG/JPEG pictures,
/// through the display exposure, the effect and the LUT.
///
/// `exposure_ev` is in stops: the linear film is multiplied by `2^EV`.
/// `width` is the picture's pixel width; it places the dither pattern.
pub fn display_pixels(
    rgba: &[f32],
    width: usize,
    effect: Effect,
    lut: Lut,
    exposure_ev: f32,
    dither: Dither,
) -> Vec<u8> {
    let gain = exposure_gain(exposure_ev);
    let width = width.max(1);
    let encode = |v: f32, gain: f32, offset: f32| -> u8 {
        let v = (v * gain).max(0.0);
        let s = match lut {
            Lut::Srgb if v <= 0.003_130_8 => v * 12.92,
            Lut::Srgb => 1.055 * v.min(1.0).powf(1.0 / 2.4) - 0.055,
            Lut::Aces => aces_tonemap(v),
            Lut::Linear => v,
        };
        (s.clamp(0.0, 1.0) * 255.0 + 0.5 + offset).clamp(0.0, 255.0) as u8
    };
    rgba.as_chunks::<4>()
        .0
        .iter()
        .enumerate()
        .flat_map(|(i, p)| {
            let offset = dither.offset(i % width, i / width);
            match effect {
                // Exposure changes light, not coverage, and dithering the
                // coverage view would invent texture the renderer didn't.
                Effect::Alpha => {
                    let a = encode(p[3], 1.0, 0.0);
                    [a, a, a, 255]
                }
                Effect::Shading | Effect::FinalColour => [
                    encode(p[0], gain, offset),
                    encode(p[1], gain, offset),
                    encode(p[2], gain, offset),
                    255,
                ],
            }
        })
        .collect()
}

/// The linear multiplier for a display exposure in stops (EV).
pub fn exposure_gain(ev: f32) -> f32 {
    if ev.is_finite() {
        2.0f32.powf(ev.clamp(-20.0, 20.0))
    } else {
        1.0
    }
}

/// Narkowicz's ACES fitted curve, matching tetopath's `aces_tonemap`
/// (and its Metal `display_encode`). Input is linear; output is display
/// encoded.
pub fn aces_tonemap(x: f32) -> f32 {
    let x = x.max(0.0);
    let num = x * (2.51 * x + 0.03);
    let den = x * (2.43 * x + 0.59) + 0.14;
    (num / den).clamp(0.0, 1.0)
}

#[cfg(test)]
mod tests {
    use super::*;
    use eframe::egui::Pos2;

    #[test]
    fn status_button_pauses_resumes_and_restarts() {
        assert_eq!(Status::Rendering.click(), StatusClick::Pause);
        assert_eq!(Status::Paused.click(), StatusClick::Resume);
        assert_eq!(Status::Finished.click(), StatusClick::Restart);
        assert_eq!(status_text(Status::Paused, 0, 256), "Paused");
        assert_eq!(
            status_text(Status::Rendering, 64, 256),
            "Rendering – 64 / 256 samples"
        );
        assert_eq!(status_text(Status::Finished, 256, 256), "Finished");
    }

    /// Phase 3 of the Tetopath layout: the Quality box is a preset table over
    /// the Preview's own samples and noise threshold, and a hand-tuned pair
    /// shows as Custom.
    #[test]
    fn quality_presets_set_the_preview_sampling_stop() {
        let mut saved = Saved::default();
        assert_eq!(
            Quality::of_saved(&saved),
            Some(Quality::Normal),
            "the default Preview settings are the Normal preset"
        );
        for q in Quality::ALL {
            q.apply(&mut saved);
            assert_eq!(Quality::of_saved(&saved), Some(q));
        }
        saved.samples = 700;
        assert_eq!(Quality::of_saved(&saved), None, "hand-tuned: Custom");
        saved.samples = DEFAULT_SAMPLES;
        saved.threshold = 0.0;
        assert_eq!(Quality::of_saved(&saved), None, "threshold off: Custom");
        saved.threshold = DEFAULT_THRESHOLD;
        saved.adaptive_min_samples = 99;
        assert_eq!(Quality::of_saved(&saved), None, "adaptive minimum: Custom");
        // A preset never writes the Render item: it only touches these three.
        let (samples, threshold, adaptive) = Quality::Draft.values();
        assert!(samples >= 1 && (0.0..=1.0).contains(&threshold) && adaptive >= 1);
    }

    /// W7: the status bar shows what denoised, but nothing when it did not
    /// run or has not reported yet.
    #[test]
    fn denoise_note_names_the_filter_or_nothing() {
        assert_eq!(denoise_note(None), None);
        assert_eq!(denoise_note(Some("")), None);
        assert_eq!(denoise_note(Some("  ")), None);
        assert_eq!(denoise_note(Some("off")), None);
        assert_eq!(denoise_note(Some("metalfx")), Some("metalfx"));
        assert_eq!(
            denoise_note(Some("bilateral fallback: OIDN support was not compiled in")),
            Some("bilateral fallback: OIDN support was not compiled in")
        );
    }

    /// PC4: the status bar names the fog result, including the named
    /// missing-guide identity, but nothing while fog is off.
    #[test]
    fn fog_note_names_the_result_or_nothing() {
        assert_eq!(fog_note(None), None);
        assert_eq!(fog_note(Some("")), None);
        assert_eq!(fog_note(Some("off")), None);
        assert_eq!(fog_note(Some("depth")), Some("depth"));
        assert_eq!(
            fog_note(Some("identity (depth guide unavailable)")),
            Some("identity (depth guide unavailable)")
        );
    }

    /// S1: the status bar shows the finished generation's vote counts,
    /// and nothing for uniform sampling (empty from the bridge).
    #[test]
    fn light_votes_note_names_the_counts_or_nothing() {
        assert_eq!(light_votes_note(None), None);
        assert_eq!(light_votes_note(Some("")), None);
        assert_eq!(light_votes_note(Some("  ")), None);
        assert_eq!(
            light_votes_note(Some("ai: 3 updates, 12345 observations")),
            Some("ai: 3 updates, 12345 observations")
        );
        assert_eq!(
            light_votes_note(Some("ai: 3 updates, 12345 observations, 7 dropped")),
            Some("ai: 3 updates, 12345 observations, 7 dropped")
        );
    }

    #[test]
    fn option_defaults_match_the_menu_ticks() {
        let o = Options::default();
        assert!(!o.final_quality && !o.full_resolution);
        assert_eq!(o.light_paths, LightPaths::default());
        assert!(o.automatic_updates && o.only_visible && !o.only_selected);
        assert_eq!(o.threads, Threads::Multiple);
        let s = Saved::default();
        assert_eq!((s.samples, s.threshold, s.denoise), (256, 0.05, true));
        assert_eq!(s.exposure_ev, 0.0);
        assert!(s.show_controls && s.show_status_bar && s.show_header && s.valid());
    }

    #[test]
    fn final_render_quality_turns_things_on_and_puts_them_back() {
        let mut o = Options::default();
        o.light_paths.glossy = false;
        o.set_final_quality(true);
        assert!(o.full_resolution && o.render_subdivision());
        assert_eq!(o.light_paths, LightPaths::default());
        o.set_final_quality(false);
        assert!(!o.full_resolution && !o.render_subdivision());
        assert!(!o.light_paths.glossy && o.light_paths.diffuse);
    }

    #[test]
    fn light_path_ticks_reach_the_render_settings() {
        let o = Options {
            light_paths: LightPaths {
                shadows: false,
                diffuse: false,
                glossy: true,
                transmission: false,
            },
            ..Default::default()
        };
        let request = Request {
            width: 64,
            height: 32,
            view: operandi_render::View::perspective(
                glam::DVec3::Z * 5.,
                glam::DVec3::X,
                glam::DVec3::Y,
                -glam::DVec3::Z,
                0.5,
            ),
            samples: 256,
            camera: None,
            time_limit: 0.0,
            threshold: 0.05,
            adaptive_min_samples: 24,
            denoise: true,
            denoise_method: operandi_core::post_effects::DenoiseMethod::Auto,
            denoise_settings: Default::default(),
            light_paths: o.light_paths,
            threads: Threads::Multiple.count(8),
            transparent: false,
            render_subdivision: false,
            only_selected: false,
            only_visible: true,
            scene_serial: 0,
        };
        let mut scene = operandi_core::Scene::default();
        scene.render.film_scale = 2;
        scene.render.adaptive_min_samples = 24;
        scene.render.ray_cone_filtering = true;
        scene.render.light_sampling = operandi_core::render_settings::LightSampling::Ai;
        scene.render.light_ai_update = false;
        scene.render.light_ai_update_strength = 0.5;
        scene.render.clamp_firefly = 25.0;
        scene.render.post.blur_sigma = 2.5;
        scene.render.post.blur_max_radius = 8;
        scene.render.post.sharpen_amount = 0.5;
        scene.render.post.sharpen_sigma = 2.0;
        scene.render.post.sharpen_threshold = 0.1;
        scene.render.post.white_balance_mode = operandi_core::post_effects::WhiteBalanceMode::Auto;
        scene.render.post.white_balance_strength = 0.75;
        scene.render.post.curve_exposure = 1.0;
        scene.render.post.curve_saturation = 1.5;
        scene.render.post.lens_flare.enabled = true;
        scene.render.post.lens_flare.strength = 0.6;
        scene.render.post.lens_flare.threshold = 2.5;
        scene.render.post.lens_flare.extent = 2.0;
        scene.render.post.warp_rgb.enabled = true;
        scene.render.post.warp_rgb.amount = 1.0;
        scene.render.post.warp_rgb.warp_red = 1.0;
        scene.render.post.warp_rgb.warp_green = 1.0;
        scene.render.post.warp_rgb.warp_blue = 4.0;
        scene.render.post.warp_rgb.channel_spread = 120.0;
        scene.render.post.warp_rgb.channel_phase = 0.25;
        scene.render.post.warp_rgb.ripple = 0.8;
        scene.render.post.warp_rgb.ripple_period = 0.12;
        scene.render.post.warp_rgb.ripple_phase = 45.0;
        scene.render.post.warp_rgb.ripple_falloff = 1.5;
        let s = request.settings(&scene);
        assert!(!s.light_paths.shadows);
        assert_eq!(s.light_paths.bounce_limits([7, 7, 7]), [0, 7, 0]);
        assert_eq!((s.samples, s.threads, s.adaptive_threshold), (256, 7, 0.05));
        // The tetopath kernel rows ride on the packet.
        assert_eq!(s.film_scale, 2);
        assert_eq!(s.rays.adaptive_min_samples, 24);
        assert!(s.rays.ray_cone_filtering);
        assert!(s.light_sampling.is_ai());
        assert!(!s.light_ai_update);
        assert_eq!(s.light_ai_update_strength, 0.5);
        assert_eq!(s.clamp_firefly, 25.0);
        // The tetopath grading post rows ride along too.
        assert_eq!(s.blur_sigma, 2.5);
        assert_eq!(s.blur_max_radius, 8);
        assert_eq!(s.sharpen_amount, 0.5);
        assert_eq!(s.sharpen_sigma, 2.0);
        assert_eq!(s.sharpen_threshold, 0.1);
        assert!(s.white_balance_auto);
        assert_eq!(s.white_balance_strength, 0.75);
        assert_eq!(s.curve_exposure, 1.0);
        assert_eq!(s.curve_saturation, 1.5);
        assert!(s.flare_enabled);
        assert_eq!(s.flare_strength, 0.6);
        assert_eq!(s.flare_threshold, 2.5);
        assert_eq!(s.flare_extent, 2.0);
        // Warp RGB rides the same shared mapping (PFX-1).
        assert!(s.warp_rgb);
        assert_eq!(s.warp_amount, 1.0);
        assert_eq!(s.warp_weights, [1.0, 1.0, 4.0]);
        assert_eq!(s.warp_channel_spread, 120.0);
        assert_eq!(s.warp_channel_phase, 0.25);
        assert_eq!(s.warp_ripple, 0.8);
        assert_eq!(s.warp_ripple_period, 0.12);
        assert_eq!(s.warp_ripple_phase, 45.0);
        assert_eq!(s.warp_ripple_falloff, 1.5);
        let c = request.coarse(&scene);
        assert_eq!((c.width, c.height, c.samples, c.denoise), (8, 8, 1, true));
        assert_eq!(c.adaptive_threshold, 0.0);
        assert_eq!(Threads::All.count(8), 0);
        assert_eq!(Threads::Multiple.count(1), 1);
    }

    /// The MetalFX opt-in is carried as the packet's denoise method, and it
    /// turns the denoise step on by itself.
    #[test]
    fn metalfx_opt_in_sets_the_denoise_method() {
        let view = operandi_render::View::perspective(
            glam::DVec3::Z * 5.,
            glam::DVec3::X,
            glam::DVec3::Y,
            -glam::DVec3::Z,
            0.5,
        );
        let mut request = Request {
            width: 32,
            height: 32,
            view,
            camera: None,
            samples: 8,
            threshold: 0.0,
            adaptive_min_samples: DEFAULT_ADAPTIVE_MIN_SAMPLES,
            denoise: true,
            denoise_method: operandi_core::post_effects::DenoiseMethod::MetalFx,
            denoise_settings: Default::default(),
            time_limit: 0.0,
            light_paths: Default::default(),
            threads: 0,
            transparent: false,
            render_subdivision: false,
            only_selected: false,
            only_visible: true,
            scene_serial: 0,
        };
        let scene = operandi_core::Scene::default();
        let s = request.settings(&scene);
        assert!(s.denoise, "MetalFX implies the denoise step");
        assert_eq!(s.denoise_method, "metalfx");
        assert!(s.metalfx_denoise());
        // Off, the engine's own method is asked for and reported as not
        // applied by the packet.
        request.denoise = true;
        request.denoise_method = operandi_core::post_effects::DenoiseMethod::Auto;
        let s = request.settings(&scene);
        assert_eq!(s.denoise_method, "auto");
        assert!(!s.metalfx_denoise());
        // Master off: the scene is left undenoised even with a method set.
        request.denoise = false;
        request.denoise_method = operandi_core::post_effects::DenoiseMethod::Atrous;
        let s = request.settings(&scene);
        assert!(!s.denoise);
    }

    #[test]
    fn elapsed_counts_only_while_rendering() {
        let t0 = Instant::now();
        let s = Duration::from_secs;
        let mut e = Elapsed::default();
        e.run(t0);
        assert_eq!(e.at(t0 + s(5)), s(5));
        e.stop(t0 + s(5));
        assert_eq!(e.at(t0 + s(60)), s(5), "frozen while paused");
        e.run(t0 + s(60));
        e.run(t0 + s(61)); // running already: no change
        assert_eq!(e.at(t0 + s(70)), s(15));
        e.reset();
        assert_eq!(e.at(t0 + s(80)), Duration::ZERO);
        assert_eq!(hms(s(3725)), "01:02:05");
    }

    #[test]
    fn the_picture_is_letterboxed_in_its_aspect() {
        let area = Rect::from_min_size(Pos2::new(0., 20.), Vec2::new(600., 600.));
        // Wide picture in a square window: width fills, bars above and below.
        let r = letterbox(area, 1.5);
        assert_eq!(r.size(), Vec2::new(600., 400.));
        assert_eq!(r.center(), area.center());
        // Window wider than the picture: height fills, bars at the sides.
        let wide = Rect::from_min_size(Pos2::ZERO, Vec2::new(1000., 400.));
        assert_eq!(letterbox(wide, 1.5).size(), Vec2::new(600., 400.));
        assert_eq!(letterbox(wide, f32::NAN).size(), Vec2::new(400., 400.));
    }

    #[test]
    fn shift_wheel_zoom_snaps_to_steps() {
        assert_eq!(zoom_step(0.6, true), 1.0);
        assert_eq!(zoom_step(1.0, true), 2.0);
        assert_eq!(zoom_step(4.0, true), 4.0);
        assert_eq!(zoom_step(0.6, false), 0.5);
        assert_eq!(zoom_step(0.25, false), 0.25);
    }

    #[test]
    fn effects_and_luts_change_the_screen_pixels() {
        let px = [0.5, 0.25, 0.0, 0.5];
        let plain = Dither::default();
        assert_eq!(
            display_pixels(&px, 1, Effect::Shading, Lut::Linear, 0.0, plain),
            [128, 64, 0, 255]
        );
        let srgb = display_pixels(&px, 1, Effect::FinalColour, Lut::Srgb, 0.0, plain);
        assert_eq!(
            srgb,
            display_pixels(&px, 1, Effect::Shading, Lut::Srgb, 0.0, plain)
        );
        assert!(srgb[0] > 128);
        let aces = display_pixels(&px, 1, Effect::Shading, Lut::Aces, 0.0, plain);
        assert_ne!(aces, srgb, "ACES is its own curve");
        assert_eq!(
            display_pixels(&px, 1, Effect::Alpha, Lut::Linear, 0.0, plain),
            [128, 128, 128, 255]
        );
    }

    #[test]
    fn exposure_is_stops_applied_before_the_lut() {
        let px = [0.5, 0.25, 0.125, 1.0];
        let plain = Dither::default();
        assert_eq!(
            display_pixels(&px, 1, Effect::Shading, Lut::Linear, 1.0, plain),
            [255, 128, 64, 255],
            "+1 EV doubles the light"
        );
        assert_eq!(
            display_pixels(&px, 1, Effect::Shading, Lut::Linear, -1.0, plain),
            [64, 32, 16, 255]
        );
        assert_eq!(exposure_gain(0.0), 1.0);
        assert_eq!(exposure_gain(1.0), 2.0);
        assert_eq!(exposure_gain(f32::NAN), 1.0);
        // Alpha is coverage, not light.
        assert_eq!(
            display_pixels(
                &[0.0, 0.0, 0.0, 0.5],
                1,
                Effect::Alpha,
                Lut::Linear,
                2.0,
                plain
            ),
            [128, 128, 128, 255]
        );
    }

    #[test]
    fn ordered_dither_breaks_bands_without_moving_colour() {
        // A flat grey across a whole 8×8 tile: plain it is one value, with
        // dither it toggles between the two neighbouring 8-bit levels.
        let width = 8;
        let grey = 0.5f32;
        let px: Vec<f32> = (0..width * 8)
            .flat_map(|_| [grey, grey, grey, 1.0])
            .collect();
        let plain = display_pixels(
            &px,
            width,
            Effect::Shading,
            Lut::Linear,
            0.0,
            Dither::default(),
        );
        let on = Dither {
            on: true,
            strength: 1.0,
        };
        let dithered = display_pixels(&px, width, Effect::Shading, Lut::Linear, 0.0, on);
        assert_ne!(dithered, plain, "dither changed nothing");
        for (p, d) in plain.iter().zip(&dithered) {
            assert!(
                d.abs_diff(*p) <= 1,
                "dither moved {p} by more than one 8-bit step ({d})"
            );
        }
        // Half the tile lands on each side, so the ramp looks even, and
        // the average stays where the plain picture was.
        let low = dithered.iter().filter(|v| **v == plain[0] - 1).count();
        let rgb: Vec<u8> = dithered
            .chunks(4)
            .flat_map(|p| p[..3].iter().copied())
            .collect();
        let sum: u64 = rgb.iter().map(|v| u64::from(*v)).sum();
        assert!(low > 0, "no pixel went below the plain level");
        let mean = sum as f32 / rgb.len() as f32;
        assert!(
            (mean - f32::from(plain[0])).abs() < 0.6,
            "dither shifted the average: {mean} vs {}",
            plain[0]
        );
        // Strength 0 means no dither at all.
        let off = Dither {
            on: true,
            strength: 0.0,
        };
        assert_eq!(
            display_pixels(&px, width, Effect::Shading, Lut::Linear, 0.0, off),
            plain
        );
    }

    #[test]
    fn dither_leaves_black_and_white_alone() {
        let px = [0.0, 0.0, 0.0, 1.0, 1.0, 1.0, 1.0, 1.0];
        let on = Dither {
            on: true,
            strength: 1.0,
        };
        let out = display_pixels(&px, 2, Effect::Shading, Lut::Linear, 0.0, on);
        assert_eq!(out, [0, 0, 0, 255, 255, 255, 255, 255]);
    }

    #[test]
    fn aces_fits_linear_light_into_the_display_range() {
        assert_eq!(aces_tonemap(0.0), 0.0);
        assert_eq!(aces_tonemap(-1.0), 0.0);
        let one = aces_tonemap(1.0);
        assert!((0.7..0.9).contains(&one), "ACES(1) = {one}");
        assert!(aces_tonemap(4.0) > one);
        assert_eq!(aces_tonemap(1e6), 1.0);
    }

    #[test]
    fn filters_hide_unselected_or_show_hidden_items() {
        let mut scene = operandi_core::Scene::default();
        scene.new_mesh().unwrap();
        scene.new_mesh().unwrap();
        let ids: Vec<u64> = scene.items.iter().map(|i| i.id).collect();
        scene.items[1].visible = false;
        scene.selection.item = Some(ids[1]);
        let o = Options::default();
        assert!(!filtered_scene(&scene, &o).items[1].visible);
        let all = Options {
            only_visible: false,
            ..o
        };
        assert!(filtered_scene(&scene, &all).items[1].visible);
        let selected = Options {
            only_visible: false,
            only_selected: true,
            ..o
        };
        let f = filtered_scene(&scene, &selected);
        assert!(!f.items[0].visible && f.items[1].visible);
    }

    #[test]
    fn selection_changes_do_not_restart_but_edits_do() {
        let mut a = operandi_core::Scene::default();
        a.new_mesh().unwrap();
        let mut b = a.clone();
        b.selection.vertices.push(0);
        assert!(!renders_differently(&a, &b));
        b.items[0].transform.translation.x += 1.0;
        assert!(renders_differently(&a, &b));
        a.items[0].visible = false;
        assert!(renders_differently(&a, &a.clone().tap_visible()));
    }

    /// Phase C: keying an SDF value poses the document, so moving the
    /// playhead is an edit the Preview restarts on; a still frame would
    /// leave the fractal frozen.
    #[test]
    fn a_keyed_sdf_value_restarts_the_preview() {
        use operandi_core::animation::{ChannelKey, at_frames};
        use operandi_core::item_list::AddItemKind;

        let mut e = operandi_core::Editor::default();
        e.dispatch(operandi_core::Command::AddItem(AddItemKind::Mandelbulb))
            .unwrap();
        let id = e.scene.active().unwrap().id;
        let rate = e.scene.time.rate;
        let key = ChannelKey::new(id, "power");
        for (frame, power) in [(0., 8.0), (24., 12.0)] {
            e.set_current_time(at_frames(rate, frame), false).unwrap();
            e.scene.item_mut(id).unwrap().sdf.as_mut().unwrap().power = power;
            e.key_channels(std::slice::from_ref(&key), "test").unwrap();
        }

        e.set_current_time(at_frames(rate, 0.), false).unwrap();
        let first = e.scene.clone();
        e.set_current_time(at_frames(rate, 24.), false).unwrap();
        assert!(renders_differently(&first, &e.scene));
    }

    /// SDF-SC-0: a keyed `scale` channel is a pose change like `power`, so
    /// moving the playhead restarts the Preview for it too.
    #[test]
    fn a_keyed_sdf_scale_restarts_the_preview() {
        use operandi_core::animation::{ChannelKey, at_frames};
        use operandi_core::item_list::AddItemKind;

        let mut e = operandi_core::Editor::default();
        e.dispatch(operandi_core::Command::AddItem(AddItemKind::Mandelbulb))
            .unwrap();
        let id = e.scene.active().unwrap().id;
        let rate = e.scene.time.rate;
        let key = ChannelKey::new(id, "scale");
        for (frame, scale) in [(0., 1.0), (24., 2.5)] {
            e.set_current_time(at_frames(rate, frame), false).unwrap();
            e.scene.item_mut(id).unwrap().sdf.as_mut().unwrap().scale = scale;
            e.key_channels(std::slice::from_ref(&key), "test").unwrap();
        }
        e.set_current_time(at_frames(rate, 0.), false).unwrap();
        let first = e.scene.clone();
        e.set_current_time(at_frames(rate, 24.), false).unwrap();
        assert!(renders_differently(&first, &e.scene));
        assert_eq!(e.scene.item(id).unwrap().sdf.as_ref().unwrap().scale, 2.5);
    }

    /// SDF-SC-0: `renders_differently` sees a Field Scale edit and an Item
    /// Transform scale edit separately (both change the effective scale).
    #[test]
    fn sdf_scale_edits_restart_the_preview() {
        use operandi_core::item_list::AddItemKind;

        let mut e = operandi_core::Editor::default();
        e.dispatch(operandi_core::Command::AddItem(AddItemKind::Mandelbulb))
            .unwrap();
        let id = e.scene.active().unwrap().id;
        let before = e.scene.clone();

        let mut field_scaled = e.scene.clone();
        field_scaled
            .item_mut(id)
            .unwrap()
            .sdf
            .as_mut()
            .unwrap()
            .scale = 2.0;
        assert!(renders_differently(&before, &field_scaled));

        let mut item_scaled = e.scene.clone();
        item_scaled.item_mut(id).unwrap().transform.scale = glam::DVec3::splat(3.0);
        assert!(renders_differently(&before, &item_scaled));

        // Both together do not cancel out: the changes still show.
        field_scaled.item_mut(id).unwrap().transform.scale = glam::DVec3::splat(3.0);
        assert!(renders_differently(&item_scaled, &field_scaled));
    }

    /// SDF-SC-0/SC-1: Preview and final render build the SDF list from the
    /// same `scene_sdfs` contract, including `field_scale = Field Scale ×
    /// uniform item scale`.
    #[test]
    fn preview_and_final_settings_agree_for_a_scaled_sdf() {
        use operandi_core::item_list::AddItemKind;

        let mut e = operandi_core::Editor::default();
        e.dispatch(operandi_core::Command::AddItem(AddItemKind::Mandelbulb))
            .unwrap();
        let id = e.scene.active().unwrap().id;
        e.scene.item_mut(id).unwrap().sdf.as_mut().unwrap().scale = 2.0;
        e.scene.item_mut(id).unwrap().transform.scale = glam::DVec3::splat(3.0);
        let request = Request {
            width: 32,
            height: 32,
            view: operandi_render::View::perspective(
                glam::DVec3::new(0.0, 0.0, 8.0),
                glam::DVec3::X,
                glam::DVec3::Y,
                -glam::DVec3::Z,
                0.5,
            ),
            camera: None,
            samples: 16,
            threshold: 0.0,
            adaptive_min_samples: DEFAULT_ADAPTIVE_MIN_SAMPLES,
            denoise: false,
            denoise_method: operandi_core::post_effects::DenoiseMethod::Auto,
            denoise_settings: Default::default(),
            time_limit: 0.0,
            light_paths: Default::default(),
            threads: 0,
            transparent: false,
            render_subdivision: false,
            only_selected: false,
            only_visible: true,
            scene_serial: 0,
        };
        let outputs = e.scene.shading_tree().render_outputs();
        let final_settings =
            operandi_render::final_settings(&e.scene, 32, 32, request.view, &outputs);
        let preview = request.settings(&e.scene);
        assert_eq!(preview.sdfs, final_settings.sdfs);
        assert_eq!(preview.sdfs.len(), 1);
        assert_eq!(preview.sdfs[0].scale, 6.0);
        assert_eq!(preview.sdfs[0].placement_problem, None);
    }

    /// PFX-1: the Preview and final stills carry the same post stack and
    /// denoise settings when every field is non-default. Both go through
    /// `apply_scene_post`; this guards the final render's copy and catches
    /// a field added to one path and missed by the other.
    #[test]
    fn preview_and_final_settings_agree_for_post_and_denoise() {
        use operandi_core::post_effects::{
            Bloom, Clamp, CurvePoints, DenoiseDevice, DenoiseGuides, DenoiseMethod, DenoiseQuality,
            DenoiseSettings, Glare, HotPixels, LensFlare, Lut, PostEffects, WarpRgb, WarpWrap,
            WhiteBalanceMode,
        };

        let mut e = operandi_core::Editor::default();
        e.scene.render.post = PostEffects {
            bloom: Bloom {
                enabled: true,
                threshold: 2.5,
                intensity: 0.6,
                radius: 0.2,
                tint: [0.8, 0.9, 1.0],
                spread_start: 0.001,
                spread_end: 0.5,
                spectral_intensity: 0.25,
                spectral_shift: 2.0,
                scale_with_film_size: false,
            },
            glare: Glare {
                enabled: true,
                threshold: 3.0,
                intensity: 0.4,
                streaks: 6,
                angle: 30.0,
                length: 0.4,
                tint: [1.0, 0.7, 0.6],
                spread_start: 0.002,
                spread_end: 0.6,
                spectral_intensity: 0.5,
                spectral_shift: -1.0,
                scale_with_film_size: false,
                angle_blur: 12.0,
            },
            lens_flare: LensFlare {
                enabled: true,
                threshold: 2.5,
                strength: 0.6,
                extent: 2.0,
            },
            chroma_amount: 0.3,
            vignette_strength: 0.4,
            fog_density: 0.02,
            fog_start: 5.0,
            fog_color: [0.4, 0.5, 0.9],
            fog_height: 1.0,
            fog_height_falloff: 2.5,
            blur_sigma: 2.5,
            blur_max_radius: 8,
            sharpen_amount: 0.5,
            sharpen_sigma: 2.0,
            sharpen_threshold: 0.1,
            white_balance_mode: WhiteBalanceMode::Auto,
            white_balance_color: [1.2, 1.0, 0.8],
            white_balance_strength: 0.75,
            curve_exposure: 1.0,
            curve_contrast: 0.25,
            curve_saturation: 1.5,
            curve_rgb: [1.1, 1.0, 0.9],
            hot_pixels: HotPixels {
                enabled: true,
                threshold: 12.0,
            },
            clamp: Clamp {
                enabled: true,
                max: 16.0,
            },
            lut: Lut {
                enabled: true,
                amount: 0.5,
                file: "looks/film.cube".into(),
            },
            warp_rgb: WarpRgb {
                enabled: true,
                amount: 0.4,
                warp_red: 1.0,
                warp_green: 0.5,
                warp_blue: 2.0,
                direction: 30.0,
                smoothing: 4.0,
                wrap: WarpWrap::Repeat,
                channel_spread: 120.0,
                channel_phase: 0.25,
                ripple: 0.8,
                ripple_period: 0.12,
                ripple_phase: 45.0,
                ripple_falloff: 1.5,
            },
            curve_points: CurvePoints::parse("0,0 0.5,0.8 1,1").unwrap(),
            curve_red: CurvePoints::parse("0,0 1,0.9").unwrap(),
            curve_green: CurvePoints::parse("0,0.1 1,1").unwrap(),
            curve_blue: CurvePoints::parse("0,0 0.5,0.4 1,1").unwrap(),
            curve_hue: CurvePoints::parse("0,10 180,-20").unwrap(),
        };
        e.scene.render.denoise = true;
        e.scene.render.denoise_settings = DenoiseSettings {
            method: DenoiseMethod::Atrous,
            strength: 0.75,
            quality: DenoiseQuality::High,
            device: DenoiseDevice::Metal,
            guides: DenoiseGuides::Off,
        };
        assert!(e.scene.render.validate().is_ok(), "test scene is valid");

        let view = operandi_render::View::perspective(
            glam::DVec3::new(0.0, 0.0, 8.0),
            glam::DVec3::X,
            glam::DVec3::Y,
            -glam::DVec3::Z,
            0.5,
        );
        let request = Request {
            width: 32,
            height: 32,
            view,
            camera: None,
            samples: e.scene.render.samples,
            threshold: e.scene.render.adaptive_threshold as f32,
            adaptive_min_samples: 0,
            denoise: e.scene.render.denoise,
            denoise_method: e.scene.render.denoise_settings.method,
            denoise_settings: e.scene.render.denoise_settings.clone(),
            time_limit: 0.0,
            light_paths: Default::default(),
            threads: 0,
            transparent: false,
            render_subdivision: false,
            only_selected: false,
            only_visible: true,
            scene_serial: 0,
        };
        let outputs = e.scene.shading_tree().render_outputs();
        let final_settings = operandi_render::final_settings(&e.scene, 32, 32, view, &outputs);
        let preview = request.settings(&e.scene);
        assert_eq!(preview.bloom_enabled, final_settings.bloom_enabled);
        assert_eq!(preview.bloom_threshold, final_settings.bloom_threshold);
        assert_eq!(preview.bloom_intensity, final_settings.bloom_intensity);
        assert_eq!(preview.bloom_radius, final_settings.bloom_radius);
        assert_eq!(preview.bloom_tint, final_settings.bloom_tint);
        assert_eq!(
            preview.bloom_spread_start,
            final_settings.bloom_spread_start
        );
        assert_eq!(preview.bloom_spread_end, final_settings.bloom_spread_end);
        assert_eq!(
            preview.bloom_spectral_intensity,
            final_settings.bloom_spectral_intensity
        );
        assert_eq!(
            preview.bloom_spectral_shift,
            final_settings.bloom_spectral_shift
        );
        assert_eq!(
            preview.bloom_scale_with_film_size,
            final_settings.bloom_scale_with_film_size
        );
        assert_eq!(preview.glare_enabled, final_settings.glare_enabled);
        assert_eq!(preview.glare_threshold, final_settings.glare_threshold);
        assert_eq!(preview.glare_intensity, final_settings.glare_intensity);
        assert_eq!(preview.glare_streaks, final_settings.glare_streaks);
        assert_eq!(preview.glare_angle, final_settings.glare_angle);
        assert_eq!(preview.glare_length, final_settings.glare_length);
        assert_eq!(preview.glare_tint, final_settings.glare_tint);
        assert_eq!(
            preview.glare_spread_start,
            final_settings.glare_spread_start
        );
        assert_eq!(preview.glare_spread_end, final_settings.glare_spread_end);
        assert_eq!(
            preview.glare_spectral_intensity,
            final_settings.glare_spectral_intensity
        );
        assert_eq!(
            preview.glare_spectral_shift,
            final_settings.glare_spectral_shift
        );
        assert_eq!(
            preview.glare_scale_with_film_size,
            final_settings.glare_scale_with_film_size
        );
        assert_eq!(preview.glare_angle_blur, final_settings.glare_angle_blur);
        assert_eq!(preview.flare_enabled, final_settings.flare_enabled);
        assert_eq!(preview.flare_strength, final_settings.flare_strength);
        assert_eq!(preview.flare_threshold, final_settings.flare_threshold);
        assert_eq!(preview.flare_extent, final_settings.flare_extent);
        assert_eq!(preview.chroma_amount, final_settings.chroma_amount);
        assert_eq!(preview.vignette_strength, final_settings.vignette_strength);
        assert_eq!(preview.fog_density, final_settings.fog_density);
        assert_eq!(preview.fog_start, final_settings.fog_start);
        assert_eq!(preview.fog_color, final_settings.fog_color);
        assert_eq!(preview.fog_height, final_settings.fog_height);
        assert_eq!(
            preview.fog_height_falloff,
            final_settings.fog_height_falloff
        );
        assert_eq!(preview.blur_sigma, final_settings.blur_sigma);
        assert_eq!(preview.blur_max_radius, final_settings.blur_max_radius);
        assert_eq!(preview.sharpen_amount, final_settings.sharpen_amount);
        assert_eq!(preview.sharpen_sigma, final_settings.sharpen_sigma);
        assert_eq!(preview.sharpen_threshold, final_settings.sharpen_threshold);
        assert_eq!(
            preview.white_balance_auto,
            final_settings.white_balance_auto
        );
        assert_eq!(
            preview.white_balance_color,
            final_settings.white_balance_color
        );
        assert_eq!(
            preview.white_balance_strength,
            final_settings.white_balance_strength
        );
        assert_eq!(preview.curve_exposure, final_settings.curve_exposure);
        assert_eq!(preview.curve_contrast, final_settings.curve_contrast);
        assert_eq!(preview.curve_saturation, final_settings.curve_saturation);
        assert_eq!(preview.curve_rgb, final_settings.curve_rgb);
        assert_eq!(preview.curve_points, final_settings.curve_points);
        assert_eq!(preview.curve_red, final_settings.curve_red);
        assert_eq!(preview.curve_green, final_settings.curve_green);
        assert_eq!(preview.curve_blue, final_settings.curve_blue);
        assert_eq!(preview.curve_hue, final_settings.curve_hue);
        assert_eq!(preview.hot_pixels, final_settings.hot_pixels);
        assert_eq!(
            preview.hot_pixel_threshold,
            final_settings.hot_pixel_threshold
        );
        assert_eq!(preview.clamp, final_settings.clamp);
        assert_eq!(preview.clamp_max, final_settings.clamp_max);
        assert_eq!(preview.lut, final_settings.lut);
        assert_eq!(preview.lut_amount, final_settings.lut_amount);
        assert_eq!(preview.lut_file, final_settings.lut_file);
        assert_eq!(preview.warp_rgb, final_settings.warp_rgb);
        assert_eq!(preview.warp_amount, final_settings.warp_amount);
        assert_eq!(preview.warp_weights, final_settings.warp_weights);
        assert_eq!(preview.warp_direction, final_settings.warp_direction);
        assert_eq!(preview.warp_smoothing, final_settings.warp_smoothing);
        assert_eq!(preview.warp_wrap, final_settings.warp_wrap);
        assert_eq!(preview.denoise, final_settings.denoise);
        assert_eq!(
            preview.denoise_method, final_settings.denoise_method,
            "preview must not silently use a different method"
        );
        assert_eq!(preview.denoise_strength, final_settings.denoise_strength);
        assert_eq!(preview.denoise_quality, final_settings.denoise_quality);
        assert_eq!(preview.denoise_device, final_settings.denoise_device);
        assert_eq!(preview.denoise_guides, final_settings.denoise_guides);
        assert_eq!(
            preview.denoise_method, "atrous",
            "the non-default value actually travelled"
        );
    }

    trait TapVisible {
        fn tap_visible(self) -> Self;
    }
    impl TapVisible for operandi_core::Scene {
        fn tap_visible(mut self) -> Self {
            self.items[0].visible = !self.items[0].visible;
            self
        }
    }

    #[test]
    fn saved_settings_round_trip_and_reject_nonsense() {
        let dir = std::env::temp_dir().join(format!("operandi-preview-{}", std::process::id()));
        let _ = std::fs::create_dir_all(&dir);
        let path = dir.join("preview.json");
        let s = Saved {
            samples: 64,
            playback_samples: 12,
            exposure_ev: 2.5,
            position: Some([10., 20.]),
            ..Default::default()
        };
        s.save(&path).unwrap();
        assert_eq!(Saved::load(&path), s);
        // An older file without the exposure field opens at 0 EV, and one
        // without Playback Samples at the default quick generation.
        std::fs::write(&path, br#"{"version":1,"samples":64}"#).unwrap();
        let old = Saved::load(&path);
        assert_eq!(old.samples, 64);
        assert_eq!(old.exposure_ev, 0.0);
        assert_eq!(old.playback_samples, DEFAULT_PLAYBACK_SAMPLES);
        assert!(!old.denoise_metalfx, "MetalFX is opt-in");
        assert!(!old.dither, "Dither is off by default");
        assert_eq!(old.dither_strength, 1.0);
        assert_eq!(old.display_dither(), Dither::default());
        // Nonsense is rejected.
        std::fs::write(&path, br#"{"version":1,"samples":0}"#).unwrap();
        assert_eq!(Saved::load(&path), Saved::default());
        let mut bad = s;
        bad.exposure_ev = f32::INFINITY;
        assert!(!bad.valid());
        bad.exposure_ev = 25.0;
        assert!(!bad.valid(), "exposure stops are limited to +-20 EV");
        bad.exposure_ev = 0.0;
        bad.dither_strength = 1.5;
        assert!(!bad.valid(), "dither strength is limited to 0..1");
        bad.dither_strength = f32::NAN;
        assert!(!bad.valid());
        bad.dither_strength = 1.0;
        bad.playback_samples = 0;
        assert!(!bad.valid(), "playback needs at least one sample");
        let display = Saved {
            dither: true,
            dither_strength: 0.25,
            ..Default::default()
        };
        assert_eq!(
            display.display_dither(),
            Dither {
                on: true,
                strength: 0.25
            }
        );
        let _ = std::fs::remove_dir_all(&dir);
    }

    /// The camera item's film back and Lens Distortion ride on the request's
    /// settings for tetopath; a stale camera id leaves the viewport defaults.
    #[test]
    fn the_request_carries_the_camera_items_film_back_and_lens() {
        use operandi_core::camera_light::CameraEdit;
        use operandi_core::item_list::AddItemKind;
        use operandi_core::{Command, Editor};

        let mut editor = Editor::default();
        editor
            .dispatch(Command::AddItem(AddItemKind::Camera))
            .expect("add a camera");
        let id = editor.scene.selection.item.expect("the camera is selected");
        editor
            .dispatch(Command::EditCamera {
                item: id,
                edit: CameraEdit::FilmWidth(0.05),
            })
            .expect("film width");
        editor
            .dispatch(Command::EditCamera {
                item: id,
                edit: CameraEdit::LensDistortion(0.2),
            })
            .expect("distortion");
        editor
            .dispatch(Command::EditCamera {
                item: id,
                edit: CameraEdit::PixelAspect(2.0),
            })
            .expect("pixel aspect");
        editor
            .dispatch(Command::EditCamera {
                item: id,
                edit: CameraEdit::ApertureAspect(1.5),
            })
            .expect("aperture aspect");

        let request = |camera| Request {
            width: 64,
            height: 32,
            view: operandi_render::View::perspective(
                glam::DVec3::Z * 5.,
                glam::DVec3::X,
                glam::DVec3::Y,
                -glam::DVec3::Z,
                0.5,
            ),
            camera,
            samples: 16,
            threshold: 0.0,
            adaptive_min_samples: DEFAULT_ADAPTIVE_MIN_SAMPLES,
            denoise: false,
            denoise_method: operandi_core::post_effects::DenoiseMethod::Auto,
            denoise_settings: Default::default(),
            time_limit: 0.0,
            light_paths: Default::default(),
            threads: 0,
            transparent: false,
            render_subdivision: false,
            only_selected: false,
            only_visible: true,
            scene_serial: 0,
        };
        let settings = request(Some(id)).settings(&editor.scene);
        assert_eq!(settings.film_width_m, 0.05);
        assert_eq!(settings.lens_distortion, 0.2);
        assert_eq!(settings.lens.pixel_aspect, 2.0);
        assert_eq!(settings.lens.aperture_aspect, 1.5);
        let settings = request(Some(id + 1000)).settings(&editor.scene);
        assert_eq!(settings.film_width_m, 0.036);
        assert_eq!(settings.lens_distortion, 0.0);
        assert_eq!(settings.lens, operandi_render::LensShape::default());
    }
}
