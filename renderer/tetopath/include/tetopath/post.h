// tetopath — Phase 4 post stack and display transform.
//
// The renderer always produces linear HDR radiance; this module applies the
// user-arrangeable post layers in the fixed order recorded in
// docs/design/05-kernel-post.md:
//
//   Denoise -> HotPixels -> Clamp -> WarpRgb -> Blur -> Bloom -> LensFlare
//   -> Glare -> ChromaAberration -> Vignette -> Sharpen -> WhiteBalance
//   -> Curve -> Lut -> Fog -> exposure + tonemap(display) -> Dither -> quantize
//
// PF0 (docs/design/64) moved ChromaAberration after the energy family; PF2
// and PF3 fill the Bloom and Glare slots; PF7 adds Vignette after CA. PF8 puts
// Vignette and the CA procedural mask pin on the same device chain; denoise,
// hot pixels and clamp stay host-only. PC1 (docs/design/14 §5) adds the
// imager's spatial filters: Blur before the energy family and Sharpen after
// Vignette, both host-only in this slice. PC2 adds the grading layers
// WhiteBalance and Curve; PC3 adds the `.cube` LUT after Curve; PC4 adds the
// depth-aware Fog layer after Lut (host-only, consuming the depth guide).
// PC8 adds the imager authoring surface on those two grading layers:
// WhiteBalance auto (grey-world) mode and Curve control-point/hue curves.
//
// Kernel knobs (sampling/depth/GI clamp/exposure/display) live on
// `KernelSettings`; the effects themselves are items, never kernel knobs.
#pragma once
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "tetopath/atrous.h"
#include "tetopath/material.h"
#include "tetopath/scene.h"

namespace tetopath {

// PF2 bloom defaults (ours, anchored to the recorded spread pair in design/63
// §4). Spread values are proportions of a reference film length: with
// `scaleWithFilmSize` on the reference is `max(width, height)`, otherwise it is
// the fixed `bloom_reference_length` (1000 px). The pair below is the recorded
// "0.6·√2 → 614.4·√2 px on a 1000 px film" range, so its ratio is exactly 1024
// and the default chain is 11 mip levels (index 0..10).
inline constexpr double kBloomReferenceLength = 1000.0;
inline constexpr double kBloomDefaultSpreadStart =
    0.6 * 1.4142135623730951 / kBloomReferenceLength;
inline constexpr double kBloomDefaultSpreadEnd =
    614.4 * 1.4142135623730951 / kBloomReferenceLength;

// PF3 glare defaults (ours; the reference tooltips only fix the ray-spacing
// rule and a "5 rays" example, design/63 §4.1). `angleBlur` is the total fan
// width in degrees: 0 keeps every ray a single line.
inline constexpr int kGlareDefaultRayAmount = 5;
inline constexpr double kGlareDefaultAngleDegrees = 0.0;
inline constexpr double kGlareDefaultAngleBlurDegrees = 4.0;

// PF4 lens-flare defaults. `extent` is ours: one scalar drives both the ghost
// spacing along the flare axis and the primary-highlight radius (design/63
// §4.1 records the tooltip but not the direction).
inline constexpr double kFlareDefaultExtent = 1.0;

// PF7 vignette. Phase C scopes the layer to `strength`; the radial falloff and
// its smoothstep shape are ours (design/14 §5). The gain is floored at the
// 8-bit display quantum so a vignette can never blacken the frame edge to
// zero (upgradesplan R2 gate).
inline constexpr double kPostDisplayFloor = 1.0 / 255.0;

// PC1 imager spatial filters (docs/design/14 §5). Both use a separable
// Gaussian on linear light. `sigma` is in pixels (ours: the imager list fixes
// the filter families but not a film-relative radius); `maxRadius` caps the
// truncated kernel, and 0 means the automatic `ceil(3·sigma)`.
inline constexpr double kBlurMaxSigma = 64.0;
inline constexpr int kBlurMaxRadius = 128;

// PC2 grading layers (docs/design/14 §5). The white point maps exactly to
// (1,1,1); the curve pivots contrast around middle grey in linear light and
// applies a per-channel power curve last. All constants are ours: the imager
// list records only the familes and does not fix the math.
inline constexpr double kCurvePivot = 0.18;
inline constexpr double kCurveMaxExposureStops = 8.0;
inline constexpr double kCurveMinGamma = 0.1;
inline constexpr double kCurveMaxGamma = 10.0;

// PC8 imager authoring surface (docs/design/14 §5). WhiteBalance `mode=auto`
// is a grey-world estimate over the linear film (ours: the imager list names
// only "auto/manual"); `strength` raises the auto gains toward 1. Curve
// control points are authored as `"x,y x,y ..."` string channels and read
// back piecewise-linearly with flat extrapolation past the end points, so an
// absent/empty list is the exact identity. The hue curve maps hue degrees
// (x, 0..360) to a hue shift in degrees (y, -360..360). The point cap keeps
// a hostile scene string from forcing unbounded work.
inline constexpr int kCurveMaxPoints = 32;
inline constexpr double kCurveMaxCoordinate = 1.0e6;

// PC3 `.cube` LUT. The reader accepts the Resolve/Iridas text form: optional
// TITLE/DOMAIN_MIN/DOMAIN_MAX, then either `LUT_1D_SIZE n` with n RGB triples
// (one per-channel curve per triple) or `LUT_3D_SIZE n` with n³ red-fastest
// triples. Sizes are capped so a hostile file cannot force an unbounded
// allocation. `amount = 0` is the exact identity; the layer runs after Curve
// and before exposure/tonemap.
inline constexpr int kLutMax1dSize = 65536;
inline constexpr int kLutMax3dSize = 128;

// PC4 depth-aware fog (docs/design/14 §5). v1 is linear-light distance fog:
// `T = exp(-density · max(0, depth - start))` with the depth taken from the
// display stage's guide plane. `density` is per world unit and 0 is the exact
// identity; `start` delays extinction. A background pixel (depth 0) stays
// unfogged. PC7 adds optional exponential height falloff from the world-
// position guide: the distance travelled is scaled by
// `exp(-(hitY - height) / heightFalloff)`, so density decreases with height.
// `heightFalloff = 0` is the exact PC4 identity; a missing position plane with
// falloff enabled is a named identity, never a screen-space guess.
inline constexpr double kFogMaxDensity = 1000.0;
inline constexpr double kFogMaxStart = 1.0e6;
inline constexpr double kFogMaxHeight = 1.0e6;
inline constexpr double kFogMaxHeightFalloff = 1.0e6;

// PFX-3 provisional Warp RGB layer. It displaces each channel along the
// smoothed luminance gradient of the current linear film (the provisional
// contract is in docs/design/05-kernel-post.md §10). Off, amount 0 or all
// channel weights 0 are exact identities. Ranges mirror the host model and
// reader: amount 0..1, per-channel weight 0..4, direction -360..360 degrees,
// smoothing 0..64 pixels (0 = raw gradient), and wrap clamp/repeat/reflect.
inline constexpr double kWarpMaxAmount = 1.0;
inline constexpr double kWarpMaxChannelWeight = 4.0;
inline constexpr double kWarpMaxSmoothingPx = 64.0;
inline constexpr double kWarpMaxDirectionDegrees = 360.0;
// Extra displacement modifiers (provisional, own design): per-channel
// direction spread, per-channel ripple phase offset, and a radial ripple
// that modulates displacement length without flipping its direction.
inline constexpr double kWarpMaxChannelSpreadDegrees = 180.0;
inline constexpr double kWarpMaxChannelPhase = 1.0;
inline constexpr double kWarpMaxRipple = 1.0;
inline constexpr double kWarpDefaultRipplePeriod = 0.08;
inline constexpr double kWarpMinRipplePeriod = 0.01;
inline constexpr double kWarpMaxRipplePeriod = 0.5;
inline constexpr double kWarpMaxRipplePhaseDegrees = 360.0;
inline constexpr double kWarpMaxRippleFalloff = 4.0;
// Preset when the layer is switched on: a subtle channel-separated fringe
// (blue pushed furthest, red least). The layer still starts off.
inline constexpr double kWarpDefaultAmount = 0.25;
inline constexpr double kWarpDefaultRed = 0.5;
inline constexpr double kWarpDefaultGreen = 1.0;
inline constexpr double kWarpDefaultBlue = 1.5;
// Gradient scale, film-relative: the luminance gradient (per pixel) times
// the film's long side is the luminance change across the whole frame, and
// the displacement is that change times kWarpGradientScaleFrac of the long
// side, capped at kWarpMaxDisplacementFrac of it (before the amount and
// per-channel weights). Measuring the gradient per pixel instead (the first
// provisional cut) made the warp vanish at real render sizes: a smooth
// full-frame gradient has a near-zero per-pixel gradient, so at 100% amount
// the channels moved by hundredths of a pixel and nothing was visible in
// the Preview (reviewed 2026-12-21). Film-relative units keep the same
// picture warping the same way at any resolution, like Bloom's spread.
inline constexpr double kWarpGradientScaleFrac = 0.08;
inline constexpr double kWarpMaxDisplacementFrac = 0.025;
enum class WarpWrap { Clamp, Repeat, Reflect };

struct LutTable {
  bool is_3d = false;
  int size = 0;                    // 1D entries or 3D edge length
  Vec3 domain_min{0.0, 0.0, 0.0};
  Vec3 domain_max{1.0, 1.0, 1.0};
  std::vector<Vec3> entries;       // 3D: size³, red fastest
};

// PC8 control point. `x` is the curve input (linear-light value, or hue
// degrees for the hue curve); `y` is the output (mapped value, or hue shift
// in degrees). Points are sorted by strictly increasing `x` by construction
// in `parse_curve_points`.
struct CurvePoint {
  double x = 0.0;
  double y = 0.0;
};

struct PostSettings {
  // Kernel-settings block.
  double exposure = 1.0;
  // Display transform. The first three map to device `display_film` indices
  // 0/1/2; sRGB709, Filmic and AgX are host-only until the device tail mirrors
  // them (design/14 §5, PC5).
  std::string display = "sRGB";  // Linear, sRGB, ACES, sRGB709, Filmic, AgX
  bool dither = false;
  double dither_strength = 1.0;

  // Post-layer items. `enabled` is the item channel gate; a missing item is
  // a disabled layer.
  bool denoise = false;
  // 0 = raw, 1 = full denoised output. This is a blend weight, not a filter
  // strength; the old bilateral's sigma is an implementation detail.
  double denoise_strength = 0.5;
  // Denoise method. "auto" (default) preserves today's exact behavior:
  // OIDN, with the bilateral fallback when OIDN is not compiled in. "oidn" is
  // the same path made explicit; "atrous" runs the clean-room guided à-trous
  // CPU oracle (docs/design/37, docs/denoise-options.md arm E1). Unknown
  // values are rejected by build_post_settings.
  std::string denoise_method = "auto";
  // OIDN knobs. Unknown values are rejected by build_post_settings.
  std::string denoise_quality = "fast";  // fast, balanced, high
  std::string denoise_device = "auto";   // auto, cpu, metal
  // F5 feature-guide policy (docs/design/37 §6). "auto" keeps the historical
  // behavior: use the albedo/normal pair when the supervisor resolved it.
  // "on" keeps the request explicit, and "off" forces the color-only filter so
  // the feature-AOV vs color-only A/B is selectable without a rebuild. The
  // status line names an explicit color-only run.
  std::string denoise_guides = "auto";  // auto, on, off

  bool hot_pixels = false;
  double hot_pixel_threshold = 4.0;

  bool clamp = false;
  double clamp_max = 8.0;

  // PFX-3 provisional Warp RGB after Clamp and before Blur (see the
  // contract in docs/design/05-kernel-post.md §10).
  bool warp_rgb = false;
  double warp_amount = kWarpDefaultAmount;
  double warp_red = kWarpDefaultRed;
  double warp_green = kWarpDefaultGreen;
  double warp_blue = kWarpDefaultBlue;
  double warp_direction = 0.0;  // degrees
  double warp_smoothing = 1.0;  // pixels
  WarpWrap warp_wrap = WarpWrap::Clamp;
  double warp_channel_spread = 0.0;  // degrees, red -s / green 0 / blue +s
  double warp_channel_phase = 0.0;   // cycles, red -p / green 0 / blue +p
  double warp_ripple = 0.0;          // radial displacement-length depth
  double warp_ripple_period = kWarpDefaultRipplePeriod;  // share of extent
  double warp_ripple_phase = 0.0;    // degrees
  double warp_ripple_falloff = 0.0;  // exp(-falloff * radius / extent)

  // PC1 spatial filters. Blur sits after Clamp and before the energy family;
  // `sigma = 0` is the identity. `maxRadius = 0` selects `ceil(3·sigma)`.
  bool blur = false;
  double blur_sigma = 0.0;
  int blur_max_radius = 0;

  // PC1 unsharp mask after Vignette and before exposure/tonemap. `amount = 0`
  // is the identity; `threshold` is the absolute linear-light difference below
  // which the detail term is suppressed (ours; the imager list names only
  // "sigma + threshold").
  bool sharpen = false;
  double sharpen_amount = 0.0;
  double sharpen_sigma = 1.0;
  double sharpen_threshold = 0.0;

  // PF2 mip-pyramid bloom. `power` 0 is the identity gate; the item is absent
  // by default, and a present item with power 0 also leaves the film alone.
  bool bloom = false;
  double bloom_power = 0.0;
  // Spread values are proportions of the reference film length (see the
  // constants above). 0..1 is the authored range for start; end may exceed 1
  // because it is a proportion and not a clamp.
  double bloom_spread_start = kBloomDefaultSpreadStart;
  double bloom_spread_end = kBloomDefaultSpreadEnd;
  // Rainbow strength (0 = neutral accumulation) and hue phase in log2 mip
  // units. PF7 adds the recorded `shift += log2(image_length)` compensation
  // when the spread is film-relative (see `spectral_phase_mips`). The hue step
  // per level is ours (design/64 PF2/PF7).
  double bloom_spectral_intensity = 0.0;
  double bloom_spectral_shift = 0.0;
  // Glow colour multiplier, linear RGB (white is the identity).
  Vec3 bloom_tint{1.0, 1.0, 1.0};
  // Post-exposure luminance floor, same convention as LensFlare.
  double bloom_min_brightness = 1.0;
  // On: spreads scale with `max(width, height)`. Off: spreads are measured
  // against the fixed 1000 px reference length so the pixel span is stable.
  bool bloom_scale_with_film_size = true;

  // PF3 glare. Same spread/colorize/gate knobs as Bloom; `rayAmount` streaks
  // are spaced over a half circle from `angle`, and each streak fans by
  // `angleBlur` degrees. `power` 0 is the identity gate.
  bool glare = false;
  double glare_power = 0.0;
  int glare_ray_amount = kGlareDefaultRayAmount;
  double glare_angle = kGlareDefaultAngleDegrees;
  double glare_angle_blur = kGlareDefaultAngleBlurDegrees;
  double glare_spread_start = kBloomDefaultSpreadStart;
  double glare_spread_end = kBloomDefaultSpreadEnd;
  double glare_spectral_intensity = 0.0;
  double glare_spectral_shift = 0.0;
  // Streak colour multiplier, linear RGB (white is the identity).
  Vec3 glare_tint{1.0, 1.0, 1.0};
  double glare_min_brightness = 1.0;
  bool glare_scale_with_film_size = true;

  bool chroma_aberration = false;
  // PF1 normalized split: 0..1, where 1.0 shifts the red/blue taps by the
  // corner distance. The internal pixel mapping is ours (design/05 §3).
  double chroma_amount = 0.10;
  // PF5 uniform mask fallback. The observed CA layer carries a `texture` pin
  // that scales the radial split per pixel; a link into `ChromaAberration.mask`
  // resolves to `chroma_mask_texture` and takes precedence over this inline
  // value. 1.0 (or no texture) is the no-mask identity.
  double chroma_mask = 1.0;
  // Resolved mask texture from the graph input. `kind == kTextureNone` means
  // no link. Screen UV drives the procedural lookup (ours; the pin only
  // records that a mask exists).
  PlanTexture chroma_mask_texture;

  // PF7 vignette: a radial gain applied after CA, before exposure/tonemap.
  // `strength = 0` is the identity; the gain floor is kPostDisplayFloor.
  bool vignette = false;
  double vignette_strength = 0.0;

  // PC2 white balance after Sharpen and before Curve. `white_balance_color` is
  // the linear-light color that will become white; (1,1,1) is the identity.
  // PC8: `mode` is "manual" (default, the PC2 behaviour) or "auto" (grey-
  // world over the film at this slot, luminance preserving). `strength`
  // (0..1, auto only) raises the auto gains to that power, so 0 is the
  // identity and 1 the full estimate. In auto mode `color` is still range
  // checked when authored but does not affect output.
  bool white_balance = false;
  Vec3 white_balance_color{1.0, 1.0, 1.0};
  std::string white_balance_mode = "manual";  // manual, auto
  double white_balance_strength = 1.0;

  // PC2 grading curve after WhiteBalance. Exposure is in stops, contrast is a
  // linear-light slope around kCurvePivot, saturation is a luma lerp, and
  // `curve_rgb` is a per-channel power curve. Defaults are the identity.
  // PC8 adds control-point curves after saturation and before the power
  // curve: `curve_points` is the master curve (each channel value through
  // it), `curve_red/green/blue` the per-channel curves, and `curve_hue` the
  // hue->shift curve in degrees. Empty lists are the exact identity.
  bool curve = false;
  double curve_exposure = 0.0;
  double curve_contrast = 0.0;
  double curve_saturation = 1.0;
  Vec3 curve_rgb{1.0, 1.0, 1.0};
  std::vector<CurvePoint> curve_points;
  std::vector<CurvePoint> curve_red;
  std::vector<CurvePoint> curve_green;
  std::vector<CurvePoint> curve_blue;
  std::vector<CurvePoint> curve_hue;

  // PC3 LUT after Curve and before exposure/tonemap. `amount = 0` is the exact
  // identity. The table is parsed once by build_post_settings and shared across
  // publishes; a missing or empty `file` fails the build rather than silently
  // disabling the layer.
  bool lut = false;
  double lut_amount = 1.0;
  std::shared_ptr<const LutTable> lut_table;

  // PC4 depth-aware fog after Lut and before exposure/tonemap. `fog_color` is
  // the linear in-scatter radiance; `fog_density = 0` is the exact identity;
  // `fog_start` is a distance gate. The layer reads the depth guide and never
  // touches a depth-0 background pixel.
  bool fog = false;
  Vec3 fog_color{0.5, 0.5, 0.5};
  double fog_density = 0.0;
  double fog_start = 0.0;
  // PC7 height falloff. `fog_height` is the world-Y base where the density
  // multiplier is 1; `fog_height_falloff` is the exponential scale H. H <= 0
  // leaves the layer at the exact PC4 distance form.
  double fog_height = 0.0;
  double fog_height_falloff = 0.0;

  bool lens_flare = false;
  // PF1 normalized strength: 0..1. PF4 turns the "100% = as strong as the
  // bright source" sentence into an enforced energy bound; PF1 fixes the scale.
  double flare_strength = 0.2;
  // PF4 flare axis length / ghost spacing, one scalar (design/63 §4.1 G4).
  double flare_extent = kFlareDefaultExtent;
  // Post-exposure luminance floor: the bright pass compares
  // `exposure * luminance` against this value.
  double flare_min_brightness = 1.0;
  // Camera aperture copied by build_post_settings from the render camera
  // (KernelSettings.camera, else the first Camera). These shape the primary
  // highlight exactly like the DOF sampler: circle when blades == 0.
  double flare_aperture_aspect = 1.0;
  int flare_aperture_blades = 0;
  double flare_aperture_rotation = 0.0;     // degrees
  double flare_aperture_roundedness = 0.0;  // 0 = polygon, 1 = circle
};

// Read KernelSettings (exposure/display/dither) and the post-layer items.
// Unknown display names, duplicate layer items, and out-of-range knobs are
// errors — the same honesty contract as the material plan.
bool build_post_settings(const Scene& scene, PostSettings* out, std::string* err);

// PC4 fog transmittance. `depth <= 0` is background (full transmittance);
// non-positive density is the identity. PC7 adds optional height falloff:
// when `height_falloff > 0`, density is scaled by
// `exp(-(height - height_base) / height_falloff)` using the primary hit's
// world Y. Shared with tests so the CPU layer and any future device mirror use
// one formula.
inline double fog_transmittance(double depth, double density, double start,
                                double height = 0.0,
                                double height_base = 0.0,
                                double height_falloff = 0.0) {
  if (!(density > 0.0) || !(depth > 0.0)) return 1.0;
  const double travelled = depth > start ? depth - start : 0.0;
  double local = density;
  if (height_falloff > 0.0) {
    const double scale = std::exp(-(height - height_base) / height_falloff);
    local *= scale;
  }
  return std::exp(-local * travelled);
}

// True when the layer needs a depth plane to change output. Consumers that
// cannot supply one must report a named refusal instead of shipping a no-op.
inline bool post_requires_depth(const PostSettings& settings) {
  return settings.fog && settings.fog_density > 0.0;
}

// True when Fog needs the host-resolved world-position guide for height
// falloff. The supervisor requests it alongside depth; a frame without it is
// an identity, not a screen-space approximation.
inline bool post_requires_position(const PostSettings& settings) {
  return post_requires_depth(settings) && settings.fog_height_falloff > 0.0;
}

// ACES-family display transform. tetopath's own implementation of the public
// Narkowicz fit; exposed for anchor tests and documentation.
double aces_tonemap(double x);

// PC5 display transforms (docs/design/14 §5, docs/design/05 §4).
// `srgb709_encode` is the piecewise IEC 61966-2-1 transfer curve; legacy
// `sRGB` deliberately keeps its 1/2.2 power so existing images do not move.
// `filmic_encode` is the published Hable fit normalized to W = 11.2.
// `agx_encode_rgb` is our implementation of the published AgX transform
// (Rec.2020 inset, log range, default contrast polynomial, outset, 2.2
// gamma). It is RGB-coupled, so it takes the whole pixel rather than a scalar.
double srgb709_encode(double x);
double filmic_encode(double x);
Vec3 agx_encode_rgb(Vec3 linear_rgb);

// PF1 chromatic-aberration mapping: normalized amount (0..1) to the radial
// red/blue tap shift in pixels. 1.0 reaches the frame corner. Exposed so the
// knob contract is testable independent of the pixel loop.
double chroma_shift_px(double amount, int w, int h);

// PF7 spectral-shift compensation. When bloom/glare spreads are film-relative,
// the recorded stability formula adds `log2(image_length)` to the hue phase in
// mip units. `image_length` is normalized to `kBloomReferenceLength`, so a
// 1000 px film is the zero point and a 2× film adds exactly one mip step;
// turning `scaleWithFilmSize` off leaves the phase at the fixed reference.
// Bloom and glare share this helper. Exposed for the 2× A/B gate.
double spectral_phase_mips(double spectral_shift, int w, int h,
                           bool scale_with_film_size);

// PF7 vignette falloff in normalized frame coordinates (`nx`/`ny` are -1..1
// from the centre to each edge, so a corner is 1.0). The radial smoothstep is
// ours; exposed so the strength/floor contract is testable apart from pixels.
double vignette_falloff(double nx, double ny);

// PF7 vignette gain: `1 - strength × falloff`, clamped to
// `[kPostDisplayFloor, 1]`. Strength at or below 0 is the identity. The floor
// holds even for strength values above 1, so the layer can never quantize a
// lit pixel to zero.
double vignette_gain(double strength, double nx, double ny);

// PC1 spatial-filter contract helpers. `blur_radius_px` returns the truncated
// Gaussian support: `ceil(3·sigma)` when `max_radius <= 0`, otherwise the
// smaller of that and `max_radius`, capped at `kBlurMaxRadius`; sigma <= 0
// returns 0 (the identity). `sharpen_value` applies the unsharp term to one
// channel: `source + amount·(source - blurred)` when the absolute difference
// exceeds `threshold`, otherwise the source unchanged; the result is clamped
// to non-negative linear light. Both are exposed so the knob contract is
// testable apart from pixels.
int blur_radius_px(double sigma, int max_radius);
double sharpen_value(double source, double blurred, double amount,
                     double threshold);

// PC2 white-balance gain: the per-channel reciprocal of the chosen white
// point, so `white` maps exactly to (1,1,1). (1,1,1) is the identity. The
// parser rejects non-positive components.
Vec3 white_balance_gain(Vec3 white);

// PC2 grading helpers. `curve_grade` applies exposure (stops) and the
// linear-light contrast slope around kCurvePivot, clamping to non-negative
// radiance; `curve_gamma` applies the per-channel power curve. Saturation is a
// three-channel luma lerp in the layer, not a per-channel helper. Both helpers
// are exposed so the knob contract is testable apart from pixels.
double curve_grade(double value, double exposure, double contrast);
double curve_gamma(double value, double gamma);

// PC8 auto white balance: grey-world gains over `pixel_count` packed linear
// RGB pixels (non-finite samples are skipped per channel, negatives clamp
// to 0). The gain maps each channel mean to the Rec.709 luma of the means,
// so overall brightness is preserved; `strength` (clamped to 0..1) raises
// the gains to that power. A frame with no positive mean on any channel, or
// strength 0, returns the identity gain.
Vec3 auto_white_balance_gain(const float* rgb, size_t pixel_count,
                             double strength);

// PC8 picker core: the average linear colour of the `(2*radius+1)^2`
// neighbourhood around pixel (`x`, `y`), clipped to the frame — the white
// point a viewport picker writes into the manual `color` channel. Returns
// (1,1,1) when no finite positive sample falls in the neighbourhood.
Vec3 pick_white_point(const float* rgb, int w, int h, int x, int y,
                      int radius);

// PC8 control-point curves. `parse_curve_points` reads `"x,y x,y ..."`
// (whitespace separated, comma inside a pair); empty text yields an empty
// list. Malformed tokens, non-finite values, non-increasing `x`, and more
// than `kCurveMaxPoints` points are errors. `eval_curve_points` is
// piecewise-linear between points and flat past both ends; an empty list
// is the identity. `hue_shift_rgb` rotates one pixel's HSL hue by
// `shift_degrees` (achromatic pixels are unchanged). Exposed so the
// authoring contract is testable apart from pixels.
bool parse_curve_points(const std::string& text,
                        std::vector<CurvePoint>* out, std::string* err);
double eval_curve_points(const std::vector<CurvePoint>& points, double x);
Vec3 hue_shift_rgb(Vec3 rgb, double shift_degrees);

// PFX-3 Warp RGB helpers. `parse_warp_wrap` parses "clamp", "repeat" or
// "reflect"; `warp_wrap_coordinate` maps a continuous source coordinate into
// the frame under the chosen wrap; `warp_rgb_offset` turns the luminance
// gradient into a per-channel displacement in pixels (direction is degrees
// counter-clockwise from +x, amount and channel_weight scale it, the result
// magnitude is capped at `kWarpMaxDisplacementFrac` of `extent_px`, the
// film's long side in pixels, and a non-positive or non-finite extent gives
// no displacement);
// `warp_sample_channel` bilinearly samples one channel of a linear RGB image
// at a continuous source coordinate using the wrap rule (repeat tiles pixel
// centres with period `limit` per axis). The modifier helpers expose the
// fixed channel mapping (`channel_spread_deg`: -spread / 0 / +spread for
// red/green/blue; `channel_phase_deg`: -360p / 0 / +360p) and the radial
// ripple factor `1 - ripple * exp(-falloff * r) * 0.5 * (1 + sin(2πr/period
// + phase))`, where r is the focus radius as a share of the film's long side
// and the factor stays in [0, 1]; malformed inputs return the identity (no
// spread/phase, factor 1). These are exposed so the PFX-3 contract is
// testable apart from the full frame loop.
bool parse_warp_wrap(const std::string& text, WarpWrap* out);
double warp_wrap_coordinate(double v, int limit, WarpWrap wrap);
void warp_rgb_offset(double grad_x, double grad_y, double amount,
                     double channel_weight, double direction_deg,
                     double extent_px, double* dx, double* dy);
double warp_sample_channel(const float* src, int w, int h, double x, double y,
                           int channel, WarpWrap wrap);
double warp_rgb_channel_spread_deg(int channel, double spread_deg);
double warp_rgb_channel_phase_deg(int channel, double channel_phase);
double warp_rgb_ripple_factor(double radius_frac, double ripple,
                              double period_frac, double phase_deg,
                              double falloff);

// PC3 LUT helpers. `parse_cube_lut` reads the text form and reports the line
// and reason on malformed input; `load_cube_lut` reads a file with the same
// parser. `sample_lut` maps one linear RGB value through the table (clamped to
// the declared domain) with linear or trilinear interpolation. Exposed so the
// reader and interpolation contract are testable apart from pixels.
bool parse_cube_lut(const std::string& text, LutTable* out, std::string* err);
bool load_cube_lut(const std::string& path, LutTable* out, std::string* err);
Vec3 sample_lut(const LutTable& table, Vec3 value);

// PF2 bloom spread mapping: a proportion of the reference film length (see
// `kBloomReferenceLength`) to a pixel radius. With `scale_with_film_size` on
// the reference is `max(w, h)`, so a 2× frame doubles the pixel radius; with it
// off the reference is fixed, so the radius does not move.
double bloom_spread_px(double spread, int w, int h, bool scale_with_film_size);

// Number of mip levels for a spread pair: `ceil(log2(end/start)) + 1`, clamped
// to `[1, max_levels]`. `max_levels` is the frame's quarter-res halving depth.
int bloom_level_count(double spread_start, double spread_end, int max_levels);

// Frame's maximum bloom chain depth: quarter-res base plus halvings until the
// smaller level is 1×1, capped at 12 levels.
int bloom_mip_capacity(int w, int h);

// PF3 glare streak direction in degrees clockwise from horizontal:
// `angle + 180 * ray / ray_amount`, wrapped to [0, 360). The angles are
// therefore evenly spaced over the half circle the reference describes.
double glare_ray_angle_deg(double angle_deg, int ray, int ray_amount);

// Number of sub-rays used to realise `angle_blur_deg` of fan width. One sample
// means a single line (zero fan). The step is ours; the helper exists so the
// fan contract is testable without inspecting pixels.
int glare_fan_sample_count(double angle_blur_deg);

// PF4 aperture silhouette for the primary highlight. `nx`/`ny` are offsets
// from the highlight centre in units of the primary radius; `aspect` is the
// X:Y lens-disc ratio, `blades == 0` is a circle, and `roundedness` blends a
// regular polygon toward that circle. Returns a soft-edged 0..1 mask (the
// edge width is ours), exposed so the blade/rotation/aspect contract is
// testable without inspecting pixels.
double flare_aperture_weight(double nx, double ny, double aspect, int blades,
                             double rotation_deg, double roundedness);

// Reusable post scratch. The buffers are sized once per frame size; the first
// call for a size allocates, later calls reuse the same storage, so a
// progressive publish allocates nothing in steady state (docs/design/23 §3.3,
// P3). A workspace is not thread-safe and belongs to one render generation.
struct PostWorkspace {
  std::vector<float> work;           // w*h*3 linear working copy
  std::vector<float> scratch;        // w*h*3 layer snapshot
  std::vector<float> spatial_tmp;    // w*h*3 separable-filter intermediate
  std::vector<float> denoise_out;    // w*h*3 filtered copy (OIDN/fallback)
  std::vector<float> flare_low;      // (w/4)*(h/4)*3 bright pass
  std::vector<float> flare_scratch;  // (w/4)*(h/4)*3 blur snapshot
  // PF2 bloom pyramid: flat storage for the quarter-res base plus every
  // halved level, and one level-sized blur snapshot. Capacity covers the whole
  // halving chain, so a spread change never reallocates.
  std::vector<float> bloom_mips;
  std::vector<float> bloom_scratch;
  // PF3 glare slots. `glare_scratch` holds the quarter-res bright seed and
  // `glare_low` the accumulated streak field; the shared `bloom_mips` ladder
  // supplies the per-level inputs.
  std::vector<float> glare_low;
  std::vector<float> glare_scratch;
  // PF4 bright-source list for the blade-shaped primary. Flat entries of
  // (x, y, r, g, b) in quarter-res coordinates, capped at eight sources — far
  // below the 1/16-mip0 footprint bound in design/64 PF4.
  std::vector<float> flare_sources;
  // PFX-3 Warp RGB smoothed luminance plane (w*h floats).
  std::vector<float> warp_luma;

  // Scratch for the atrous denoise method. Guides are supplied per publish by
  // the supervisor (and retained for LM2 republish); a null or mismatched set
  // keeps the luminance-only path. The buffers are reserved with the
  // workspace so steady-state publishes allocate nothing.
  AtrousWorkspace atrous;

  // Last denoise result for the status line. Set by apply_layers; empty when
  // the layer has not run yet. Examples: "oidn metal fast 73.4 ms", "off",
  // "bilateral fallback: OIDN support was not compiled in".
  std::string denoise_status;

  // Last fog result for the status line (PC4). "off" when absent, "identity
  // (density 0)", "identity (depth guide unavailable)", or "depth" when the
  // layer ran with a depth plane. Named so a missing guide is never a silent
  // no-op.
  std::string fog_status;

  // Last white-balance result for the status line (PC8). "off" when absent,
  // "manual"/"auto" when a gain was applied, or a named identity such as
  // "identity (strength 0)"/"identity (neutral or zero frame)".
  std::string white_balance_status;

  // Post-processed linear film: a copy of the stack's output after the
  // linear-light layers and before exposure and the display encode. Filled
  // by `apply_post` only while `keep_post_linear` is set, so a host that
  // draws with its own view transform can show the denoised/bloomed film.
  // Left empty (and unsized) on the default path: no copy, no memory.
  std::vector<float> post_linear;
  bool keep_post_linear = false;

  // Sizes every buffer for a `w`x`h` frame. Sizes never shrink on a smaller
  // frame, so a repeat size is allocation-free. Returns true when the
  // workspace was already large enough for this size.
  bool reserve(int w, int h);

  // True when every buffer already has room for a `w`x`h` frame. The publish
  // gate uses this to prove steady-state reuse without instrumenting malloc.
  bool sized_for(int w, int h) const;

  size_t capacity_floats() const;
};

// Applies the stack and quantizes to 8-bit RGB (w*h*3 bytes).
void apply_post(const float* linear_rgb, int w, int h, const PostSettings& settings,
                unsigned char* out, PostWorkspace* workspace);

// Guided variants for the display-stage denoiser (docs/design/37 §4.2).
// `guides` carries the same-extent AOV planes (normal/depth/material/albedo/
// noise) for `method=atrous`; a null pointer or a mismatched extent keeps the
// luminance-only path. Guides never affect any other post layer. The plain
// overloads above are exactly `guides == nullptr`.
void apply_post(const float* linear_rgb, int w, int h, const PostSettings& settings,
                const AtrousGuides* guides, unsigned char* out,
                PostWorkspace* workspace);

// Same stack without quantization; the result is display-referred (0..1 for
// sRGB/ACES, potentially >1 for Linear). Used by the live view and tests.
void apply_post_float(const float* linear_rgb, int w, int h,
                      const PostSettings& settings, float* out,
                      PostWorkspace* workspace);

void apply_post_float(const float* linear_rgb, int w, int h,
                      const PostSettings& settings, const AtrousGuides* guides,
                      float* out, PostWorkspace* workspace);

// Bilinear resample of a tightly packed linear RGB image (`sw*sh*3` ->
// `dw*dh*3`). Edge-clamped, same sample mapping as the `display_film` kernel,
// so the host fallback of the F4 output upsampler matches the GPU linear path.
// `dst` must hold `dw*dh*3` floats and may not alias `src`.
void resize_bilinear_rgb(const float* src, int sw, int sh, float* dst, int dw,
                         int dh);

// Convenience overloads for one-shot callers (CLI, tests); they allocate a
// local workspace and are not used by the progressive publish path.
inline void apply_post(const float* linear_rgb, int w, int h,
                       const PostSettings& settings, unsigned char* out) {
  apply_post(linear_rgb, w, h, settings, out, nullptr);
}
inline void apply_post_float(const float* linear_rgb, int w, int h,
                             const PostSettings& settings, float* out) {
  apply_post_float(linear_rgb, w, h, settings, out, nullptr);
}
inline void apply_post(const float* linear_rgb, int w, int h,
                       const PostSettings& settings, const AtrousGuides* guides,
                       unsigned char* out) {
  apply_post(linear_rgb, w, h, settings, guides, out, nullptr);
}
inline void apply_post_float(const float* linear_rgb, int w, int h,
                             const PostSettings& settings,
                             const AtrousGuides* guides, float* out) {
  apply_post_float(linear_rgb, w, h, settings, guides, out, nullptr);
}

}  // namespace tetopath
