//! Bloom and Glare settings (`RenderSettings::post`): off in new and old
//! scenes, one undo step, save/reopen at native version 68, refused by a
//! version 67 reader, and invalid values refused.
use operandi_core::post_effects::PostEffects;
use operandi_core::*;

fn version(bytes: &[u8]) -> u64 {
    let doc: serde_json::Value = serde_json::from_slice(bytes).unwrap();
    doc["version"].as_u64().unwrap()
}

fn with_bloom_and_glare(e: &Editor) -> render_settings::RenderSettings {
    let mut s = e.scene.render.clone();
    s.post.bloom.enabled = true;
    s.post.bloom.radius = 0.1;
    s.post.bloom.tint = [1.0, 0.5, 0.25];
    s.post.glare.enabled = true;
    s.post.glare.streaks = 6;
    s.post.glare.angle = 15.0;
    s
}

#[test]
fn new_and_old_scenes_start_with_both_off_and_files_leave_them_out() {
    let mut e = Editor::default();
    e.scene.use_new_scene_render_settings();
    assert!(e.scene.render.post.is_default());
    assert!(!e.scene.render.post.bloom.enabled && !e.scene.render.post.glare.enabled);
    assert!(render_settings::RenderSettings::default().post.is_default());
    let bytes = persistence::encode(&e.scene).unwrap();
    assert!(!String::from_utf8_lossy(&bytes).contains("\"post\""));
    assert!(version(&bytes) < 68);
}

#[test]
fn a_change_is_one_undo_step_and_reopens() {
    let mut e = Editor::default();
    let before = e.scene.render.clone();
    let s = with_bloom_and_glare(&e);
    e.dispatch(Command::SetRenderSettings(s.clone())).unwrap();
    assert_eq!(e.scene.render, s);
    let bytes = persistence::encode(&e.scene).unwrap();
    assert_eq!(version(&bytes), 68);
    let back = persistence::decode(&bytes).unwrap();
    assert_eq!(back.render.post, s.post);
    assert_eq!(e.history.undo.last().unwrap().label, "Render Settings");
    e.dispatch(Command::Undo).unwrap();
    assert_eq!(e.scene.render, before);
    e.dispatch(Command::Redo).unwrap();
    assert_eq!(e.scene.render, s);
}

#[test]
fn a_version_67_file_with_them_is_refused() {
    let mut e = Editor::default();
    e.dispatch(Command::SetRenderSettings(with_bloom_and_glare(&e)))
        .unwrap();
    let bytes = persistence::encode(&e.scene).unwrap();
    let mut doc: serde_json::Value = serde_json::from_slice(&bytes).unwrap();
    doc["version"] = 67.into();
    let old = serde_json::to_vec(&doc).unwrap();
    let err = persistence::decode(&old).unwrap_err();
    assert!(err.contains("68"), "{err}");
}

/// BG-Q2: the Final Color output's own Bloom is gone. An old file's
/// becomes the scene's Bloom, and is never written back to the output.
#[test]
fn an_old_files_output_bloom_becomes_the_scenes_bloom() {
    let mut e = Editor::default();
    e.scene.use_new_scene_render_settings();
    let id = e
        .scene
        .shader_tree
        .render_outputs()
        .into_iter()
        .find(|o| o.effect == shader_tree::OutputEffect::FinalColor)
        .expect("a new scene has a Final Color output")
        .id;
    let bytes = persistence::encode(&e.scene).unwrap();
    let mut doc: serde_json::Value = serde_json::from_slice(&bytes).unwrap();
    doc["version"] = 55.into();
    // A scene with the starting tree leaves it out of the file.
    if doc["scene"]["shader_tree"].is_null() {
        doc["scene"]["shader_tree"] = serde_json::to_value(&e.scene.shader_tree).unwrap();
    }
    let outputs = &mut doc["scene"]["shader_tree"]["outputs"];
    if outputs.is_null() {
        *outputs = serde_json::json!({});
    }
    let key = serde_json::to_value(id).unwrap().to_string();
    outputs[key.trim_matches('"')] =
        serde_json::json!({"bloom": true, "bloom_threshold": 2.0, "bloom_radius": 0.03});
    let old = serde_json::to_vec(&doc).unwrap();
    let scene = persistence::decode(&old).unwrap();
    let b = &scene.render.post.bloom;
    assert!(b.enabled);
    assert_eq!(b.threshold, 2.0);
    assert_eq!(b.intensity, 1.0);
    // 3 % of a 1920 × 1080 frame's diagonal, as a share of its width.
    assert!((b.radius - 0.0229).abs() < 1e-3, "{}", b.radius);
    assert!(!scene.shader_tree.output_settings(id).bloom);
    let again = persistence::encode(&scene).unwrap();
    let text = String::from_utf8_lossy(&again);
    assert!(!text.contains("bloom_threshold"));
    assert_eq!(version(&again), 68);
}

#[test]
fn invalid_values_are_refused_and_change_nothing() {
    let mut e = Editor::default();
    let before = e.scene.render.clone();
    let mut s = before.clone();
    s.post = PostEffects::default();
    s.post.glare.streaks = 5;
    assert!(e.dispatch(Command::SetRenderSettings(s)).is_err());
    let mut s = before.clone();
    s.post.bloom.intensity = -1.0;
    assert!(e.dispatch(Command::SetRenderSettings(s)).is_err());
    assert_eq!(e.scene.render, before);
}

fn with_feature(e: &Editor, edit: impl FnOnce(&mut render_settings::RenderSettings)) -> Vec<u8> {
    let mut s = e.scene.render.clone();
    edit(&mut s);
    persistence::encode(&{
        let mut scene = e.scene.clone();
        scene.render = s;
        scene
    })
    .unwrap()
}

fn refused_at_version(bytes: &[u8], v: u32, needle: &str) {
    let mut doc: serde_json::Value = serde_json::from_slice(bytes).unwrap();
    doc["version"] = v.into();
    let old = serde_json::to_vec(&doc).unwrap();
    let err = persistence::decode(&old).unwrap_err();
    assert!(err.contains(needle), "{err}");
}

/// PFX-2..6: each persisted group bumps the native version only when it
/// holds a non-default value; an older reader refuses the file and names
/// the version; a round-trip keeps every field.
#[test]
fn pfx_groups_round_trip_and_older_readers_refuse_them() {
    use operandi_core::post_effects::{CurvePoints, DenoiseMethod, DenoiseQuality, WarpWrap};
    let e = Editor::default();
    type PersistedEdit = Box<dyn FnOnce(&mut render_settings::RenderSettings)>;
    let cases: Vec<(u32, &str, PersistedEdit)> = vec![
        (
            101,
            "101",
            Box::new(|s| {
                s.denoise_settings.method = DenoiseMethod::Atrous;
                s.denoise_settings.strength = 0.75;
                s.denoise_settings.quality = DenoiseQuality::High;
            }),
        ),
        (
            102,
            "102",
            Box::new(|s| {
                s.post.warp_rgb.enabled = true;
                s.post.warp_rgb.amount = 0.4;
                s.post.warp_rgb.wrap = WarpWrap::Repeat;
            }),
        ),
        (
            103,
            "103",
            Box::new(|s| {
                s.post.curve_points = CurvePoints::parse("0,0 1,0.9").unwrap();
            }),
        ),
        (
            104,
            "104",
            Box::new(|s| {
                s.post.lut.enabled = true;
                s.post.lut.amount = 0.5;
                s.post.lut.file = "looks/film.cube".into();
            }),
        ),
        (
            105,
            "105",
            Box::new(|s| {
                s.post.hot_pixels.enabled = true;
                s.post.hot_pixels.threshold = 12.0;
                s.post.clamp.enabled = true;
                s.post.clamp.max = 16.0;
                s.post.bloom.spread_start = 0.001;
                s.post.bloom.spread_end = 0.5;
                s.post.bloom.spectral_intensity = 0.25;
                s.post.bloom.spectral_shift = 2.0;
                s.post.bloom.scale_with_film_size = false;
                s.post.glare.spread_start = 0.002;
                s.post.glare.spread_end = 0.6;
                s.post.glare.spectral_intensity = 0.5;
                s.post.glare.spectral_shift = -1.0;
                s.post.glare.scale_with_film_size = false;
                s.post.glare.angle_blur = 12.0;
            }),
        ),
        (
            106,
            "106",
            Box::new(|s| {
                s.post.warp_rgb.enabled = true;
                s.post.warp_rgb.channel_spread = 120.0;
                s.post.warp_rgb.channel_phase = 0.25;
                s.post.warp_rgb.ripple = 0.8;
                s.post.warp_rgb.ripple_period = 0.12;
                s.post.warp_rgb.ripple_phase = 45.0;
                s.post.warp_rgb.ripple_falloff = 1.5;
            }),
        ),
    ];
    for (v, needle, edit) in cases {
        let bytes = with_feature(&e, edit);
        assert_eq!(version(&bytes), v as u64, "version {v}");
        if v == 102 {
            // A Warp RGB scene without the new modifiers keeps its old
            // version and writes none of the modifier fields.
            let text = String::from_utf8_lossy(&bytes);
            for key in [
                "channel_spread",
                "channel_phase",
                "ripple",
                "ripple_period",
                "ripple_phase",
                "ripple_falloff",
            ] {
                assert!(!text.contains(&format!("\"{key}\"")), "{key} written");
            }
        }
        let back = persistence::decode(&bytes).unwrap();
        if v == 102 {
            assert!(back.render.post.warp_rgb.modifiers_are_neutral());
        }
        let again = persistence::encode(&back).unwrap();
        assert_eq!(version(&again), v as u64, "reopen version {v}");
        refused_at_version(&bytes, v - 1, needle);
    }
}

/// PFX-1/6: a default scene writes no new post or denoise rows, and a
/// file saved before them loads at the same defaults.
#[test]
fn pfx_default_rows_stay_out_of_files_and_old_json_loads_them() {
    let mut e = Editor::default();
    e.scene.use_new_scene_render_settings();
    let bytes = persistence::encode(&e.scene).unwrap();
    let text = String::from_utf8_lossy(&bytes);
    for key in [
        "denoise_settings",
        "hot_pixels",
        "clamp",
        "lut",
        "warp_rgb",
        "curve_points",
        "curve_hue",
    ] {
        assert!(
            !text.contains(&format!("\"{key}\"")),
            "{key} written: {text}"
        );
    }
    assert!(version(&bytes) < 101);
    let back = persistence::decode(&bytes).unwrap();
    assert!(back.render.denoise_settings.is_default());
    assert_eq!(back.render.post, PostEffects::default());
}

/// PFX-2..6: boundary validation rejects bad values for every new group
/// before they can reach a file or a packet.
#[test]
fn pfx_new_rows_validate_their_ranges() {
    use operandi_core::post_effects::{CurvePoints, DenoiseSettings, WarpWrap};
    let mut e = Editor::default();
    let before = e.scene.render.clone();
    let bad: Vec<fn(&mut render_settings::RenderSettings)> = vec![
        |s| s.denoise_settings.strength = 1.5,
        |s| s.post.hot_pixels.threshold = 0.0,
        |s| s.post.clamp.max = -1.0,
        |s| {
            s.post.lut.enabled = true;
            s.post.lut.file.clear();
        },
        |s| s.post.lut.amount = 2.0,
        |s| s.post.warp_rgb.amount = 1.5,
        |s| s.post.warp_rgb.warp_red = 5.0,
        |s| s.post.warp_rgb.direction = 400.0,
        |s| s.post.warp_rgb.smoothing = 65.0,
        |s| s.post.warp_rgb.smoothing = f64::NAN,
        |s| s.post.warp_rgb.amount = f64::NAN,
        |s| s.post.warp_rgb.warp_red = f64::INFINITY,
        |s| s.post.warp_rgb.warp_green = f64::NAN,
        |s| s.post.warp_rgb.warp_blue = -0.5,
        |s| s.post.warp_rgb.direction = -400.0,
        |s| s.post.warp_rgb.direction = f64::NAN,
        |s| s.post.warp_rgb.smoothing = -1.0,
        |s| s.post.warp_rgb.channel_spread = 181.0,
        |s| s.post.warp_rgb.channel_spread = -181.0,
        |s| s.post.warp_rgb.channel_spread = f64::NAN,
        |s| s.post.warp_rgb.channel_phase = -0.1,
        |s| s.post.warp_rgb.channel_phase = 1.1,
        |s| s.post.warp_rgb.channel_phase = f64::INFINITY,
        |s| s.post.warp_rgb.ripple = -0.1,
        |s| s.post.warp_rgb.ripple = 1.1,
        |s| s.post.warp_rgb.ripple = f64::NAN,
        |s| s.post.warp_rgb.ripple_period = 0.009,
        |s| s.post.warp_rgb.ripple_period = 0.51,
        |s| s.post.warp_rgb.ripple_period = f64::INFINITY,
        |s| s.post.warp_rgb.ripple_phase = -1.0,
        |s| s.post.warp_rgb.ripple_phase = 361.0,
        |s| s.post.warp_rgb.ripple_phase = f64::NAN,
        |s| s.post.warp_rgb.ripple_falloff = -0.1,
        |s| s.post.warp_rgb.ripple_falloff = 4.1,
        |s| s.post.warp_rgb.ripple_falloff = f64::INFINITY,
        |s| s.post.curve_points = CurvePoints(vec![[1.0, 1.0], [1.0, 2.0]]),
        |s| s.post.curve_hue = CurvePoints(vec![[400.0, 0.0]]),
        |s| s.post.bloom.spread_start = 0.5,
        |s| s.post.glare.spread_start = -1.0,
        |s| s.post.glare.spectral_intensity = 1.5,
        |s| s.post.glare.spectral_shift = f64::INFINITY,
        |s| s.post.glare.angle_blur = 181.0,
        |s| s.post.curve_green = CurvePoints(vec![[0.0, 0.0]; 33]),
    ];
    for (i, edit) in bad.into_iter().enumerate() {
        let mut s = before.clone();
        edit(&mut s);
        assert!(
            e.dispatch(Command::SetRenderSettings(s)).is_err(),
            "bad case {i} accepted"
        );
        assert_eq!(e.scene.render, before, "case {i} changed the scene");
    }
    // Warp RGB boundary values are all accepted exactly as written.
    let mut edge = before.clone();
    edge.post.warp_rgb.enabled = true;
    edge.post.warp_rgb.amount = 1.0;
    edge.post.warp_rgb.warp_red = 4.0;
    edge.post.warp_rgb.warp_green = 0.0;
    edge.post.warp_rgb.warp_blue = 4.0;
    edge.post.warp_rgb.direction = -360.0;
    edge.post.warp_rgb.smoothing = 64.0;
    edge.post.warp_rgb.channel_spread = -180.0;
    edge.post.warp_rgb.channel_phase = 0.0;
    edge.post.warp_rgb.ripple = 1.0;
    edge.post.warp_rgb.ripple_period = 0.01;
    edge.post.warp_rgb.ripple_phase = 0.0;
    edge.post.warp_rgb.ripple_falloff = 0.0;
    assert!(e.dispatch(Command::SetRenderSettings(edge.clone())).is_ok());
    assert_eq!(e.scene.render.post.warp_rgb.direction, -360.0);
    edge.post.warp_rgb.direction = 360.0;
    edge.post.warp_rgb.smoothing = 0.0;
    edge.post.warp_rgb.amount = 0.0;
    edge.post.warp_rgb.channel_spread = 180.0;
    edge.post.warp_rgb.channel_phase = 1.0;
    edge.post.warp_rgb.ripple = 0.0;
    edge.post.warp_rgb.ripple_period = 0.5;
    edge.post.warp_rgb.ripple_phase = 360.0;
    edge.post.warp_rgb.ripple_falloff = 4.0;
    assert!(e.dispatch(Command::SetRenderSettings(edge)).is_ok());
    assert_eq!(e.scene.render.post.warp_rgb.direction, 360.0);
    assert_eq!(e.scene.render.post.warp_rgb.smoothing, 0.0);
    assert_eq!(e.scene.render.post.warp_rgb.channel_spread, 180.0);
    assert_eq!(e.scene.render.post.warp_rgb.channel_phase, 1.0);
    assert_eq!(e.scene.render.post.warp_rgb.ripple, 0.0);
    assert_eq!(e.scene.render.post.warp_rgb.ripple_period, 0.5);
    assert_eq!(e.scene.render.post.warp_rgb.ripple_phase, 360.0);
    assert_eq!(e.scene.render.post.warp_rgb.ripple_falloff, 4.0);

    // DenoiseSettings itself checks its strength, and every name maps
    // to tetopath's own.
    let d = DenoiseSettings::default();
    assert!(d.validate().is_ok());
    assert_eq!(d.packet_channels().len(), 1);
    let mut on = d.clone();
    on.method = operandi_core::post_effects::DenoiseMethod::Oidn;
    on.quality = operandi_core::post_effects::DenoiseQuality::Balanced;
    on.device = operandi_core::post_effects::DenoiseDevice::Metal;
    on.guides = operandi_core::post_effects::DenoiseGuides::Off;
    assert_eq!(
        on.packet_channels(),
        vec![
            ("method", "oidn".to_string()),
            ("quality", "balanced".to_string()),
            ("device", "metal".to_string()),
            ("guides", "off".to_string()),
        ]
    );
    // Warp identity conditions include off, amount 0 and all weights 0.
    let d = operandi_core::post_effects::WarpRgb::default();
    assert!(!d.enabled);
    assert_eq!(d.amount, 0.25);
    assert_eq!(d.channel_weights(), [0.5, 1.0, 1.5]);
    assert!(d.modifiers_are_neutral());
    assert_eq!(d.channel_spread, 0.0);
    assert_eq!(d.channel_phase, 0.0);
    assert_eq!(d.ripple, 0.0);
    assert_eq!(d.ripple_period, 0.08);
    assert_eq!(d.ripple_phase, 0.0);
    assert_eq!(d.ripple_falloff, 0.0);
    let mut w = operandi_core::post_effects::WarpRgb {
        enabled: true,
        amount: 1.0,
        ..Default::default()
    };
    assert!(!w.is_identity());
    w.channel_spread = 120.0;
    w.ripple = 1.0;
    assert!(!w.modifiers_are_neutral());
    assert!(!w.is_identity());
    w.warp_red = 0.0;
    w.warp_green = 0.0;
    w.warp_blue = 0.0;
    assert!(w.is_identity());
    assert_eq!(WarpWrap::Reflect.tetopath_name(), "reflect");
    let _ = e;
}
