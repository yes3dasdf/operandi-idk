//! Bloom and Glare through the bridge: render_settings_get reports them,
//! render_settings_set changes them in one undo step, refusals change
//! nothing, and they are saved with the scene.
use operandi_mcp::{Bridge, protocol};
use serde_json::{Value, json};

fn call(b: &mut Bridge, name: &str, arguments: Value) -> Result<Value, String> {
    let r = protocol::handle(
        b,
        &json!({"jsonrpc": "2.0", "id": 1, "method": "tools/call",
                "params": {"name": name, "arguments": arguments}}),
    )
    .expect("a request gets a response");
    let result = &r["result"];
    if result["isError"] == json!(true) {
        Err(result["content"][0]["text"].as_str().unwrap().to_string())
    } else {
        Ok(result["structuredContent"].clone())
    }
}

fn get(b: &mut Bridge) -> Value {
    call(b, "render_settings_get", json!({})).unwrap()
}

#[test]
fn bloom_and_glare_are_read_set_undone_and_saved() {
    let mut b = Bridge::new();
    let got = get(&mut b);
    assert_eq!(got["bloom"], false);
    assert_eq!(got["glare"], false);
    assert_eq!(got["glare_streaks"], 4);
    assert_eq!(got["lens_flare"], false);
    assert_eq!(got["lens_flare_extent"], 1.0);
    assert!(
        got["units"]["bloom_radius"]
            .as_str()
            .unwrap()
            .contains("width")
    );
    call(
        &mut b,
        "render_settings_set",
        json!({"bloom": true, "bloom_threshold": 2.0, "bloom_intensity": 0.8,
               "bloom_radius": 0.1, "bloom_tint": [1.0, 0.5, 0.25],
               "glare": true, "glare_streaks": 6, "glare_angle": 0.5,
               "glare_length": 0.3, "glare_intensity": 0.2, "glare_threshold": 4.0,
               "glare_tint": [0.5, 0.5, 1.0],
               "lens_flare": true, "lens_flare_threshold": 2.5,
               "lens_flare_strength": 0.6, "lens_flare_extent": 2.0}),
    )
    .unwrap();
    let got = get(&mut b);
    assert_eq!(got["bloom"], true);
    assert_eq!(got["bloom_threshold"], 2.0);
    assert_eq!(got["bloom_intensity"], 0.8);
    assert_eq!(got["bloom_radius"], 0.1);
    assert_eq!(got["bloom_tint"], json!([1.0, 0.5, 0.25]));
    assert_eq!(got["glare"], true);
    assert_eq!(got["glare_streaks"], 6);
    assert!((got["glare_angle"].as_f64().unwrap() - 0.5).abs() < 1e-12);
    assert_eq!(got["glare_length"], 0.3);
    assert_eq!(got["glare_tint"], json!([0.5, 0.5, 1.0]));
    assert_eq!(got["lens_flare"], true);
    assert_eq!(got["lens_flare_threshold"], 2.5);
    assert_eq!(got["lens_flare_strength"], 0.6);
    assert_eq!(got["lens_flare_extent"], 2.0);
    let info = call(&mut b, "scene_info", json!({})).unwrap();
    assert_eq!(
        info["undo"].as_array().unwrap().last().unwrap(),
        "Render Settings"
    );
    // Refusals change nothing.
    for bad in [
        json!({"glare_streaks": 5}),
        json!({"bloom_radius": 0}),
        json!({"bloom_intensity": -1}),
        json!({"glare_tint": [1, 1]}),
        json!({"lens_flare_strength": 1.5}),
        json!({"lens_flare_extent": 0.1}),
    ] {
        assert!(
            call(&mut b, "render_settings_set", bad.clone()).is_err(),
            "{bad}"
        );
    }
    assert_eq!(get(&mut b)["glare_streaks"], 6);
    // Saved and read back.
    let dir = std::env::temp_dir().join(format!("operandi-post-effects-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("glow.opscene");
    call(&mut b, "scene_save", json!({"path": path})).unwrap();
    let mut c = Bridge::new();
    call(&mut c, "scene_load", json!({"path": path})).unwrap();
    assert_eq!(get(&mut c)["bloom_radius"], 0.1);
    assert_eq!(get(&mut c)["glare_streaks"], 6);
    assert_eq!(get(&mut c)["lens_flare_extent"], 2.0);
    let _ = std::fs::remove_dir_all(&dir);
    // Undo turns them off again.
    call(&mut b, "undo", json!({})).unwrap();
    assert_eq!(get(&mut b)["bloom"], false);
}

#[test]
fn warp_rgb_is_read_set_undone_saved_and_refuses_bad_values() {
    let mut b = Bridge::new();
    let got = get(&mut b);
    assert_eq!(got["warp_rgb"], false);
    assert_eq!(got["warp_amount"], 0.25);
    assert_eq!(got["warp_red"], 0.5);
    assert_eq!(got["warp_green"], 1.0);
    assert_eq!(got["warp_blue"], 1.5);
    assert_eq!(got["warp_direction"], 0.0);
    assert_eq!(got["warp_smoothing"], 1.0);
    assert_eq!(got["warp_wrap"], "Clamp");
    assert_eq!(got["warp_channel_spread"], 0.0);
    assert_eq!(got["warp_channel_phase"], 0.0);
    assert_eq!(got["warp_ripple"], 0.0);
    assert_eq!(got["warp_ripple_period"], 0.08);
    assert_eq!(got["warp_ripple_phase"], 0.0);
    assert_eq!(got["warp_ripple_falloff"], 0.0);
    assert!(
        got["units"]["warp_amount"]
            .as_str()
            .unwrap()
            .contains("0-1")
    );
    let near = |got: &Value, key: &str, want: f64| {
        assert!(
            (got[key].as_f64().unwrap() - want).abs() < 1e-12,
            "{key}: got {}, want {want}",
            got[key]
        );
    };
    call(
        &mut b,
        "render_settings_set",
        json!({"warp_rgb": true, "warp_amount": 0.4, "warp_red": 2.0,
               "warp_green": 0.5, "warp_blue": 3.0,
               "warp_direction": std::f64::consts::FRAC_PI_2,
               "warp_smoothing": 4.0, "warp_wrap": "repeat",
               "warp_channel_spread": 2.0 * std::f64::consts::FRAC_PI_3,
               "warp_channel_phase": 0.25, "warp_ripple": 0.8,
               "warp_ripple_period": 0.12,
               "warp_ripple_phase": std::f64::consts::FRAC_PI_4,
               "warp_ripple_falloff": 1.5}),
    )
    .unwrap();
    let got = get(&mut b);
    assert_eq!(got["warp_rgb"], true);
    assert_eq!(got["warp_amount"], 0.4);
    assert_eq!(got["warp_red"], 2.0);
    assert_eq!(got["warp_green"], 0.5);
    assert_eq!(got["warp_blue"], 3.0);
    // The bridge's angles are radians; the panel shows degrees.
    assert!((got["warp_direction"].as_f64().unwrap() - std::f64::consts::FRAC_PI_2).abs() < 1e-12);
    assert_eq!(got["warp_smoothing"], 4.0);
    assert_eq!(got["warp_wrap"], "Repeat");
    near(
        &got,
        "warp_channel_spread",
        2.0 * std::f64::consts::FRAC_PI_3,
    );
    near(&got, "warp_channel_phase", 0.25);
    near(&got, "warp_ripple", 0.8);
    near(&got, "warp_ripple_period", 0.12);
    near(&got, "warp_ripple_phase", std::f64::consts::FRAC_PI_4);
    near(&got, "warp_ripple_falloff", 1.5);
    let info = call(&mut b, "scene_info", json!({})).unwrap();
    assert_eq!(
        info["undo"].as_array().unwrap().last().unwrap(),
        "Render Settings"
    );
    // Refusals change nothing (7 radians is past the panel's 360 degrees).
    for bad in [
        json!({"warp_amount": 1.5}),
        json!({"warp_red": 5.0}),
        json!({"warp_green": -1.0}),
        json!({"warp_blue": 4.5}),
        json!({"warp_direction": 7.0}),
        json!({"warp_smoothing": 65.0}),
        json!({"warp_smoothing": -1.0}),
        json!({"warp_wrap": "tile"}),
        json!({"warp_rgb": "yes"}),
        json!({"warp_amount": "much"}),
        json!({"warp_channel_spread": 4.0}),
        json!({"warp_channel_spread": -4.0}),
        json!({"warp_channel_phase": -0.1}),
        json!({"warp_channel_phase": 1.1}),
        json!({"warp_ripple": -0.1}),
        json!({"warp_ripple": 1.1}),
        json!({"warp_ripple_period": 0.009}),
        json!({"warp_ripple_period": 0.51}),
        json!({"warp_ripple_phase": -0.1}),
        json!({"warp_ripple_phase": 6.3}),
        json!({"warp_ripple_falloff": -0.1}),
        json!({"warp_ripple_falloff": 4.1}),
        json!({"warp_ripple": "much"}),
    ] {
        assert!(
            call(&mut b, "render_settings_set", bad.clone()).is_err(),
            "{bad}"
        );
    }
    let got = get(&mut b);
    assert_eq!(got["warp_rgb"], true);
    assert_eq!(got["warp_amount"], 0.4);
    assert_eq!(got["warp_wrap"], "Repeat");
    // Saved and read back.
    let dir = std::env::temp_dir().join(format!("operandi-warp-rgb-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("warp.opscene");
    call(&mut b, "scene_save", json!({"path": path})).unwrap();
    let mut c = Bridge::new();
    call(&mut c, "scene_load", json!({"path": path})).unwrap();
    let got = get(&mut c);
    assert_eq!(got["warp_rgb"], true);
    assert_eq!(got["warp_amount"], 0.4);
    assert_eq!(got["warp_blue"], 3.0);
    assert_eq!(got["warp_smoothing"], 4.0);
    assert_eq!(got["warp_wrap"], "Repeat");
    near(
        &got,
        "warp_channel_spread",
        2.0 * std::f64::consts::FRAC_PI_3,
    );
    near(&got, "warp_channel_phase", 0.25);
    near(&got, "warp_ripple", 0.8);
    near(&got, "warp_ripple_period", 0.12);
    near(&got, "warp_ripple_phase", std::f64::consts::FRAC_PI_4);
    near(&got, "warp_ripple_falloff", 1.5);
    let _ = std::fs::remove_dir_all(&dir);
    // Undo returns to the defaults; redo brings Warp RGB back.
    call(&mut b, "undo", json!({})).unwrap();
    let got = get(&mut b);
    assert_eq!(got["warp_rgb"], false);
    assert_eq!(got["warp_amount"], 0.25);
    assert_eq!(got["warp_red"], 0.5);
    assert_eq!(got["warp_wrap"], "Clamp");
    assert_eq!(got["warp_ripple"], 0.0);
    assert_eq!(got["warp_ripple_period"], 0.08);
    call(&mut b, "redo", json!({})).unwrap();
    let got = get(&mut b);
    assert_eq!(got["warp_rgb"], true);
    assert_eq!(got["warp_amount"], 0.4);
    assert_eq!(got["warp_wrap"], "Repeat");
    near(&got, "warp_ripple", 0.8);
}

#[test]
fn warp_rgb_boundaries_negative_direction_and_reflect() {
    let mut b = Bridge::new();
    let near = |got: &Value, key: &str, want: f64| {
        assert!(
            (got[key].as_f64().unwrap() - want).abs() < 1e-12,
            "{key}: got {}, want {want}",
            got[key]
        );
    };
    // Negative angles round-trip in radians (the panel's -90 degrees).
    call(
        &mut b,
        "render_settings_set",
        json!({"warp_direction": -std::f64::consts::FRAC_PI_2}),
    )
    .unwrap();
    near(&get(&mut b), "warp_direction", -std::f64::consts::FRAC_PI_2);
    // A full turn is in range with either sign (360 / -360 degrees);
    // just past it is refused and changes nothing.
    call(
        &mut b,
        "render_settings_set",
        json!({"warp_direction": std::f64::consts::TAU}),
    )
    .unwrap();
    near(&get(&mut b), "warp_direction", std::f64::consts::TAU);
    call(
        &mut b,
        "render_settings_set",
        json!({"warp_direction": -std::f64::consts::TAU}),
    )
    .unwrap();
    near(&get(&mut b), "warp_direction", -std::f64::consts::TAU);
    assert!(
        call(
            &mut b,
            "render_settings_set",
            json!({"warp_direction": 6.29})
        )
        .is_err(),
        "6.29 rad is past a full turn"
    );
    near(&get(&mut b), "warp_direction", -std::f64::consts::TAU);
    // Boundary amount, weights and smoothing, and the Reflect wrap.
    call(
        &mut b,
        "render_settings_set",
        json!({"warp_rgb": true, "warp_amount": 1.0, "warp_red": 4.0,
               "warp_green": 0.0, "warp_blue": 0.0, "warp_smoothing": 64.0,
               "warp_wrap": "Reflect"}),
    )
    .unwrap();
    let got = get(&mut b);
    assert_eq!(got["warp_rgb"], true);
    assert_eq!(got["warp_amount"], 1.0);
    assert_eq!(got["warp_red"], 4.0);
    assert_eq!(got["warp_green"], 0.0);
    assert_eq!(got["warp_blue"], 0.0);
    assert_eq!(got["warp_smoothing"], 64.0);
    assert_eq!(got["warp_wrap"], "Reflect");
    call(
        &mut b,
        "render_settings_set",
        json!({"warp_smoothing": 0.0, "warp_wrap": "clamp"}),
    )
    .unwrap();
    let got = get(&mut b);
    assert_eq!(got["warp_smoothing"], 0.0);
    assert_eq!(got["warp_wrap"], "Clamp");
    // Modifier boundary values round-trip in radians and fractions.
    call(
        &mut b,
        "render_settings_set",
        json!({"warp_channel_spread": std::f64::consts::PI,
               "warp_channel_phase": 1.0, "warp_ripple": 1.0,
               "warp_ripple_period": 0.5,
               "warp_ripple_phase": std::f64::consts::TAU,
               "warp_ripple_falloff": 4.0}),
    )
    .unwrap();
    let got = get(&mut b);
    near(&got, "warp_channel_spread", std::f64::consts::PI);
    near(&got, "warp_channel_phase", 1.0);
    near(&got, "warp_ripple", 1.0);
    near(&got, "warp_ripple_period", 0.5);
    near(&got, "warp_ripple_phase", std::f64::consts::TAU);
    near(&got, "warp_ripple_falloff", 4.0);
    assert!(
        call(
            &mut b,
            "render_settings_set",
            json!({"warp_ripple_phase": 6.4})
        )
        .is_err(),
        "6.4 rad is past a full turn"
    );
    let got = get(&mut b);
    near(&got, "warp_ripple_phase", std::f64::consts::TAU);
}
