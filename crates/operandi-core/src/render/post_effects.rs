//! Bloom and Glare: saved post settings (the Render window's Image
//! Processing tab), rendered by tetopath (PF2/PF3) since 2026-12-12.
//!
//! Every layer here — Bloom, Glare, chromatic aberration, vignette,
//! fog, blur, sharpen, white balance, curve — is a tetopath post layer
//! now: the packet translates these saved values into tetopath items
//! and they apply inside the render, on the next render after a change.
//! (Bloom/Glare used to be applied host-side to the shown picture; that
//! code is gone, and the floating-point files therefore carry the
//! tetopath-processed picture like every other layer.)
//!
//! - Bloom: the parts brighter than Threshold, blurred into a soft glow
//!   (tetopath's mip pyramid between its spread pair).
//! - Glare: the same bright parts drawn out into streaks fanning from
//!   Angle over a half circle: Streaks rays, fading over Length.
//! - Lens Flare: tetopath's PF4 ghost family and a blade-shaped primary
//!   from the camera's aperture, driven by Strength, Extent and Threshold.
//!
//! Radius and Length are fractions of the picture's width (the glow
//! reaches the same share at any resolution). Intensity is the fraction
//! of the over-threshold light spread (100 % adds as much again);
//! tetopath caps its normalized power at 1, so higher authoring values
//! saturate there.
//!
//! PFX additions: HotPixels and Clamp layers, Warp RGB (provisional),
//! `.cube` LUT, Curve control-point lists, and the Bloom/Glare knobs
//! tetopath already parses (spread pair, spectral glow, film-size
//! scaling, glare angle blur and tint). Rows that are at their old-file
//! defaults are left out of the file and the packet.
use serde::{Deserialize, Serialize};

fn is_zero_f64(v: &f64) -> bool {
    *v == 0.0
}
fn is_true_bool(v: &bool) -> bool {
    *v
}
fn default_true_bool() -> bool {
    true
}
fn default_white_rgb() -> [f64; 3] {
    [1.0; 3]
}
fn is_white_rgb(v: &[f64; 3]) -> bool {
    *v == [1.0; 3]
}

pub use crate::render::curve_points::{
    CURVE_HUE_Y_RANGE, CURVE_MAX_COORDINATE, CURVE_MAX_HUE_X, CURVE_MAX_POINTS, CurvePoints,
};
pub use crate::render::denoise_settings::{
    DEFAULT_DENOISE_STRENGTH, DenoiseDevice, DenoiseGuides, DenoiseMethod, DenoiseQuality,
    DenoiseSettings,
};

/// The Streaks choices: rays around each bright point.
pub const STREAK_CHOICES: [u32; 4] = [2, 4, 6, 8];
/// Largest Intensity (as a factor; 10 = 1000 %).
pub const MAX_INTENSITY: f64 = 10.0;
/// Largest Threshold (linear brightness).
pub const MAX_THRESHOLD: f64 = 1000.0;
/// Bloom Radius range, as a fraction of the picture's width.
pub const RADIUS_RANGE: std::ops::RangeInclusive<f64> = 0.001..=1.0;
/// Glare Length range, as a fraction of the picture's width.
pub const LENGTH_RANGE: std::ops::RangeInclusive<f64> = 0.005..=2.0;
/// Lens Flare Extent range: tetopath PF4's overall flare length and
/// ghost spacing, one scalar.
pub const FLARE_EXTENT_RANGE: std::ops::RangeInclusive<f64> = 0.25..=4.0;
/// Largest Lens Flare Threshold (linear brightness).
pub const FLARE_MAX_THRESHOLD: f64 = 1.0e6;
/// Depth-aware fog caps (tetopath PC4/PC7 `Fog` layer, mirrored so a
/// validated scene can never be refused by the packet reader).
pub const FOG_MAX_DENSITY: f64 = 1000.0;
/// Fog distance gate cap, world units.
pub const FOG_MAX_START: f64 = 1.0e6;
/// Fog height / height-falloff cap, world units (either sign for height).
pub const FOG_MAX_HEIGHT: f64 = 1.0e6;
/// Fog in-scatter colour component cap (HDR fog is legitimate).
pub const FOG_MAX_COLOR: f64 = 1.0e6;
/// Blur sigma cap, pixels (tetopath PC1 `Blur`; 0 is off).
pub const BLUR_MAX_SIGMA: f64 = 64.0;
/// Blur kernel radius cap, pixels (0 is tetopath's automatic radius).
pub const BLUR_MAX_RADIUS: u32 = 128;
/// Sharpen sigma floor, pixels (tetopath PC1 `Sharpen`).
pub const SHARPEN_MIN_SIGMA: f64 = 0.01;
/// Sharpen threshold cap, linear lightness (tetopath PC1).
pub const SHARPEN_MAX_THRESHOLD: f64 = 1.0e6;
/// White-balance (tetopath PC2/PC8) per-component range for the manual
/// white point: each component of the colour that maps to white.
pub const WHITE_BALANCE_MIN_COMPONENT: f64 = 0.001;
pub const WHITE_BALANCE_MAX_COMPONENT: f64 = 1000.0;
/// Grading-curve caps (tetopath PC2 `Curve`): exposure in stops either
/// way, and the per-channel power-curve (gamma) range.
pub const CURVE_MAX_EXPOSURE_STOPS: f64 = 8.0;
pub const CURVE_MAX_SATURATION: f64 = 2.0;
pub const CURVE_MIN_GAMMA: f64 = 0.1;
pub const CURVE_MAX_GAMMA: f64 = 10.0;

/// How tetopath's WhiteBalance layer picks its gains (design/14 PC8):
/// `Manual` maps the authored white point exactly to white; `Auto` is a
/// grey-world estimate over the film, scaled by the strength row.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub enum WhiteBalanceMode {
    #[default]
    Manual,
    Auto,
}

impl WhiteBalanceMode {
    pub const ALL: [Self; 2] = [Self::Manual, Self::Auto];
    pub fn label(self) -> &'static str {
        match self {
            Self::Manual => "Manual",
            Self::Auto => "Auto",
        }
    }
    /// The name tetopath's `WhiteBalance.mode` channel takes.
    pub fn tetopath_name(self) -> &'static str {
        match self {
            Self::Manual => "manual",
            Self::Auto => "auto",
        }
    }
    pub fn is_auto(self) -> bool {
        self == Self::Auto
    }
}

/// Bloom: a soft glow around bright parts of the picture.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct Bloom {
    pub enabled: bool,
    /// Linear brightness where the glow starts (1 is white).
    pub threshold: f64,
    /// How much of the light over the threshold is spread into the glow.
    pub intensity: f64,
    /// How far the glow reaches, as a fraction of the picture's width.
    pub radius: f64,
    /// The glow's colour, linear RGB (white keeps the light's own colour).
    #[serde(default = "default_white_rgb", skip_serializing_if = "is_white_rgb")]
    pub tint: [f64; 3],
    /// Spread pair override (tetopath `spreadStart`/`spreadEnd`); 0 keeps
    /// the old Radius mapping (end = Radius, start = Radius / 1024).
    #[serde(default, skip_serializing_if = "is_zero_f64")]
    pub spread_start: f64,
    #[serde(default, skip_serializing_if = "is_zero_f64")]
    pub spread_end: f64,
    /// Rainbow energy over the mip chain (tetopath `spectralIntensity`).
    #[serde(default, skip_serializing_if = "is_zero_f64")]
    pub spectral_intensity: f64,
    /// Hue phase in mip units (tetopath `spectralShift`).
    #[serde(default, skip_serializing_if = "is_zero_f64")]
    pub spectral_shift: f64,
    /// Scale spreads with the film's long side (tetopath default on).
    #[serde(default = "default_true_bool", skip_serializing_if = "is_true_bool")]
    pub scale_with_film_size: bool,
}

impl Bloom {
    /// The spread pair the packet sends: explicit overrides when set,
    /// otherwise the old Radius mapping (end = Radius, start = end / 1024).
    pub fn effective_spreads(&self) -> (f64, f64) {
        let end = if self.spread_end > 0.0 {
            self.spread_end
        } else {
            self.radius
        };
        let start = if self.spread_start > 0.0 {
            self.spread_start
        } else {
            end / 1024.0
        };
        (start, end)
    }
}

impl Default for Bloom {
    fn default() -> Self {
        Self {
            enabled: false,
            threshold: 1.0,
            intensity: 0.5,
            radius: 0.05,
            tint: [1.0; 3],
            spread_start: 0.0,
            spread_end: 0.0,
            spectral_intensity: 0.0,
            spectral_shift: 0.0,
            scale_with_film_size: true,
        }
    }
}

/// Glare: straight streaks out of bright points (a star filter).
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct Glare {
    pub enabled: bool,
    /// Linear brightness where streaks start.
    pub threshold: f64,
    /// How much of the light over the threshold goes into the streaks.
    pub intensity: f64,
    /// Rays around each bright point: one of `STREAK_CHOICES`.
    pub streaks: u32,
    /// The first ray's direction, degrees counter-clockwise from the right.
    pub angle: f64,
    /// How far a streak reaches, as a fraction of the picture's width.
    pub length: f64,
    /// The streaks' colour, linear RGB.
    #[serde(default = "default_white_rgb", skip_serializing_if = "is_white_rgb")]
    pub tint: [f64; 3],
    /// Spread pair override; 0 keeps the old Length mapping.
    #[serde(default, skip_serializing_if = "is_zero_f64")]
    pub spread_start: f64,
    #[serde(default, skip_serializing_if = "is_zero_f64")]
    pub spread_end: f64,
    /// Rainbow energy over the mip chain (tetopath `spectralIntensity`).
    #[serde(default, skip_serializing_if = "is_zero_f64")]
    pub spectral_intensity: f64,
    /// Hue phase in mip units (tetopath `spectralShift`).
    #[serde(default, skip_serializing_if = "is_zero_f64")]
    pub spectral_shift: f64,
    /// Scale spreads with the film's long side (tetopath default on).
    #[serde(default = "default_true_bool", skip_serializing_if = "is_true_bool")]
    pub scale_with_film_size: bool,
    /// Total fan width of each ray, degrees (tetopath `angleBlur`, 0..180,
    /// default 4). 0 keeps every ray a single line.
    #[serde(
        default = "default_glare_angle_blur",
        skip_serializing_if = "is_glare_angle_blur_default"
    )]
    pub angle_blur: f64,
}

fn default_glare_angle_blur() -> f64 {
    4.0
}
fn is_glare_angle_blur_default(v: &f64) -> bool {
    *v == 4.0
}

impl Glare {
    /// The spread pair the packet sends: explicit overrides when set,
    /// otherwise the old Length mapping (end = Length, start = end / 1024).
    pub fn effective_spreads(&self) -> (f64, f64) {
        let end = if self.spread_end > 0.0 {
            self.spread_end
        } else {
            self.length
        };
        let start = if self.spread_start > 0.0 {
            self.spread_start
        } else {
            end / 1024.0
        };
        (start, end)
    }
}

impl Default for Glare {
    fn default() -> Self {
        Self {
            enabled: false,
            threshold: 2.0,
            intensity: 0.3,
            streaks: 4,
            angle: 45.0,
            length: 0.2,
            tint: [1.0; 3],
            spread_start: 0.0,
            spread_end: 0.0,
            spectral_intensity: 0.0,
            spectral_shift: 0.0,
            scale_with_film_size: true,
            angle_blur: 4.0,
        }
    }
}

/// Lens flare: tetopath's PF4 layer — a family of ghosts and a
/// blade-shaped primary highlight shaped by the render camera's aperture.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct LensFlare {
    pub enabled: bool,
    /// Linear brightness (after exposure) where the bright pass starts.
    /// 1 is white; lights and sun glints are often far brighter.
    pub threshold: f64,
    /// How much light the flare adds, 0..1. At 1 it carries as much light
    /// as the bright source; tetopath enforces that energy bound (PF4).
    pub strength: f64,
    /// Overall flare length and ghost spacing, tetopath's single extent
    /// scalar (`FLARE_EXTENT_RANGE`).
    pub extent: f64,
}

impl Default for LensFlare {
    fn default() -> Self {
        Self {
            enabled: false,
            threshold: 1.0,
            strength: 0.2,
            extent: 1.0,
        }
    }
}

/// Hot-pixel filter (tetopath `HotPixels`): a pixel brighter than
/// `threshold ×` its 3×3 neighbourhood median is replaced by that median.
/// Off is the exact identity.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct HotPixels {
    pub enabled: bool,
    /// A pixel is replaced when its value exceeds this multiple of the
    /// neighbourhood median (tetopath default 4).
    pub threshold: f64,
}

impl Default for HotPixels {
    fn default() -> Self {
        Self {
            enabled: false,
            threshold: 4.0,
        }
    }
}

impl HotPixels {
    pub fn is_default(&self) -> bool {
        *self == Self::default()
    }
}

/// Radiance clamp (tetopath `Clamp`): caps linear values at `max`.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct Clamp {
    pub enabled: bool,
    /// Largest linear value left in the film (tetopath default 8).
    pub max: f64,
}

impl Default for Clamp {
    fn default() -> Self {
        Self {
            enabled: false,
            max: 8.0,
        }
    }
}

impl Clamp {
    pub fn is_default(&self) -> bool {
        *self == Self::default()
    }
}

/// LUT post layer (tetopath `Lut`): a `.cube` table applied after Curve.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct Lut {
    pub enabled: bool,
    /// Blend weight 0..1 (0 is the identity).
    pub amount: f64,
    /// Authored `.cube` path, kept as written. A missing or malformed
    /// file is reported by tetopath's build, never silently ignored.
    pub file: String,
}

impl Default for Lut {
    fn default() -> Self {
        Self {
            enabled: false,
            amount: 1.0,
            file: String::new(),
        }
    }
}

impl Lut {
    pub fn is_default(&self) -> bool {
        *self == Self::default()
    }
}

/// How Warp RGB samples outside the film (provisional).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum WarpWrap {
    #[default]
    Clamp,
    Repeat,
    Reflect,
}

impl WarpWrap {
    pub const ALL: [Self; 3] = [Self::Clamp, Self::Repeat, Self::Reflect];
    pub fn label(self) -> &'static str {
        match self {
            Self::Clamp => "Clamp",
            Self::Repeat => "Repeat",
            Self::Reflect => "Reflect",
        }
    }
    pub fn tetopath_name(self) -> &'static str {
        match self {
            Self::Clamp => "clamp",
            Self::Repeat => "repeat",
            Self::Reflect => "reflect",
        }
    }
}

/// Warp RGB's extra displacement modifiers (provisional, own design).
/// Ranges mirror the tetopath reader and the panel rows.
pub const WARP_MAX_CHANNEL_SPREAD: f64 = 180.0;
pub const WARP_MAX_CHANNEL_PHASE: f64 = 1.0;
pub const WARP_MAX_RIPPLE: f64 = 1.0;
pub const WARP_RIPPLE_PERIOD_RANGE: std::ops::RangeInclusive<f64> = 0.01..=0.5;
pub const WARP_DEFAULT_RIPPLE_PERIOD: f64 = 0.08;
pub const WARP_MAX_RIPPLE_PHASE: f64 = 360.0;
pub const WARP_MAX_RIPPLE_FALLOFF: f64 = 4.0;

/// Warp RGB (provisional, PFX-3): displaces each channel along a
/// direction by the smoothed luminance gradient of the linear film,
/// weighted per channel. Off, amount 0 or all channel weights 0 are the
/// exact identity.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct WarpRgb {
    pub enabled: bool,
    /// Overall warp scale, 0..1 (0 is off).
    pub amount: f64,
    /// Per-channel displacement multipliers, 0..4 (0 leaves that channel
    /// unwarped; all three 0 is the identity).
    pub warp_red: f64,
    pub warp_green: f64,
    pub warp_blue: f64,
    /// Direction the channels are pushed toward, degrees (-360..360).
    pub direction: f64,
    /// Gradient smoothing in pixels (0..64; 0 uses the raw gradient).
    pub smoothing: f64,
    /// Sampling rule outside the film.
    pub wrap: WarpWrap,
    /// Rotates channel push directions apart, degrees (-180..180):
    /// red by -spread, green 0, blue +spread. 0 keeps them parallel.
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub channel_spread: f64,
    /// Shifts the ripple phase between channels, cycles (0..1):
    /// red by -phase, green 0, blue +phase. Inert while ripple is 0.
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub channel_phase: f64,
    /// Depth of the radial displacement-length modulation, 0..1
    /// (0 is off). The factor stays in [0, 1], so it never flips direction.
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub ripple: f64,
    /// Distance between ripple rings as a share of the film's long side,
    /// 0.01..0.5. Inert while ripple is 0.
    #[serde(skip_serializing_if = "is_warp_ripple_period_default")]
    pub ripple_period: f64,
    /// Phase offset of the ripple rings, degrees (0..360).
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub ripple_phase: f64,
    /// Exponential radial decay of the ripple depth, 0..4 (0 is uniform
    /// across the film). Inert while ripple is 0.
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub ripple_falloff: f64,
}

fn is_warp_ripple_period_default(v: &f64) -> bool {
    *v == WARP_DEFAULT_RIPPLE_PERIOD
}

impl Default for WarpRgb {
    fn default() -> Self {
        // A visible preset for the first time the switch is turned on:
        // blue is pushed furthest, red least, so the channels separate
        // like a lens fringe. The layer still starts switched off, so
        // default scenes and packets are unchanged. The extra modifiers
        // start neutral, so an old scene's Warp RGB pixels and packet do
        // not move.
        Self {
            enabled: false,
            amount: 0.25,
            warp_red: 0.5,
            warp_green: 1.0,
            warp_blue: 1.5,
            direction: 0.0,
            smoothing: 1.0,
            wrap: WarpWrap::Clamp,
            channel_spread: 0.0,
            channel_phase: 0.0,
            ripple: 0.0,
            ripple_period: WARP_DEFAULT_RIPPLE_PERIOD,
            ripple_phase: 0.0,
            ripple_falloff: 0.0,
        }
    }
}

impl WarpRgb {
    pub fn is_default(&self) -> bool {
        *self == Self::default()
    }
    /// True when the layer cannot change any pixel.
    pub fn is_identity(&self) -> bool {
        !self.enabled
            || self.amount <= 0.0
            || (self.warp_red == 0.0 && self.warp_green == 0.0 && self.warp_blue == 0.0)
    }
    pub fn channel_weights(&self) -> [f64; 3] {
        [self.warp_red, self.warp_green, self.warp_blue]
    }
    /// True when every extra modifier (channel spread/phase and ripple)
    /// is at its neutral value, so old scenes keep their file version and
    /// packet bytes.
    pub fn modifiers_are_neutral(&self) -> bool {
        self.channel_spread == 0.0
            && self.channel_phase == 0.0
            && self.ripple == 0.0
            && self.ripple_period == WARP_DEFAULT_RIPPLE_PERIOD
            && self.ripple_phase == 0.0
            && self.ripple_falloff == 0.0
    }
}

/// The scene's post effects (`RenderSettings::post`, native version 68).
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct PostEffects {
    pub bloom: Bloom,
    pub glare: Glare,
    /// Lens flare ghosts and primary (tetopath PF4). Native version 100.
    pub lens_flare: LensFlare,
    /// Chromatic aberration amount, 0..1 (tetopath post layer; 0 off).
    pub chroma_amount: f64,
    /// Vignette strength, 0..1 (tetopath post layer; 0 off).
    pub vignette_strength: f64,
    /// Depth-aware fog density (tetopath post layer; 0 is off, tetopath's
    /// exact identity).
    pub fog_density: f64,
    /// Distance gate before the fog starts, world units (tetopath post).
    pub fog_start: f64,
    /// Linear in-scatter colour, components 0..`FOG_MAX_COLOR` (tetopath
    /// post; the default is tetopath's neutral grey).
    pub fog_color: [f64; 3],
    /// World-Y base where the fog density is full (tetopath post).
    pub fog_height: f64,
    /// Exponential height-falloff scale; 0 disables the height term
    /// (tetopath post; a positive value needs the position guide, which
    /// tetopath resolves itself).
    pub fog_height_falloff: f64,
    /// Gaussian blur sigma in pixels (tetopath PC1 `Blur`; 0 is off, its
    /// exact identity). Native version 99.
    pub blur_sigma: f64,
    /// Blur kernel radius cap in pixels; 0 is tetopath's automatic
    /// `ceil(3·sigma)`. Native version 99.
    pub blur_max_radius: u32,
    /// Unsharp-mask amount, 0..1 (tetopath PC1 `Sharpen`; 0 is off).
    /// Native version 99.
    pub sharpen_amount: f64,
    /// Unsharp blur sigma in pixels, 0.01..`BLUR_MAX_SIGMA`.
    pub sharpen_sigma: f64,
    /// Unsharp threshold: detail below this linear-light difference is
    /// suppressed. Native version 99.
    pub sharpen_threshold: f64,
    /// White-balance mode (tetopath PC8): manual white point or the
    /// grey-world auto estimate. Native version 99.
    pub white_balance_mode: WhiteBalanceMode,
    /// Manual white point: the linear colour that maps exactly to white,
    /// each component 0.001..1000. (1,1,1) is the identity. Native
    /// version 99.
    pub white_balance_color: [f64; 3],
    /// Auto white-balance strength, 0..1: 0 is the identity, 1 the full
    /// grey-world estimate. Inert in Manual mode. Native version 99.
    pub white_balance_strength: f64,
    /// Grading exposure in stops, -8..8 (tetopath PC2 `Curve`).
    /// Native version 99.
    pub curve_exposure: f64,
    /// Grading contrast around middle grey, -1..1. Native version 99.
    pub curve_contrast: f64,
    /// Saturation as a luma lerp, 0..2 (1 is the identity).
    /// Native version 99.
    pub curve_saturation: f64,
    /// Per-channel power curve (gamma), each 0.1..10 ((1,1,1) identity).
    /// Native version 99.
    pub curve_rgb: [f64; 3],
    /// Hot-pixel filter (tetopath `HotPixels`): a pixel above
    /// `threshold ×` its 3×3 neighbourhood median is replaced by the
    /// median. Off is the identity.
    #[serde(default, skip_serializing_if = "HotPixels::is_default")]
    pub hot_pixels: HotPixels,
    /// Radiance clamp (tetopath `Clamp`): caps linear values at `max`.
    #[serde(default, skip_serializing_if = "Clamp::is_default")]
    pub clamp: Clamp,
    /// LUT post layer (tetopath `Lut`, `.cube` 1D/3D): off is the
    /// identity. The authored path is kept as written; a missing or
    /// invalid file is reported by tetopath's build, never ignored.
    #[serde(default, skip_serializing_if = "Lut::is_default")]
    pub lut: Lut,
    /// Warp RGB (provisional, own tetopath layer): off or amount 0 is the
    /// exact identity.
    #[serde(default, skip_serializing_if = "WarpRgb::is_default")]
    pub warp_rgb: WarpRgb,
    /// Control-point curves (tetopath PC8 Curve): empty is the identity.
    #[serde(default, skip_serializing_if = "CurvePoints::is_empty")]
    pub curve_points: CurvePoints,
    #[serde(default, skip_serializing_if = "CurvePoints::is_empty")]
    pub curve_red: CurvePoints,
    #[serde(default, skip_serializing_if = "CurvePoints::is_empty")]
    pub curve_green: CurvePoints,
    #[serde(default, skip_serializing_if = "CurvePoints::is_empty")]
    pub curve_blue: CurvePoints,
    #[serde(default, skip_serializing_if = "CurvePoints::is_empty")]
    pub curve_hue: CurvePoints,
}

impl Default for PostEffects {
    fn default() -> Self {
        Self {
            bloom: Bloom::default(),
            glare: Glare::default(),
            lens_flare: LensFlare::default(),
            chroma_amount: 0.0,
            vignette_strength: 0.0,
            fog_density: 0.0,
            fog_start: 0.0,
            fog_color: [0.5, 0.5, 0.5],
            fog_height: 0.0,
            fog_height_falloff: 0.0,
            blur_sigma: 0.0,
            blur_max_radius: 0,
            sharpen_amount: 0.0,
            sharpen_sigma: 1.0,
            sharpen_threshold: 0.0,
            white_balance_mode: WhiteBalanceMode::Manual,
            white_balance_color: [1.0; 3],
            white_balance_strength: 1.0,
            curve_exposure: 0.0,
            curve_contrast: 0.0,
            curve_saturation: 1.0,
            curve_rgb: [1.0; 3],
            hot_pixels: HotPixels::default(),
            clamp: Clamp::default(),
            lut: Lut::default(),
            warp_rgb: WarpRgb::default(),
            curve_points: CurvePoints::default(),
            curve_red: CurvePoints::default(),
            curve_green: CurvePoints::default(),
            curve_blue: CurvePoints::default(),
            curve_hue: CurvePoints::default(),
        }
    }
}

impl PostEffects {
    pub fn is_default(&self) -> bool {
        *self == Self::default()
    }

    /// Validate the whole post stack: the original layers and grading
    /// rows plus the PFX additions (HotPixels, Clamp, LUT, Warp RGB,
    /// control-point curves and the extra Bloom/Glare knobs).
    pub fn validate(&self) -> crate::Result<()> {
        self.validate_layers_and_grading()?;
        self.validate_hot_and_clamp()?;
        self.validate_lut()?;
        self.validate_warp_rgb()?;
        self.validate_curves()?;
        self.validate_spectral_knobs()
    }

    fn validate_hot_and_clamp(&self) -> crate::Result<()> {
        if !(self.hot_pixels.threshold.is_finite() && self.hot_pixels.threshold > 0.0) {
            return Err("Hot Pixels Threshold must be greater than 0".into());
        }
        if !(self.clamp.max.is_finite() && self.clamp.max > 0.0) {
            return Err("Clamp Max must be greater than 0".into());
        }
        Ok(())
    }

    fn validate_lut(&self) -> crate::Result<()> {
        if !(self.lut.amount.is_finite() && (0.0..=1.0).contains(&self.lut.amount)) {
            return Err("LUT Amount must be 0 to 100 %".into());
        }
        if self.lut.enabled && self.lut.file.trim().is_empty() {
            return Err("LUT File must be set while LUT is on".into());
        }
        Ok(())
    }

    fn validate_warp_rgb(&self) -> crate::Result<()> {
        let w = &self.warp_rgb;
        if !(w.amount.is_finite() && (0.0..=1.0).contains(&w.amount)) {
            return Err("Warp RGB Amount must be 0 to 100 %".into());
        }
        for (label, v) in [
            ("Warp RGB Red", w.warp_red),
            ("Warp RGB Green", w.warp_green),
            ("Warp RGB Blue", w.warp_blue),
        ] {
            if !(v.is_finite() && (0.0..=4.0).contains(&v)) {
                return Err(format!("{label} must be 0 to 4"));
            }
        }
        if !(w.direction.is_finite() && (-360.0..=360.0).contains(&w.direction)) {
            return Err("Warp RGB Direction must be -360 to 360 degrees".into());
        }
        if !(w.smoothing.is_finite() && (0.0..=64.0).contains(&w.smoothing)) {
            return Err("Warp RGB Smoothing must be 0 to 64 pixels".into());
        }
        if !(w.channel_spread.is_finite()
            && (-WARP_MAX_CHANNEL_SPREAD..=WARP_MAX_CHANNEL_SPREAD).contains(&w.channel_spread))
        {
            return Err("Warp RGB Channel Spread must be -180 to 180 degrees".into());
        }
        if !(w.channel_phase.is_finite()
            && (0.0..=WARP_MAX_CHANNEL_PHASE).contains(&w.channel_phase))
        {
            return Err("Warp RGB Channel Phase must be 0 to 1 cycle".into());
        }
        if !(w.ripple.is_finite() && (0.0..=WARP_MAX_RIPPLE).contains(&w.ripple)) {
            return Err("Warp RGB Ripple must be 0 to 100 %".into());
        }
        if !(w.ripple_period.is_finite() && WARP_RIPPLE_PERIOD_RANGE.contains(&w.ripple_period)) {
            return Err("Warp RGB Ripple Period must be 0.01 to 0.5".into());
        }
        if !(w.ripple_phase.is_finite() && (0.0..=WARP_MAX_RIPPLE_PHASE).contains(&w.ripple_phase))
        {
            return Err("Warp RGB Ripple Phase must be 0 to 360 degrees".into());
        }
        if !(w.ripple_falloff.is_finite()
            && (0.0..=WARP_MAX_RIPPLE_FALLOFF).contains(&w.ripple_falloff))
        {
            return Err("Warp RGB Ripple Falloff must be 0 to 4".into());
        }
        Ok(())
    }

    fn validate_curves(&self) -> crate::Result<()> {
        for curve in [
            &self.curve_points,
            &self.curve_red,
            &self.curve_green,
            &self.curve_blue,
        ] {
            curve.validate_value_curve()?;
        }
        self.curve_hue.validate_hue_curve()
    }

    fn validate_spectral_knobs(&self) -> crate::Result<()> {
        let fine = |v: f64, lo: f64, hi: f64| v.is_finite() && (lo..=hi).contains(&v);
        for (label, start, end) in [
            ("Bloom", self.bloom.spread_start, self.bloom.spread_end),
            ("Glare", self.glare.spread_start, self.glare.spread_end),
        ] {
            if !(start.is_finite() && end.is_finite()) || start < 0.0 || end < 0.0 {
                return Err(format!("{label} Spread must be positive numbers"));
            }
            if start > 0.0 && end > 0.0 && end <= start {
                return Err(format!(
                    "{label} Spread End must be greater than Spread Start"
                ));
            }
        }
        let (bs, be) = self.bloom.effective_spreads();
        if !(bs > 0.0 && be > bs) {
            return Err("Bloom Spread End must be greater than Spread Start".into());
        }
        let (gs, ge) = self.glare.effective_spreads();
        if !(gs > 0.0 && ge > gs) {
            return Err("Glare Spread End must be greater than Spread Start".into());
        }
        for (label, intensity, shift) in [
            (
                "Bloom",
                self.bloom.spectral_intensity,
                self.bloom.spectral_shift,
            ),
            (
                "Glare",
                self.glare.spectral_intensity,
                self.glare.spectral_shift,
            ),
        ] {
            if !fine(intensity, 0.0, 1.0) {
                return Err(format!("{label} Spectral Intensity must be 0 to 100 %"));
            }
            if !fine(shift, -1.0e6, 1.0e6) {
                return Err(format!("{label} Spectral Shift must be -1e6 to 1e6"));
            }
        }
        if !fine(self.glare.angle_blur, 0.0, 180.0) {
            return Err("Glare Angle Blur must be 0 to 180 degrees".into());
        }
        Ok(())
    }

    fn validate_layers_and_grading(&self) -> crate::Result<()> {
        let fine = |v: f64, lo: f64, hi: f64| v.is_finite() && (lo..=hi).contains(&v);
        let tint = |t: &[f64; 3]| t.iter().all(|v| fine(*v, 0.0, 1e6));
        let (b, g) = (&self.bloom, &self.glare);
        if !fine(b.threshold, 0.0, MAX_THRESHOLD) || !fine(g.threshold, 0.0, MAX_THRESHOLD) {
            return Err(format!("Threshold must be 0 to {MAX_THRESHOLD}"));
        }
        if !fine(b.intensity, 0.0, MAX_INTENSITY) || !fine(g.intensity, 0.0, MAX_INTENSITY) {
            return Err(format!(
                "Intensity must be 0 to {} %",
                MAX_INTENSITY * 100.0
            ));
        }
        if !fine(b.radius, *RADIUS_RANGE.start(), *RADIUS_RANGE.end()) {
            return Err("Bloom Radius must be 0.1 to 100 % of the picture's width".into());
        }
        if !fine(g.length, *LENGTH_RANGE.start(), *LENGTH_RANGE.end()) {
            return Err("Glare Length must be 0.5 to 200 % of the picture's width".into());
        }
        if !STREAK_CHOICES.contains(&g.streaks) {
            return Err("Streaks must be 2, 4, 6 or 8".into());
        }
        if !g.angle.is_finite() {
            return Err("Glare Angle must be a number".into());
        }
        if !tint(&b.tint) || !tint(&g.tint) {
            return Err("Tint must be a colour with no negative parts".into());
        }
        let f = &self.lens_flare;
        if !fine(f.threshold, 0.0, FLARE_MAX_THRESHOLD) {
            return Err(format!(
                "Lens Flare Threshold must be 0 to {FLARE_MAX_THRESHOLD}"
            ));
        }
        if !fine(f.strength, 0.0, 1.0) {
            return Err("Lens Flare Strength must be 0 to 100 %".into());
        }
        if !fine(
            f.extent,
            *FLARE_EXTENT_RANGE.start(),
            *FLARE_EXTENT_RANGE.end(),
        ) {
            return Err(format!(
                "Lens Flare Extent must be {} to {}",
                FLARE_EXTENT_RANGE.start(),
                FLARE_EXTENT_RANGE.end()
            ));
        }
        if !fine(self.chroma_amount, 0.0, 1.0) {
            return Err("Chromatic Aberration must be 0 to 1".into());
        }
        if !fine(self.vignette_strength, 0.0, 1.0) {
            return Err("Vignette must be 0 to 1".into());
        }
        if !fine(self.fog_density, 0.0, FOG_MAX_DENSITY) {
            return Err(format!("Fog Density must be 0 to {FOG_MAX_DENSITY}"));
        }
        if !fine(self.fog_start, 0.0, FOG_MAX_START) {
            return Err(format!("Fog Start must be 0 to {FOG_MAX_START}"));
        }
        if !tint(&self.fog_color) {
            return Err("Fog Colour must be a colour with no negative parts".into());
        }
        if !fine(self.fog_height, -FOG_MAX_HEIGHT, FOG_MAX_HEIGHT) {
            return Err(format!(
                "Fog Height must be -{FOG_MAX_HEIGHT} to {FOG_MAX_HEIGHT}"
            ));
        }
        if !fine(self.fog_height_falloff, 0.0, FOG_MAX_HEIGHT) {
            return Err(format!("Fog Height Falloff must be 0 to {FOG_MAX_HEIGHT}"));
        }
        if !fine(self.blur_sigma, 0.0, BLUR_MAX_SIGMA) {
            return Err(format!("Blur Sigma must be 0 to {BLUR_MAX_SIGMA}"));
        }
        if self.blur_max_radius > BLUR_MAX_RADIUS {
            return Err(format!("Blur Max Radius must be 0 to {BLUR_MAX_RADIUS}"));
        }
        if !fine(self.sharpen_amount, 0.0, 1.0) {
            return Err("Sharpen Amount must be 0 to 1".into());
        }
        if !fine(self.sharpen_sigma, SHARPEN_MIN_SIGMA, BLUR_MAX_SIGMA) {
            return Err(format!(
                "Sharpen Sigma must be {SHARPEN_MIN_SIGMA} to {BLUR_MAX_SIGMA}"
            ));
        }
        if !fine(self.sharpen_threshold, 0.0, SHARPEN_MAX_THRESHOLD) {
            return Err(format!(
                "Sharpen Threshold must be 0 to {SHARPEN_MAX_THRESHOLD}"
            ));
        }
        // The manual white point is range-checked in both modes (tetopath
        // does the same), so an authored bad colour never passes silently.
        let white_ok = self
            .white_balance_color
            .iter()
            .all(|c| fine(*c, WHITE_BALANCE_MIN_COMPONENT, WHITE_BALANCE_MAX_COMPONENT));
        if !white_ok {
            return Err(format!(
                "White Point components must be {WHITE_BALANCE_MIN_COMPONENT} to {WHITE_BALANCE_MAX_COMPONENT}"
            ));
        }
        if !fine(self.white_balance_strength, 0.0, 1.0) {
            return Err("White Balance Strength must be 0 to 1".into());
        }
        if !fine(
            self.curve_exposure,
            -CURVE_MAX_EXPOSURE_STOPS,
            CURVE_MAX_EXPOSURE_STOPS,
        ) {
            return Err(format!(
                "Curve Exposure must be -{CURVE_MAX_EXPOSURE_STOPS} to {CURVE_MAX_EXPOSURE_STOPS} stops"
            ));
        }
        if !fine(self.curve_contrast, -1.0, 1.0) {
            return Err("Curve Contrast must be -1 to 1".into());
        }
        if !fine(self.curve_saturation, 0.0, CURVE_MAX_SATURATION) {
            return Err(format!(
                "Curve Saturation must be 0 to {CURVE_MAX_SATURATION}"
            ));
        }
        let gamma_ok = self
            .curve_rgb
            .iter()
            .all(|c| fine(*c, CURVE_MIN_GAMMA, CURVE_MAX_GAMMA));
        if !gamma_ok {
            return Err(format!(
                "Curve RGB values must be {CURVE_MIN_GAMMA} to {CURVE_MAX_GAMMA}"
            ));
        }
        Ok(())
    }
}

impl crate::Scene {
    /// Old files: a Final Color output's own Bloom (removed, Jason BG-Q2)
    /// becomes the scene's Bloom when the scene has none of its own, at
    /// the same threshold, full strength and about the same reach. Every
    /// output's old Bloom fields are then cleared, so nothing writes them.
    pub(crate) fn move_old_output_bloom(&mut self) {
        use crate::shader_tree::{NodeKind, OutputEffect};
        let fresh = crate::render_outputs::OutputSettings::default();
        let tree = &self.shader_tree;
        let finals: Vec<_> = tree
            .outputs
            .keys()
            .filter(|id| {
                matches!(
                    tree.get(**id).map(|n| &n.kind),
                    Some(NodeKind::RenderOutput(OutputEffect::FinalColor))
                )
            })
            .copied()
            .collect();
        let mut old = None;
        for (id, s) in &mut self.shader_tree.outputs {
            if finals.contains(id) && s.bloom && old.is_none() {
                old = Some((s.bloom_threshold, s.bloom_radius));
            }
            s.bloom = fresh.bloom;
            s.bloom_threshold = fresh.bloom_threshold;
            s.bloom_radius = fresh.bloom_radius;
        }
        let Some((threshold, radius)) = old else {
            return;
        };
        if self.render.post.bloom != Bloom::default() {
            return;
        }
        // The old radius was a share of the diagonal, a blur of about a
        // third of it; the new one is a share of the width reaching two
        // sigma. Measured on the render frame.
        let [w, h] = self.render.frame.map(|v| f64::from(v.max(1)));
        let reach = radius * (w * w + h * h).sqrt() * 2.0 / 3.0 / w;
        self.render.post.bloom = Bloom {
            enabled: true,
            threshold: threshold.clamp(0.0, MAX_THRESHOLD),
            intensity: 1.0,
            radius: reach.clamp(*RADIUS_RANGE.start(), *RADIUS_RANGE.end()),
            tint: [1.0; 3],
            ..Default::default()
        };
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn on() -> PostEffects {
        PostEffects {
            bloom: Bloom {
                enabled: true,
                ..Default::default()
            },
            glare: Glare {
                enabled: true,
                ..Default::default()
            },
            ..Default::default()
        }
    }

    #[test]
    fn validate_refuses_out_of_range_settings() {
        assert!(on().validate().is_ok());
        let bad: [fn(&mut PostEffects); 28] = [
            |p| p.bloom.threshold = -1.0,
            |p| p.glare.intensity = f64::NAN,
            |p| p.bloom.radius = 0.0,
            |p| p.glare.length = 5.0,
            |p| p.glare.streaks = 3,
            |p| p.bloom.tint = [1.0, -0.5, 1.0],
            |p| p.chroma_amount = 1.5,
            |p| p.vignette_strength = -0.5,
            |p| p.fog_density = -0.1,
            |p| p.fog_start = f64::NAN,
            |p| p.fog_color = [0.5, -1.0, 0.5],
            |p| p.fog_height = 2.0e6,
            |p| p.fog_height_falloff = -1.0,
            |p| p.blur_sigma = 65.0,
            |p| p.blur_max_radius = 129,
            |p| p.sharpen_amount = 1.5,
            |p| p.sharpen_sigma = 0.0,
            |p| p.sharpen_threshold = f64::NAN,
            |p| p.white_balance_color = [1.0, 0.0005, 1.0],
            |p| p.white_balance_strength = 1.5,
            |p| p.curve_exposure = 9.0,
            |p| p.curve_contrast = -1.5,
            |p| p.curve_saturation = 3.0,
            |p| p.curve_rgb = [1.0, 1.0, 0.05],
            |p| p.blur_sigma = f64::NAN,
            |p| p.lens_flare.threshold = -1.0,
            |p| p.lens_flare.strength = 1.5,
            |p| p.lens_flare.extent = 0.1,
        ];
        for f in bad {
            let mut p = on();
            f(&mut p);
            assert!(p.validate().is_err(), "{p:?}");
        }
    }

    /// The fog rows round-trip; a file saved before them loads with
    /// tetopath's neutral grey and fog off.
    #[test]
    fn fog_rows_round_trip_and_old_json_loads_grey() {
        let p = PostEffects {
            fog_density: 0.02,
            fog_start: 5.0,
            fog_height: 1.0,
            fog_height_falloff: 2.5,
            ..PostEffects::default()
        };
        let text = serde_json::to_string(&p).unwrap();
        let back: PostEffects = serde_json::from_str(&text).unwrap();
        assert_eq!(back, p);

        let mut v: serde_json::Value = serde_json::from_str(&text).unwrap();
        let obj = v.as_object_mut().unwrap();
        for k in [
            "fog_density",
            "fog_start",
            "fog_color",
            "fog_height",
            "fog_height_falloff",
        ] {
            obj.remove(k);
        }
        let old: PostEffects = serde_json::from_str(&v.to_string()).unwrap();
        assert_eq!(old.fog_density, 0.0);
        assert_eq!(old.fog_color, [0.5, 0.5, 0.5]);
    }

    /// The grading rows (blur, sharpen, white balance, curve) round-trip;
    /// a file saved before them loads with every layer at its identity.
    #[test]
    fn grading_rows_round_trip_and_old_json_loads_identity() {
        let p = PostEffects {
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
            ..PostEffects::default()
        };
        assert!(p.validate().is_ok());
        let text = serde_json::to_string(&p).unwrap();
        let back: PostEffects = serde_json::from_str(&text).unwrap();
        assert_eq!(back, p);

        let mut v: serde_json::Value = serde_json::from_str(&text).unwrap();
        let obj = v.as_object_mut().unwrap();
        for k in [
            "blur_sigma",
            "blur_max_radius",
            "sharpen_amount",
            "sharpen_sigma",
            "sharpen_threshold",
            "white_balance_mode",
            "white_balance_color",
            "white_balance_strength",
            "curve_exposure",
            "curve_contrast",
            "curve_saturation",
            "curve_rgb",
        ] {
            obj.remove(k);
        }
        let old: PostEffects = serde_json::from_str(&v.to_string()).unwrap();
        assert_eq!(old, PostEffects::default());
    }

    /// The Lens Flare rows round-trip; a file saved before them loads with
    /// the flare off.
    #[test]
    fn lens_flare_rows_round_trip_and_old_json_loads_off() {
        let p = PostEffects {
            lens_flare: LensFlare {
                enabled: true,
                threshold: 2.5,
                strength: 0.6,
                extent: 2.0,
            },
            ..PostEffects::default()
        };
        assert!(p.validate().is_ok());
        let text = serde_json::to_string(&p).unwrap();
        let back: PostEffects = serde_json::from_str(&text).unwrap();
        assert_eq!(back, p);

        let mut v: serde_json::Value = serde_json::from_str(&text).unwrap();
        v.as_object_mut().unwrap().remove("lens_flare");
        let old: PostEffects = serde_json::from_str(&v.to_string()).unwrap();
        assert_eq!(old.lens_flare, LensFlare::default());
        assert!(!old.lens_flare.enabled);
    }
}
