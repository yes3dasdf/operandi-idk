//! One mapping from the Render item's post and denoise rows to
//! [`Settings`] (PFX-1). The Preview, final stills and packet tests all go
//! through here, so a new post field cannot reach one render path and
//! silently miss another.
use crate::Settings;
use operandi_core::render_settings::RenderSettings;
use operandi_core::scene::Scene;

/// Copy `scene.render.post` and the Render item's denoise settings into
/// `settings`. Preview-only overrides (its own samples, threshold, camera,
/// adaptive minimum and denoise master/method) are applied by the caller
/// after this.
pub fn apply_scene_post(scene: &Scene, settings: &mut Settings) {
    let r: &RenderSettings = &scene.render;
    let p = &r.post;

    settings.chroma_amount = p.chroma_amount;
    settings.vignette_strength = p.vignette_strength;

    settings.bloom_enabled = p.bloom.enabled;
    settings.bloom_threshold = p.bloom.threshold;
    settings.bloom_intensity = p.bloom.intensity;
    settings.bloom_radius = p.bloom.radius;
    settings.bloom_spread_start = p.bloom.spread_start;
    settings.bloom_spread_end = p.bloom.spread_end;
    settings.bloom_spectral_intensity = p.bloom.spectral_intensity;
    settings.bloom_spectral_shift = p.bloom.spectral_shift;
    settings.bloom_scale_with_film_size = p.bloom.scale_with_film_size;
    settings.bloom_tint = p.bloom.tint;

    settings.glare_enabled = p.glare.enabled;
    settings.glare_threshold = p.glare.threshold;
    settings.glare_intensity = p.glare.intensity;
    settings.glare_streaks = p.glare.streaks;
    settings.glare_angle = p.glare.angle;
    settings.glare_length = p.glare.length;
    settings.glare_spread_start = p.glare.spread_start;
    settings.glare_spread_end = p.glare.spread_end;
    settings.glare_spectral_intensity = p.glare.spectral_intensity;
    settings.glare_spectral_shift = p.glare.spectral_shift;
    settings.glare_scale_with_film_size = p.glare.scale_with_film_size;
    settings.glare_angle_blur = p.glare.angle_blur;
    settings.glare_tint = p.glare.tint;

    settings.flare_enabled = p.lens_flare.enabled;
    settings.flare_strength = p.lens_flare.strength;
    settings.flare_threshold = p.lens_flare.threshold;
    settings.flare_extent = p.lens_flare.extent;

    settings.fog_density = p.fog_density;
    settings.fog_start = p.fog_start;
    settings.fog_color = p.fog_color;
    settings.fog_height = p.fog_height;
    settings.fog_height_falloff = p.fog_height_falloff;

    settings.blur_sigma = p.blur_sigma;
    settings.blur_max_radius = p.blur_max_radius;
    settings.sharpen_amount = p.sharpen_amount;
    settings.sharpen_sigma = p.sharpen_sigma;
    settings.sharpen_threshold = p.sharpen_threshold;
    settings.white_balance_auto = p.white_balance_mode.is_auto();
    settings.white_balance_color = p.white_balance_color;
    settings.white_balance_strength = p.white_balance_strength;
    settings.curve_exposure = p.curve_exposure;
    settings.curve_contrast = p.curve_contrast;
    settings.curve_saturation = p.curve_saturation;
    settings.curve_rgb = p.curve_rgb;
    settings.curve_points = p.curve_points.clone();
    settings.curve_red = p.curve_red.clone();
    settings.curve_green = p.curve_green.clone();
    settings.curve_blue = p.curve_blue.clone();
    settings.curve_hue = p.curve_hue.clone();

    settings.hot_pixels = p.hot_pixels.enabled;
    settings.hot_pixel_threshold = p.hot_pixels.threshold;
    settings.clamp = p.clamp.enabled;
    settings.clamp_max = p.clamp.max;
    settings.lut = p.lut.enabled;
    settings.lut_amount = p.lut.amount;
    settings.lut_file = p.lut.file.clone();
    settings.warp_rgb = p.warp_rgb.enabled;
    settings.warp_amount = p.warp_rgb.amount;
    settings.warp_weights = p.warp_rgb.channel_weights();
    settings.warp_direction = p.warp_rgb.direction;
    settings.warp_smoothing = p.warp_rgb.smoothing;
    settings.warp_wrap = p.warp_rgb.wrap.tetopath_name().to_string();
    settings.warp_channel_spread = p.warp_rgb.channel_spread;
    settings.warp_channel_phase = p.warp_rgb.channel_phase;
    settings.warp_ripple = p.warp_rgb.ripple;
    settings.warp_ripple_period = p.warp_rgb.ripple_period;
    settings.warp_ripple_phase = p.warp_rgb.ripple_phase;
    settings.warp_ripple_falloff = p.warp_rgb.ripple_falloff;

    // The Render item's Denoise switch and its method/knobs. The Preview
    // overrides the master/method from its own settings afterwards.
    let d = &r.denoise_settings;
    settings.denoise = r.denoise;
    settings.denoise_method = d.method.tetopath_name().to_string();
    settings.denoise_strength = d.strength;
    settings.denoise_quality = d.quality.tetopath_name().to_string();
    settings.denoise_device = d.device.tetopath_name().to_string();
    settings.denoise_guides = d.guides.tetopath_name().to_string();
}
