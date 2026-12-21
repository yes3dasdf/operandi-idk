//! The Render window's Image Processing tab: every layer here
//! (operandi_core::post_effects) renders inside tetopath, so a change
//! appears on the next render, not on the shown picture.
//!
//! The settings are the scene's (`RenderSettings::post`, saved with it);
//! each change is one "Render Settings" undo step, a drag one step for the
//! whole drag (UIC-53), and runs the same setter as `render_settings_set`
//! (UIC-160/165). Only Final Color gets them: Depth, Normal and the other
//! data outputs stay true numbers (tetopath post applies to beauty).
use crate::Operandi;
use crate::form::Unit;
use crate::form::rows::{self, check_d, choice_d, number_keyed_d};
use crate::unavailable::Gate;
use eframe::egui::{self, Response, Ui};
use operandi_core::Command;
use operandi_core::post_effects::{
    BLUR_MAX_RADIUS, BLUR_MAX_SIGMA, Bloom, CURVE_MAX_EXPOSURE_STOPS, CURVE_MAX_GAMMA,
    CURVE_MAX_SATURATION, CURVE_MIN_GAMMA, Clamp, CurvePoints, FLARE_EXTENT_RANGE,
    FLARE_MAX_THRESHOLD, FOG_MAX_DENSITY, FOG_MAX_HEIGHT, FOG_MAX_START, Glare, HotPixels,
    LENGTH_RANGE, LensFlare, Lut, MAX_THRESHOLD, PostEffects, RADIUS_RANGE, SHARPEN_MAX_THRESHOLD,
    SHARPEN_MIN_SIGMA, STREAK_CHOICES, WARP_MAX_CHANNEL_PHASE, WARP_MAX_CHANNEL_SPREAD,
    WARP_MAX_RIPPLE, WARP_MAX_RIPPLE_FALLOFF, WARP_MAX_RIPPLE_PHASE, WARP_RIPPLE_PERIOD_RANGE,
    WarpRgb, WarpWrap, WhiteBalanceMode,
};

impl Operandi {
    /// The Image Processing tab.
    pub(crate) fn image_processing_tab(&mut self, ui: &mut Ui) {
        let before = self.editor.scene.render.clone();
        let mut s = before.clone();
        let other_output = self.render.shown.is_some();
        let mut changed = None::<Response>;
        egui::ScrollArea::vertical()
            .id_salt("iv-processing")
            .auto_shrink([false, false])
            .show(ui, |ui| {
                ui.spacing_mut().item_spacing.y = 2.;
                rows::scope(ui, "iv-processing", |ui| {
                    changed = self.post_sections(ui, &mut s);
                    if other_output {
                        rows::note(
                            ui,
                            "These layers apply to Final Color. Other outputs keep \
                             their own numbers.",
                        );
                    }
                });
            });
        self.apply_post_edit(ui, &before, s, changed);
    }

    /// Every post section against `s` (a clone of the scene's Render
    /// settings): the shared body of the Image Processing tab and the
    /// Preview's Post FX palette. Returns the aggregated change, if any.
    pub(crate) fn post_sections(
        &mut self,
        ui: &mut Ui,
        s: &mut operandi_core::render_settings::RenderSettings,
    ) -> Option<Response> {
        let defaults = PostEffects::default();
        let mut changed = None::<Response>;
        let mut note = |r: Response| {
            if r.changed() {
                changed = Some(match changed.take() {
                    Some(c) => c | r,
                    None => r,
                });
            }
        };
        // PFX-0: post layers are scene render settings, not mesh edits, so
        // they stay editable while a tool is live. Only dependent rows grey
        // out (UIC-117), with their own reasons.
        hot_pixels_section(ui, &mut s.post.hot_pixels, &defaults.hot_pixels, &mut note);
        clamp_section(ui, &mut s.post.clamp, &defaults.clamp, &mut note);
        warp_rgb_section(ui, &mut s.post.warp_rgb, &defaults.warp_rgb, &mut note);
        blur_section(ui, &mut s.post, &defaults, &mut note);
        bloom_section(ui, &mut s.post.bloom, &defaults.bloom, &mut note);
        lens_flare_section(ui, &mut s.post.lens_flare, &defaults.lens_flare, &mut note);
        glare_section(ui, &mut s.post.glare, &defaults.glare, &mut note);
        chroma_vignette_section(
            ui,
            &mut s.post.chroma_amount,
            &mut s.post.vignette_strength,
            &defaults,
            &mut note,
        );
        sharpen_section(ui, &mut s.post, &defaults, &mut note);
        white_balance_section(ui, &mut s.post, &defaults, &mut note);
        curve_section(ui, &mut s.post, &defaults, &mut note);
        lut_section(self, ui, &mut s.post.lut, &defaults.lut, &mut note);
        fog_section(ui, &mut s.post, &defaults, &mut note);
        changed
    }

    /// Commit an edit `post_sections` made to a clone of the Render
    /// settings, as one undo step per drag (UIC-53).
    pub(crate) fn apply_post_edit(
        &mut self,
        ui: &Ui,
        before: &operandi_core::render_settings::RenderSettings,
        s: operandi_core::render_settings::RenderSettings,
        changed: Option<Response>,
    ) {
        let gesture_state = &mut self.render.post_gesture;
        let Some(response) = changed else {
            if !ui.input(|i| i.pointer.any_down()) {
                *gesture_state = None;
            }
            return;
        };
        if &s == before {
            return;
        }
        let dragging = response.dragged() || ui.input(|i| i.pointer.any_down());
        let gesture = match *gesture_state {
            Some(g) if dragging => g,
            _ => crate::colour_field::next_gesture(),
        };
        *gesture_state = dragging.then_some(gesture);
        let previous = self.editor.history.undo_fold.replace(gesture);
        self.run(Command::SetRenderSettings(s));
        self.editor.history.undo_fold = previous;
    }
}

/// A colour row (UIC-58, UIC-110) with its status circle against
/// `default`. The field shows and takes sRGB numbers; the value is linear.
fn tint_row(
    ui: &mut Ui,
    key: &str,
    label: &str,
    value: &mut [f64; 3],
    default: [f64; 3],
    tip: &str,
) -> Response {
    rows::status(*value != default);
    let (rects, _) = rows::frame(ui, Some(label), tip);
    let row = crate::form::Row::colour(key, label, default).tip(tip);
    let mut v = crate::form::Value::Colour(*value);
    let mut response = rows::field(ui, rects.field, &row, &mut v, false);
    if let crate::form::Value::Colour(rgb) = v {
        *value = rgb;
    }
    if rows::take_reset() {
        *value = default;
        response.mark_changed();
    }
    response
}

/// A fraction shown as a percentage row.
#[allow(clippy::too_many_arguments)]
fn percent_row(
    ui: &mut Ui,
    key: &str,
    label: &str,
    value: &mut f64,
    default: f64,
    range: std::ops::RangeInclusive<f64>,
    tip: &str,
    note: &mut impl FnMut(Response),
) {
    let mut shown = *value * 100.;
    let r = number_keyed_d(
        ui,
        key,
        label,
        &mut shown,
        default * 100.,
        Unit::Percent,
        range.start() * 100.0..=range.end() * 100.,
        tip,
    );
    if r.changed() {
        *value = (shown / 100.).clamp(*range.start(), *range.end());
    }
    note(r);
}

/// PFX-4 control-point row: one text field holding tetopath's `"x,y
/// x,y ..."` form. The draft text is kept even while it is malformed so
/// the user can finish typing; only a valid list reaches the scene and
/// an invalid one shows the named parse error under the row.
fn curve_points_row(
    ui: &mut Ui,
    key: &str,
    label: &str,
    value: &mut CurvePoints,
    hue: bool,
    tip: &str,
    note: &mut impl FnMut(Response),
) {
    let id = ui.id().with(("curve-points", key));
    let stored = ui.data_mut(|d| d.get_temp::<(String, CurvePoints)>(id));
    let mut draft = match stored {
        Some((draft, previous)) if previous == *value => draft,
        _ => value.format_text(),
    };
    rows::status(!value.is_empty());
    let (rects, _) = rows::frame(ui, Some(label), tip);
    let row = crate::form::Row::text(key, label, "").tip(tip);
    let mut v = crate::form::Value::Text(draft.clone());
    let response = rows::field(ui, rects.field, &row, &mut v, false);
    if let crate::form::Value::Text(t) = v {
        draft = t;
    }
    let reset = rows::take_reset();
    if reset {
        draft.clear();
    }
    let mut committed = false;
    let mut error = None;
    if reset {
        if !value.is_empty() {
            *value = CurvePoints::default();
            committed = true;
        }
    } else {
        match CurvePoints::parse(&draft) {
            Ok(parsed) => {
                let check = if hue {
                    parsed.validate_hue_curve()
                } else {
                    parsed.validate_value_curve()
                };
                match check {
                    Ok(()) => {
                        if parsed != *value {
                            *value = parsed;
                            committed = true;
                        }
                    }
                    Err(e) => error = Some(e.to_string()),
                }
            }
            Err(e) => error = Some(e.to_string()),
        }
    }
    ui.data_mut(|d| d.insert_temp(id, (draft, value.clone())));
    if committed {
        let mut r = response;
        r.mark_changed();
        note(r);
    }
    if let Some(e) = error {
        rows::note(ui, &format!("{label}: {e}"));
    }
}

/// PFX-6 HotPixels: a pixel above Threshold times its 3×3 neighbourhood
/// median is replaced by that median.
fn hot_pixels_section(
    ui: &mut Ui,
    h: &mut HotPixels,
    d: &HotPixels,
    note: &mut impl FnMut(Response),
) {
    rows::section(ui, "Hot Pixels", false, |ui| {
        note(check_d(
            ui,
            "Hot Pixels",
            &mut h.enabled,
            d.enabled,
            "Replace stray hot pixels with their neighbourhood median (tetopath post: applies on render)",
        ));
        ui.gated_ui(
            crate::unavailable::unless(h.enabled, "Hot Pixels is off"),
            |ui| {
                note(number_keyed_d(
                    ui,
                    "Hot Pixel Threshold",
                    "Threshold",
                    &mut h.threshold,
                    d.threshold,
                    Unit::Scalar,
                    0.000_001..=1.0e6,
                    "A pixel is replaced when it is brighter than this multiple of its 3x3 neighbourhood median",
                ));
            },
        );
    });
}

/// PFX-6 Clamp: cap linear values at Max.
fn clamp_section(ui: &mut Ui, c: &mut Clamp, d: &Clamp, note: &mut impl FnMut(Response)) {
    rows::section(ui, "Clamp", false, |ui| {
        note(check_d(
            ui,
            "Clamp",
            &mut c.enabled,
            d.enabled,
            "Cap linear film values at Max (tetopath post: applies on render)",
        ));
        ui.gated_ui(
            crate::unavailable::unless(c.enabled, "Clamp is off"),
            |ui| {
                note(number_keyed_d(
                    ui,
                    "Clamp Max",
                    "Max",
                    &mut c.max,
                    d.max,
                    Unit::Scalar,
                    0.000_001..=1.0e6,
                    "Largest linear radiance left in the film",
                ));
            },
        );
    });
}

/// PFX-3 Warp RGB (provisional): displace each channel along the
/// smoothed luminance gradient of the linear film. Off or Amount 0 is
/// the exact identity.
fn warp_rgb_section(ui: &mut Ui, w: &mut WarpRgb, d: &WarpRgb, note: &mut impl FnMut(Response)) {
    rows::section(ui, "Warp RGB", false, |ui| {
        note(check_d(
            ui,
            "Warp RGB",
            &mut w.enabled,
            d.enabled,
            "Provisional: displace each colour channel along the film's luminance gradient (tetopath post: applies on render). Switched on, it starts at a subtle channel-separated fringe",
        ));
        ui.gated_ui(
            crate::unavailable::unless(w.enabled, "Warp RGB is off"),
            |ui| {
                percent_row(
                    ui,
                    "Warp Amount",
                    "Amount",
                    &mut w.amount,
                    d.amount,
                    0.0..=1.0,
                    "Overall displacement scale. 0 is the exact identity",
                    note,
                );
                note(number_keyed_d(
                    ui,
                    "Warp Red",
                    "Red",
                    &mut w.warp_red,
                    d.warp_red,
                    Unit::Scalar,
                    0.0..=4.0,
                    "Red channel displacement multiplier (0 leaves red unwarped)",
                ));
                note(number_keyed_d(
                    ui,
                    "Warp Green",
                    "Green",
                    &mut w.warp_green,
                    d.warp_green,
                    Unit::Scalar,
                    0.0..=4.0,
                    "Green channel displacement multiplier (0 leaves green unwarped)",
                ));
                note(number_keyed_d(
                    ui,
                    "Warp Blue",
                    "Blue",
                    &mut w.warp_blue,
                    d.warp_blue,
                    Unit::Scalar,
                    0.0..=4.0,
                    "Blue channel displacement multiplier (0 leaves blue unwarped)",
                ));
                note(number_keyed_d(
                    ui,
                    "Warp Direction",
                    "Direction",
                    &mut w.direction,
                    d.direction,
                    Unit::Angle,
                    -360.0..=360.0,
                    "Turns the gradient push direction, degrees",
                ));
                note(number_keyed_d(
                    ui,
                    "Warp Smoothing",
                    "Smoothing",
                    &mut w.smoothing,
                    d.smoothing,
                    Unit::Scalar,
                    0.0..=64.0,
                    "Box smoothing of the luminance gradient in pixels; 0 uses the raw gradient",
                ));
                let options: Vec<(WarpWrap, &str)> =
                    WarpWrap::ALL.iter().map(|v| (*v, v.label())).collect();
                note(choice_d(
                    ui,
                    "Warp Wrap",
                    &mut w.wrap,
                    &d.wrap,
                    &options,
                    "How samples outside the film are wrapped",
                ));
                warp_rgb_modifier_rows(ui, w, d, note);
            },
        );
        rows::note(
            ui,
            "Warp RGB is a provisional Operandi layer derived from the film itself; it renders through tetopath on the next render, not on this picture.",
        );
    });
}

/// Warp RGB's displacement modifiers: channel spread, radial ripple and the
/// ripple-only rows it gates (UIC-117).
fn warp_rgb_modifier_rows(
    ui: &mut Ui,
    w: &mut WarpRgb,
    d: &WarpRgb,
    note: &mut impl FnMut(Response),
) {
    note(number_keyed_d(
        ui,
        "Warp Channel Spread",
        "Channel Spread",
        &mut w.channel_spread,
        d.channel_spread,
        Unit::Angle,
        -WARP_MAX_CHANNEL_SPREAD..=WARP_MAX_CHANNEL_SPREAD,
        "Rotates the channel directions apart, degrees: red by -spread, green 0, blue by +spread",
    ));
    note(number_keyed_d(
        ui,
        "Warp Ripple",
        "Ripple",
        &mut w.ripple,
        d.ripple,
        Unit::Scalar,
        0.0..=WARP_MAX_RIPPLE,
        "Depth of the radial displacement-length ripple; 0 is off. The ring wave only weakens or strengthens the push, never flips it",
    ));
    ui.gated_ui(
        crate::unavailable::unless(w.ripple > 0.0, "Ripple is off"),
        |ui| {
            note(number_keyed_d(
                ui,
                "Warp Channel Phase",
                "Channel Phase",
                &mut w.channel_phase,
                d.channel_phase,
                Unit::Scalar,
                0.0..=WARP_MAX_CHANNEL_PHASE,
                "Shifts the ripple phase between channels, cycles: red by -phase, green 0, blue by +phase",
            ));
            note(number_keyed_d(
                ui,
                "Warp Ripple Period",
                "Ripple Period",
                &mut w.ripple_period,
                d.ripple_period,
                Unit::Scalar,
                WARP_RIPPLE_PERIOD_RANGE,
                "Distance between ripple rings as a share of the film's long side",
            ));
            note(number_keyed_d(
                ui,
                "Warp Ripple Phase",
                "Ripple Phase",
                &mut w.ripple_phase,
                d.ripple_phase,
                Unit::Angle,
                0.0..=WARP_MAX_RIPPLE_PHASE,
                "Moves the ripple rings relative to the film centre, degrees",
            ));
            note(number_keyed_d(
                ui,
                "Warp Ripple Falloff",
                "Ripple Falloff",
                &mut w.ripple_falloff,
                d.ripple_falloff,
                Unit::Scalar,
                0.0..=WARP_MAX_RIPPLE_FALLOFF,
                "Exponential radial decay of the ripple depth; 0 is uniform across the film",
            ));
        },
    );
}

fn bloom_section(ui: &mut Ui, b: &mut Bloom, d: &Bloom, note: &mut impl FnMut(Response)) {
    rows::section(ui, "Bloom", false, |ui| {
        // UIC-115: a checkbox row has no left label.
        note(check_d(
            ui,
            "Bloom",
            &mut b.enabled,
            d.enabled,
            "A soft glow around the brightest parts of the render, like light \
             spreading in a lens (tetopath post: applies on render)",
        ));
        // UIC-117: greyed, not hidden, while Bloom is off.
        ui.gated_ui(
            crate::unavailable::unless(b.enabled, "Bloom is off"),
            |ui| {
                note(number_keyed_d(
                    ui,
                    "Bloom Threshold",
                    "Threshold",
                    &mut b.threshold,
                    d.threshold,
                    Unit::Scalar,
                    0.0..=MAX_THRESHOLD,
                    "Brightness where the glow starts. 1 is white; lights and \
                     sun glints are often far brighter",
                ));
                percent_row(
                    ui,
                    "Bloom Intensity",
                    "Intensity",
                    &mut b.intensity,
                    d.intensity,
                    0.0..=1.0,
                    "How much of the light over the threshold spreads into the glow. \
                     100 % is tetopath's cap",
                    note,
                );
                percent_row(
                    ui,
                    "Bloom Radius",
                    "Radius",
                    &mut b.radius,
                    d.radius,
                    RADIUS_RANGE,
                    "How far the glow reaches, as a share of the picture's width, so \
                     it looks the same at any resolution",
                    note,
                );
                note(tint_row(
                    ui,
                    "Bloom Tint",
                    "Tint",
                    &mut b.tint,
                    d.tint,
                    "Linear colour multiplier for the glow; white keeps the source's colour",
                ));
                note(number_keyed_d(
                    ui,
                    "Bloom Spread Start",
                    "Spread Start",
                    &mut b.spread_start,
                    d.spread_start,
                    Unit::Scalar,
                    0.0..=16.0,
                    "Spread pair override as a share of the film length; 0 derives it from Radius",
                ));
                note(number_keyed_d(
                    ui,
                    "Bloom Spread End",
                    "Spread End",
                    &mut b.spread_end,
                    d.spread_end,
                    Unit::Scalar,
                    0.0..=16.0,
                    "Override end of the spread pair; 0 uses Radius. Must be greater than Spread Start",
                ));
                percent_row(
                    ui,
                    "Bloom Spectral",
                    "Spectral",
                    &mut b.spectral_intensity,
                    d.spectral_intensity,
                    0.0..=1.0,
                    "Rainbow energy over the glow's mip chain (0 is neutral)",
                    note,
                );
                note(number_keyed_d(
                    ui,
                    "Bloom Spectral Shift",
                    "Spectral Shift",
                    &mut b.spectral_shift,
                    d.spectral_shift,
                    Unit::Scalar,
                    -1.0e6..=1.0e6,
                    "Hue phase of the spectral glow in mip units",
                ));
                note(check_d(
                    ui,
                    "Bloom Scale With Film Size",
                    &mut b.scale_with_film_size,
                    d.scale_with_film_size,
                    "Scale the spread pair with the film's long side; off measures it against a 1000 px reference",
                ));
            },
        );
    });
}

fn lens_flare_section(
    ui: &mut Ui,
    f: &mut LensFlare,
    d: &LensFlare,
    note: &mut impl FnMut(Response),
) {
    rows::section(ui, "Lens Flare", false, |ui| {
        note(check_d(
            ui,
            "Lens Flare",
            &mut f.enabled,
            d.enabled,
            "Ghosts and a bright highlight from the brightest points, shaped \
             by the camera's aperture (tetopath post: applies on render)",
        ));
        // UIC-117: greyed, not hidden, while Lens Flare is off.
        ui.gated_ui(
            crate::unavailable::unless(f.enabled, "Lens Flare is off"),
            |ui| {
                note(number_keyed_d(
                    ui,
                    "Lens Flare Threshold",
                    "Threshold",
                    &mut f.threshold,
                    d.threshold,
                    Unit::Scalar,
                    0.0..=FLARE_MAX_THRESHOLD,
                    "Brightness where the flare starts. 1 is white; lights and \
                     sun glints are often far brighter",
                ));
                percent_row(
                    ui,
                    "Lens Flare Strength",
                    "Strength",
                    &mut f.strength,
                    d.strength,
                    0.0..=1.0,
                    "How much light the flare adds. 100 % carries as much as the \
                     bright source; tetopath caps it there",
                    note,
                );
                note(number_keyed_d(
                    ui,
                    "Lens Flare Extent",
                    "Extent",
                    &mut f.extent,
                    d.extent,
                    Unit::Scalar,
                    FLARE_EXTENT_RANGE,
                    "The flare's overall length and the spacing between its ghosts",
                ));
            },
        );
    });
}

fn glare_section(ui: &mut Ui, g: &mut Glare, d: &Glare, note: &mut impl FnMut(Response)) {
    rows::section(ui, "Glare", false, |ui| {
        note(check_d(
            ui,
            "Glare",
            &mut g.enabled,
            d.enabled,
            "Streaks out of the brightest points, like a star filter (tetopath \
             post: applies on render)",
        ));
        ui.gated_ui(
            crate::unavailable::unless(g.enabled, "Glare is off"),
            |ui| {
                note(number_keyed_d(
                    ui,
                    "Glare Threshold",
                    "Threshold",
                    &mut g.threshold,
                    d.threshold,
                    Unit::Scalar,
                    0.0..=MAX_THRESHOLD,
                    "Brightness where streaks start. 1 is white",
                ));
                percent_row(
                    ui,
                    "Glare Intensity",
                    "Intensity",
                    &mut g.intensity,
                    d.intensity,
                    0.0..=1.0,
                    "How much of the light over the threshold goes into the streaks. \
                     100 % is tetopath's cap",
                    note,
                );
                let labels: Vec<String> = STREAK_CHOICES.iter().map(|n| n.to_string()).collect();
                let options: Vec<(u32, &str)> = STREAK_CHOICES
                    .iter()
                    .zip(&labels)
                    .map(|(n, l)| (*n, l.as_str()))
                    .collect();
                note(choice_d(
                    ui,
                    "Streaks",
                    &mut g.streaks,
                    &d.streaks,
                    &options,
                    "Rays fanning from Angle over a half circle around each bright point",
                ));
                note(number_keyed_d(
                    ui,
                    "Glare Angle",
                    "Angle",
                    &mut g.angle,
                    d.angle,
                    Unit::Angle,
                    -360.0..=360.0,
                    "Turns the streaks. 0 ° puts the first ray to the right",
                ));
                percent_row(
                    ui,
                    "Glare Length",
                    "Length",
                    &mut g.length,
                    d.length,
                    LENGTH_RANGE,
                    "How far the streaks reach, as a share of the picture's width",
                    note,
                );
                note(tint_row(
                    ui,
                    "Glare Tint",
                    "Tint",
                    &mut g.tint,
                    d.tint,
                    "Linear colour multiplier for the streaks; white keeps the source's colour",
                ));
                note(number_keyed_d(
                    ui,
                    "Glare Spread Start",
                    "Spread Start",
                    &mut g.spread_start,
                    d.spread_start,
                    Unit::Scalar,
                    0.0..=16.0,
                    "Spread pair override as a share of the film length; 0 derives it from Length",
                ));
                note(number_keyed_d(
                    ui,
                    "Glare Spread End",
                    "Spread End",
                    &mut g.spread_end,
                    d.spread_end,
                    Unit::Scalar,
                    0.0..=16.0,
                    "Override end of the spread pair; 0 uses Length. Must be greater than Spread Start",
                ));
                percent_row(
                    ui,
                    "Glare Spectral",
                    "Spectral",
                    &mut g.spectral_intensity,
                    d.spectral_intensity,
                    0.0..=1.0,
                    "Rainbow energy over the streaks' mip chain (0 is neutral)",
                    note,
                );
                note(number_keyed_d(
                    ui,
                    "Glare Spectral Shift",
                    "Spectral Shift",
                    &mut g.spectral_shift,
                    d.spectral_shift,
                    Unit::Scalar,
                    -1.0e6..=1.0e6,
                    "Hue phase of the spectral streaks in mip units",
                ));
                note(check_d(
                    ui,
                    "Glare Scale With Film Size",
                    &mut g.scale_with_film_size,
                    d.scale_with_film_size,
                    "Scale the spread pair with the film's long side; off measures it against a 1000 px reference",
                ));
                note(number_keyed_d(
                    ui,
                    "Glare Angle Blur",
                    "Angle Blur",
                    &mut g.angle_blur,
                    d.angle_blur,
                    Unit::Angle,
                    0.0..=180.0,
                    "Total fan width of each ray in degrees; 0 keeps every ray a single line",
                ));
            },
        );
    });
}

/// Chromatic Aberration and Vignette: tetopath's own post layers (the
/// packet writes them; the host Bloom/Glare above stay host-side, so
/// these apply on the next render, not on the shown picture).
fn chroma_vignette_section(
    ui: &mut Ui,
    chroma: &mut f64,
    vignette: &mut f64,
    defaults: &PostEffects,
    note: &mut impl FnMut(Response),
) {
    rows::section(ui, "Chromatic Aberration and Vignette", false, |ui| {
        percent_row(
            ui,
            "Chroma Amount",
            "Chromatic Aberration",
            chroma,
            defaults.chroma_amount,
            0.0..=1.0,
            "Radial colour split growing toward the corners (tetopath \
                 post: applies on render)",
            note,
        );
        percent_row(
            ui,
            "Vignette Strength",
            "Vignette",
            vignette,
            defaults.vignette_strength,
            0.0..=1.0,
            "Darkens the corners (tetopath post: applies on render)",
            note,
        );
        rows::note(
            ui,
            "These render through tetopath: they appear in the next \
                 render, not on this picture.",
        );
    });
}

/// Gaussian blur: tetopath's PC1 spatial filter (linear light, before
/// the energy family). It renders in tetopath, so it applies on the next
/// render; the radius row greys out while Sigma is 0 (UIC-117).
fn blur_section(
    ui: &mut Ui,
    post: &mut PostEffects,
    d: &PostEffects,
    note: &mut impl FnMut(Response),
) {
    rows::section(ui, "Blur", false, |ui| {
        note(number_keyed_d(
            ui,
            "Blur Sigma",
            "Sigma",
            &mut post.blur_sigma,
            d.blur_sigma,
            Unit::Scalar,
            0.0..=BLUR_MAX_SIGMA,
            "Gaussian blur width in pixels. 0 is off (tetopath post: \
             applies on render)",
        ));
        ui.gated_ui(
            crate::unavailable::unless(post.blur_sigma > 0.0, "Set Sigma above 0 first"),
            |ui| {
                note(number_keyed_d(
                    ui,
                    "Blur Max Radius",
                    "Max Radius",
                    &mut post.blur_max_radius,
                    d.blur_max_radius,
                    Unit::Count,
                    0..=BLUR_MAX_RADIUS,
                    "Blur kernel radius cap in pixels. 0 is automatic \
                     (three times Sigma)",
                ));
            },
        );
        rows::note(
            ui,
            "Blur renders through tetopath: it appears in the next \
             render, not on this picture.",
        );
    });
}

/// Unsharp mask: tetopath's PC1 `Sharpen` layer, after Vignette in its
/// chain. Renders in tetopath; Sigma and Threshold grey out while the
/// Amount is 0 (UIC-117).
fn sharpen_section(
    ui: &mut Ui,
    post: &mut PostEffects,
    d: &PostEffects,
    note: &mut impl FnMut(Response),
) {
    rows::section(ui, "Sharpen", false, |ui| {
        percent_row(
            ui,
            "Sharpen Amount",
            "Amount",
            &mut post.sharpen_amount,
            d.sharpen_amount,
            0.0..=1.0,
            "Unsharp-mask strength. 0 is off (tetopath post: applies on \
             render)",
            note,
        );
        ui.gated_ui(
            crate::unavailable::unless(post.sharpen_amount > 0.0, "Set Amount above 0 first"),
            |ui| {
                note(number_keyed_d(
                    ui,
                    "Sharpen Sigma",
                    "Sigma",
                    &mut post.sharpen_sigma,
                    d.sharpen_sigma,
                    Unit::Scalar,
                    SHARPEN_MIN_SIGMA..=BLUR_MAX_SIGMA,
                    "Width of the detail blur being added back, in pixels",
                ));
                note(number_keyed_d(
                    ui,
                    "Sharpen Threshold",
                    "Threshold",
                    &mut post.sharpen_threshold,
                    d.sharpen_threshold,
                    Unit::Scalar,
                    0.0..=SHARPEN_MAX_THRESHOLD,
                    "Detail below this brightness difference is left \
                     unsharpened",
                ));
            },
        );
        rows::note(
            ui,
            "Sharpen renders through tetopath: it appears in the next \
             render, not on this picture.",
        );
    });
}

/// White balance: tetopath's PC2 manual white point and PC8 grey-world
/// auto estimate. The White Point row is Manual-only and the Strength
/// row Auto-only; each greys out with its reason in the other mode
/// (UIC-117). Renders in tetopath.
fn white_balance_section(
    ui: &mut Ui,
    post: &mut PostEffects,
    d: &PostEffects,
    note: &mut impl FnMut(Response),
) {
    rows::section(ui, "White Balance", false, |ui| {
        let options: Vec<(WhiteBalanceMode, &str)> = WhiteBalanceMode::ALL
            .iter()
            .map(|m| (*m, m.label()))
            .collect();
        note(choice_d(
            ui,
            "White Balance Mode",
            &mut post.white_balance_mode,
            &d.white_balance_mode,
            &options,
            "Manual maps the White Point colour exactly to white; Auto \
             estimates the balance from the picture itself (grey world)",
        ));
        ui.gated_ui(
            crate::unavailable::unless(!post.white_balance_mode.is_auto(), "Only in Manual mode"),
            |ui| {
                note(tint_row(
                    ui,
                    "White Point",
                    "White Point",
                    &mut post.white_balance_color,
                    d.white_balance_color,
                    "The linear colour that becomes white. (1, 1, 1) is off",
                ));
            },
        );
        ui.gated_ui(
            crate::unavailable::unless(post.white_balance_mode.is_auto(), "Only in Auto mode"),
            |ui| {
                percent_row(
                    ui,
                    "White Balance Strength",
                    "Strength",
                    &mut post.white_balance_strength,
                    d.white_balance_strength,
                    0.0..=1.0,
                    "How much of the Auto estimate to apply. 0 is off",
                    note,
                );
            },
        );
        rows::note(
            ui,
            "White Balance renders through tetopath: it appears in the \
             next render, not on this picture.",
        );
    });
}

/// Grading curve: tetopath's PC2 exposure/contrast/saturation/power
/// curve in linear light. Every default is the exact identity, so each
/// row stands alone. Renders in tetopath.
fn curve_section(
    ui: &mut Ui,
    post: &mut PostEffects,
    d: &PostEffects,
    note: &mut impl FnMut(Response),
) {
    rows::section(ui, "Curve", false, |ui| {
        note(number_keyed_d(
            ui,
            "Curve Exposure",
            "Exposure",
            &mut post.curve_exposure,
            d.curve_exposure,
            Unit::Scalar,
            -CURVE_MAX_EXPOSURE_STOPS..=CURVE_MAX_EXPOSURE_STOPS,
            "Exposure added in stops (+1 doubles the light) (tetopath \
             post: applies on render)",
        ));
        note(number_keyed_d(
            ui,
            "Curve Contrast",
            "Contrast",
            &mut post.curve_contrast,
            d.curve_contrast,
            Unit::Scalar,
            -1.0..=1.0,
            "Contrast slope around middle grey, in linear light",
        ));
        note(number_keyed_d(
            ui,
            "Curve Saturation",
            "Saturation",
            &mut post.curve_saturation,
            d.curve_saturation,
            Unit::Scalar,
            0.0..=CURVE_MAX_SATURATION,
            "Colour versus grey: 0 is black and white, 1 is the picture \
             as rendered, above 1 is more saturated",
        ));
        for i in 0..3 {
            let (key, label) = [
                ("Curve Red", "Red"),
                ("Curve Green", "Green"),
                ("Curve Blue", "Blue"),
            ][i];
            note(number_keyed_d(
                ui,
                key,
                label,
                &mut post.curve_rgb[i],
                d.curve_rgb[i],
                Unit::Scalar,
                CURVE_MIN_GAMMA..=CURVE_MAX_GAMMA,
                "Per-channel power curve: above 1 lifts that channel's \
                 midtones, below 1 presses them down",
            ));
        }
        let point_tip = "Control points as 'x,y x,y ...' with strictly increasing x; \
                          empty is the identity";
        curve_points_row(
            ui,
            "Curve Master Points",
            "Master Points",
            &mut post.curve_points,
            false,
            point_tip,
            note,
        );
        curve_points_row(
            ui,
            "Curve Red Points",
            "Red Points",
            &mut post.curve_red,
            false,
            point_tip,
            note,
        );
        curve_points_row(
            ui,
            "Curve Green Points",
            "Green Points",
            &mut post.curve_green,
            false,
            point_tip,
            note,
        );
        curve_points_row(
            ui,
            "Curve Blue Points",
            "Blue Points",
            &mut post.curve_blue,
            false,
            point_tip,
            note,
        );
        curve_points_row(
            ui,
            "Curve Hue Points",
            "Hue Points",
            &mut post.curve_hue,
            true,
            "Hue shift control points as 'inputDegrees,shiftDegrees ...'; x 0..360 and y -360..360, strictly increasing x; empty is the identity",
            note,
        );
        rows::note(
            ui,
            "Curve renders through tetopath: it appears in the next \
             render, not on this picture.",
        );
    });
}

/// PFX-5 `.cube` LUT: tetopath's Lut layer after Curve. Off or Amount
/// 0 is the exact identity; an enabled layer with an empty path is a
/// named validation error, and a missing/invalid file is reported by
/// tetopath's build by name.
fn lut_section(
    app: &mut Operandi,
    ui: &mut Ui,
    l: &mut Lut,
    d: &Lut,
    note: &mut impl FnMut(Response),
) {
    rows::section(ui, "LUT", false, |ui| {
        note(check_d(
            ui,
            "LUT",
            &mut l.enabled,
            d.enabled,
            "Apply a .cube colour lookup table after Curve (tetopath post: applies on render)",
        ));
        ui.gated_ui(crate::unavailable::unless(l.enabled, "LUT is off"), |ui| {
            percent_row(
                ui,
                "LUT Amount",
                "Amount",
                &mut l.amount,
                d.amount,
                0.0..=1.0,
                "Blend weight of the lookup table; 0 is the identity",
                note,
            );
        });
        // The file row stays editable while LUT is off: the enable row
        // refuses an empty path, so the path has to be choosable first.
        note(rows::text_d(
            ui,
            "LUT File",
            &mut l.file,
            &d.file,
            "Path to a .cube file (1D or 3D), kept as written. A missing or invalid file is reported by name when rendered",
        ));
        if crate::option_row::button(ui, "Browse…")
            .on_hover_text("Choose a .cube lookup table file")
            .clicked()
        {
            let folder = std::path::Path::new(&l.file)
                .parent()
                .filter(|p| p.is_dir())
                .map(std::path::Path::to_path_buf)
                .or_else(crate::backdrop_ui::dirs_home)
                .unwrap_or_default();
            if !app.choose(
                crate::file_chooser::Choose::LutFile { folder },
                crate::file_chooser::Purpose::LutFile,
            ) {
                app.status = "No file panel is available to choose a LUT file".into();
            }
        }
        if l.file.trim().is_empty() {
            rows::note(ui, "LUT File must be set before LUT can be turned on.");
        }
        rows::note(
            ui,
            "LUT renders through tetopath: it appears in the next render, not \
             on this picture. Missing or invalid .cube files are reported by name.",
        );
    });
}

impl Operandi {
    /// PFX-5: a `.cube` chosen in the file panel becomes the LUT path as
    /// authored, through the same Render Settings undo step as typed edits.
    pub(crate) fn lut_file_chosen(&mut self, path: std::path::PathBuf) {
        let mut s = self.editor.scene.render.clone();
        s.post.lut.file = path.to_string_lossy().into_owned();
        if self.run_ok(Command::SetRenderSettings(s)) {
            self.status = "LUT file chosen".into();
        }
    }
}

/// Depth-aware fog: tetopath's own post layer (PC4 depth fog, PC7 height
/// falloff from the world-position guide). Like Chromatic Aberration it
/// renders in tetopath, so it applies on render, not to the shown
/// picture; the other rows grey out while the density is 0 (UIC-117).
fn fog_section(
    ui: &mut Ui,
    post: &mut PostEffects,
    d: &PostEffects,
    note: &mut impl FnMut(Response),
) {
    rows::section(ui, "Fog", false, |ui| {
        note(number_keyed_d(
            ui,
            "Fog Density",
            "Density",
            &mut post.fog_density,
            d.fog_density,
            Unit::Scalar,
            0.0..=FOG_MAX_DENSITY,
            "How quickly the picture fades with distance. 0 is off \
             (tetopath post: applies on render)",
        ));
        ui.gated_ui(
            crate::unavailable::unless(post.fog_density > 0.0, "Set Fog Density above 0 first"),
            |ui| {
                note(number_keyed_d(
                    ui,
                    "Fog Start",
                    "Start",
                    &mut post.fog_start,
                    d.fog_start,
                    Unit::Scalar,
                    0.0..=FOG_MAX_START,
                    "Distance before the fog starts, in metres",
                ));
                note(tint_row(
                    ui,
                    "Fog Colour",
                    "Fog Colour",
                    &mut post.fog_color,
                    d.fog_color,
                    "The linear colour the picture fades to. Values above \
                     1 are HDR in-scatter and are allowed",
                ));
                note(number_keyed_d(
                    ui,
                    "Fog Height",
                    "Height",
                    &mut post.fog_height,
                    d.fog_height,
                    Unit::Scalar,
                    -FOG_MAX_HEIGHT..=FOG_MAX_HEIGHT,
                    "World height where the fog is at full density, in \
                     metres (with Height Falloff)",
                ));
                note(number_keyed_d(
                    ui,
                    "Fog Height Falloff",
                    "Height Falloff",
                    &mut post.fog_height_falloff,
                    d.fog_height_falloff,
                    Unit::Scalar,
                    0.0..=FOG_MAX_HEIGHT,
                    "Exponential falloff scale above Height, in metres. \
                     0 disables the height term",
                ));
            },
        );
        rows::note(
            ui,
            "Fog renders through tetopath from each picture's depth: it \
             appears in the next render, not on this picture. The status \
             bar names the result (a missing depth guide is reported, \
             never silent).",
        );
    });
}
