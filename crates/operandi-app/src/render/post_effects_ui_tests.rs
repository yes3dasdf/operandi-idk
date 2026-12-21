//! The Render window's Image Processing tab (post_effects_ui.rs): every
//! layer renders inside tetopath, so changing Bloom/Glare (or any other
//! layer) changes the scene's settings for the next render and leaves
//! the shown picture, the rendered pixels and the other outputs alone.
use crate::Operandi;
use crate::image_viewer::{self, SaveFormat};
use crate::image_viewer_ui::SaveDialog;
use crate::render_ui::Picture;
use crate::tests::{box_app, pointer};
use crate::theme;
use eframe::egui::{self, Event, Modifiers, Pos2, RawInput, Rect, vec2};
use operandi_core::Command;

const W: u32 = 48;
const H: u32 = 32;

/// A grey picture with one bright pixel, as if just rendered, and a Depth
/// output beside it.
fn app() -> Operandi {
    let mut a = box_app();
    let mut rgba = vec![0.2f32; (W * H * 4) as usize];
    let i = ((16 * W + 24) * 4) as usize;
    rgba[i..i + 3].copy_from_slice(&[40.0; 3]);
    a.render.picture = Some(Picture {
        width: W,
        height: H,
        rgba: rgba.clone(),
        slot: None,
    });
    a.render.outputs = vec![("Depth".into(), rgba)];
    a.render.viewer.show_live();
    a
}

fn set_bloom(a: &mut Operandi, on: bool) {
    let mut s = a.editor.scene.render.clone();
    s.post.bloom.enabled = on;
    s.post.glare.enabled = on;
    a.run(Command::SetRenderSettings(s));
}

fn raw(a: &Operandi) -> Vec<f32> {
    a.render.picture.as_ref().unwrap().rgba.clone()
}

#[test]
fn turning_bloom_on_changes_settings_not_the_shown_picture() {
    let mut a = app();
    let rendered = raw(&a);
    assert_eq!(a.shown_pixels().unwrap().2, rendered.as_slice());
    set_bloom(&mut a, true);
    // Bloom/Glare render inside tetopath on the next render: the shown
    // (already rendered) picture is untouched, in every output.
    assert_eq!(a.shown_pixels().unwrap().2, rendered.as_slice());
    assert_eq!(a.shown_raw_pixels().unwrap().2, rendered.as_slice());
    assert_eq!(raw(&a), rendered);
    a.render.shown = Some(0);
    assert_eq!(a.shown_pixels().unwrap().2, rendered.as_slice());
    a.render.shown = None;
    // Undo turns it off again.
    a.run(Command::Undo);
    assert!(!a.editor.scene.render.post.bloom.enabled);
    assert_eq!(a.shown_pixels().unwrap().2, rendered.as_slice());
}

#[test]
fn every_format_saves_the_picture_as_rendered() {
    let mut a = app();
    set_bloom(&mut a, true);
    // As the window shows it, clipped to what a picture file holds.
    let shown: Vec<f32> = a
        .shown_pixels()
        .unwrap()
        .2
        .iter()
        .map(|v| v.min(1.0))
        .collect();
    let folder = std::env::temp_dir().join(format!("operandi-post-save-{}", std::process::id()));
    std::fs::create_dir_all(&folder).unwrap();
    let save = |a: &mut Operandi, name: &str, output: Option<usize>, format: SaveFormat| {
        a.viewer_save_to(
            &folder.join(name),
            SaveDialog {
                slot: None,
                output,
                format,
            },
        );
        let file = folder.join(format!("{name}.{}", format.extension()));
        image_viewer::load_image(&file)
            .unwrap_or_else(|e| panic!("{e}: {}", a.status))
            .2
    };
    let close = |x: &[f32], y: &[f32]| x.iter().zip(y).all(|(p, q)| (p - q).abs() < 2e-3);
    // PNG (and every picture format): the picture as shown.
    let png = save(&mut a, "picture", None, SaveFormat::Png16);
    assert!(close(&png, &shown));
    // Float files keep the rendered numbers (which now carry tetopath's
    // post chain, Bloom/Glare included).
    let exr = save(&mut a, "float", None, SaveFormat::Exr);
    assert!(close(&exr, &raw(&a)));
    let layers = save(&mut a, "layers", None, SaveFormat::ExrMultilayer);
    assert!(close(&layers, &raw(&a)));
    // Other outputs as rendered in any format.
    let depth = save(&mut a, "depth", Some(0), SaveFormat::Exr);
    assert!(close(&depth, &raw(&a)));
    let _ = std::fs::remove_dir_all(&folder);
}

#[test]
fn the_tab_draws_off_and_on_and_changes_nothing_by_itself() {
    let mut a = app();
    let ctx = egui::Context::default();
    let frame = |a: &mut Operandi| {
        let _ = ctx.run(Default::default(), |ctx| {
            egui::CentralPanel::default().show(ctx, |ui| a.image_processing_tab(ui));
        });
    };
    frame(&mut a);
    set_bloom(&mut a, true);
    frame(&mut a);
    // Drawing the tab changes nothing by itself.
    assert!(a.editor.scene.render.post.bloom.enabled);
    assert_eq!(
        a.editor.history.undo.last().map(|r| r.label.as_str()),
        Some("Render Settings")
    );
}

/// Draw the Image Processing tab with pointer input, as the Render window
/// does, and report what the shared rows recorded.
fn post_frame(a: &mut Operandi, ctx: &egui::Context, events: Vec<Event>) {
    let input = RawInput {
        screen_rect: Some(Rect::from_min_size(Pos2::ZERO, vec2(640., 6000.))),
        events,
        focused: true,
        ..Default::default()
    };
    let _ = ctx.run(input, |ctx| {
        egui::CentralPanel::default().show(ctx, |ui| a.image_processing_tab(ui));
    });
}

fn post_rects(a: &mut Operandi, ctx: &egui::Context) -> std::collections::BTreeMap<String, Rect> {
    post_frame(a, ctx, vec![]);
    crate::ui_inventory::take_rects();
    post_frame(a, ctx, vec![]);
    crate::ui_inventory::take_rects()
}

fn click_at(a: &mut Operandi, ctx: &egui::Context, at: Pos2) {
    post_frame(
        a,
        ctx,
        vec![
            Event::PointerMoved(at),
            pointer(at, true, Modifiers::NONE),
            pointer(at, false, Modifiers::NONE),
        ],
    );
    post_frame(a, ctx, vec![]);
}

fn drag_right(a: &mut Operandi, ctx: &egui::Context, at: Pos2) {
    // Move to the handle first, without pressing: a pointer jump on the
    // press frame would count as part of the drag.
    post_frame(a, ctx, vec![Event::PointerMoved(at)]);
    post_frame(a, ctx, vec![pointer(at, true, Modifiers::NONE)]);
    for k in 1..=8 {
        post_frame(
            a,
            ctx,
            vec![Event::PointerMoved(at + vec2(8. * k as f32, 0.))],
        );
    }
    let end = at + vec2(64., 0.);
    post_frame(a, ctx, vec![pointer(end, false, Modifiers::NONE)]);
    post_frame(a, ctx, vec![]);
}

#[test]
fn post_rows_stay_editable_while_a_tool_is_live() {
    let mut a = box_app();
    a.render.viewer.show_live();
    a.run(Command::Activate(operandi_core::Tool::Move));
    assert!(a.editor.session.live.is_some(), "a live tool is open");
    let ctx = egui::Context::default();
    theme::install(&ctx);
    let rects = post_rects(&mut a, &ctx);
    assert!(!a.editor.scene.render.post.bloom.enabled);
    // PFX-0: the layer toggle is not greyed just because a tool is live.
    click_at(&mut a, &ctx, rects["Bloom"].center());
    assert!(
        a.editor.scene.render.post.bloom.enabled,
        "Bloom toggled on while a tool is live"
    );
    assert!(a.editor.session.live.is_some(), "the live tool stayed open");
    // One undo step, and redo puts it back.
    assert_eq!(
        a.editor.history.undo.last().map(|r| r.label.as_str()),
        Some("Render Settings")
    );
    a.run(Command::Undo);
    assert!(!a.editor.scene.render.post.bloom.enabled);
    a.run(Command::Redo);
    assert!(a.editor.scene.render.post.bloom.enabled);
    // An enabled row is editable while the tool is still live: drag
    // Bloom Threshold up.
    let before = a.editor.scene.render.post.bloom.threshold;
    let rects = post_rects(&mut a, &ctx);
    let threshold = rects["Bloom Threshold"];
    drag_right(
        &mut a,
        &ctx,
        Pos2::new(threshold.right() - 8.0, threshold.center().y),
    );
    let after = a.editor.scene.render.post.bloom.threshold;
    assert!(
        after > before,
        "Bloom Threshold dragged while a tool is live ({before} -> {after})"
    );
    assert!(a.editor.session.live.is_some());
    // Drawing alone changes nothing.
    let saved = a.editor.scene.render.clone();
    let steps = a.editor.history.undo.len();
    post_frame(&mut a, &ctx, vec![]);
    assert_eq!(a.editor.scene.render, saved);
    assert_eq!(a.editor.history.undo.len(), steps);
}

#[test]
fn a_disabled_layer_keeps_its_children_greyed_and_unchanged() {
    let mut a = app();
    let ctx = egui::Context::default();
    theme::install(&ctx);
    let before = a.editor.scene.render.post.bloom.threshold;
    let steps = a.editor.history.undo.len();
    let rects = post_rects(&mut a, &ctx);
    // Bloom is off: its child row is greyed with its reason and a drag
    // cannot change the stored value.
    let threshold = rects["Bloom Threshold"];
    drag_right(
        &mut a,
        &ctx,
        Pos2::new(threshold.right() - 8.0, threshold.center().y),
    );
    assert_eq!(a.editor.scene.render.post.bloom.threshold, before);
    assert_eq!(
        a.editor.history.undo.len(),
        steps,
        "no post edit was committed by the greyed row"
    );
    // Turning Bloom on makes the same row editable.
    let rects = post_rects(&mut a, &ctx);
    click_at(&mut a, &ctx, rects["Bloom"].center());
    assert!(a.editor.scene.render.post.bloom.enabled);
    let rects = post_rects(&mut a, &ctx);
    let threshold = rects["Bloom Threshold"];
    drag_right(
        &mut a,
        &ctx,
        Pos2::new(threshold.right() - 8.0, threshold.center().y),
    );
    assert!(a.editor.scene.render.post.bloom.threshold > before);
}

fn drag_left(a: &mut Operandi, ctx: &egui::Context, at: Pos2) {
    post_frame(a, ctx, vec![Event::PointerMoved(at)]);
    post_frame(a, ctx, vec![pointer(at, true, Modifiers::NONE)]);
    for k in 1..=8 {
        post_frame(
            a,
            ctx,
            vec![Event::PointerMoved(at - vec2(8. * k as f32, 0.))],
        );
    }
    let end = at - vec2(64., 0.);
    post_frame(a, ctx, vec![pointer(end, false, Modifiers::NONE)]);
    post_frame(a, ctx, vec![]);
}

/// Click a text field at `rect`, select its contents and type `text`.
fn type_into(a: &mut Operandi, ctx: &egui::Context, rect: Rect, text: &str) {
    click_at(a, ctx, rect.center());
    let select_all = Event::Key {
        key: egui::Key::A,
        physical_key: None,
        pressed: true,
        repeat: false,
        modifiers: Modifiers::COMMAND,
    };
    post_frame(a, ctx, vec![select_all, Event::Text(text.into())]);
    post_frame(a, ctx, vec![]);
}

#[test]
fn hot_pixels_clamp_and_warp_edit_undo_and_reopen() {
    use operandi_core::post_effects::WarpRgb;
    let mut a = app();
    let ctx = egui::Context::default();
    theme::install(&ctx);
    // Off layers grey their child rows and ignore drags.
    let steps = a.editor.history.undo.len();
    let rects = post_rects(&mut a, &ctx);
    let threshold = rects["Hot Pixel Threshold"];
    drag_right(
        &mut a,
        &ctx,
        Pos2::new(threshold.right() - 8.0, threshold.center().y),
    );
    let rects = post_rects(&mut a, &ctx);
    let clamp = rects["Clamp Max"];
    drag_right(
        &mut a,
        &ctx,
        Pos2::new(clamp.right() - 8.0, clamp.center().y),
    );
    let rects = post_rects(&mut a, &ctx);
    let amount = rects["Warp Amount"];
    drag_right(
        &mut a,
        &ctx,
        Pos2::new(amount.right() - 8.0, amount.center().y),
    );
    assert_eq!(a.editor.history.undo.len(), steps, "greyed rows ignored");
    assert!(!a.editor.scene.render.post.hot_pixels.enabled);
    assert!(!a.editor.scene.render.post.clamp.enabled);
    assert!(!a.editor.scene.render.post.warp_rgb.enabled);
    assert_eq!(a.editor.scene.render.post.hot_pixels.threshold, 4.0);
    assert_eq!(a.editor.scene.render.post.clamp.max, 8.0);
    assert_eq!(a.editor.scene.render.post.warp_rgb.amount, 0.25);

    // Enable Hot Pixels and edit its threshold.
    let rects = post_rects(&mut a, &ctx);
    click_at(&mut a, &ctx, rects["Hot Pixels"].center());
    assert!(a.editor.scene.render.post.hot_pixels.enabled);
    let rects = post_rects(&mut a, &ctx);
    let threshold = rects["Hot Pixel Threshold"];
    drag_right(
        &mut a,
        &ctx,
        Pos2::new(threshold.right() - 8.0, threshold.center().y),
    );
    assert!(a.editor.scene.render.post.hot_pixels.threshold > 4.0);

    // Enable Clamp and edit its max.
    let rects = post_rects(&mut a, &ctx);
    click_at(&mut a, &ctx, rects["Clamp"].center());
    assert!(a.editor.scene.render.post.clamp.enabled);
    let rects = post_rects(&mut a, &ctx);
    let clamp = rects["Clamp Max"];
    drag_right(
        &mut a,
        &ctx,
        Pos2::new(clamp.right() - 8.0, clamp.center().y),
    );
    assert!(a.editor.scene.render.post.clamp.max > 8.0);

    // Enable Warp RGB and edit amount, red weight, direction and smoothing.
    let rects = post_rects(&mut a, &ctx);
    click_at(&mut a, &ctx, rects["Warp RGB"].center());
    assert!(a.editor.scene.render.post.warp_rgb.enabled);
    // Switching it on starts visible and channel-separated.
    assert_eq!(a.editor.scene.render.post.warp_rgb.amount, 0.25);
    assert_eq!(
        a.editor.scene.render.post.warp_rgb.channel_weights(),
        [0.5, 1.0, 1.5]
    );
    for (key, before, want) in [
        ("Warp Amount", 0.25, 0.25),
        ("Warp Red", 0.5, 0.5),
        ("Warp Direction", 0.0, 0.0),
        ("Warp Smoothing", 1.0, 1.0),
    ] {
        let rects = post_rects(&mut a, &ctx);
        let rect = rects[key];
        drag_right(&mut a, &ctx, Pos2::new(rect.right() - 8.0, rect.center().y));
        let got = match key {
            "Warp Amount" => a.editor.scene.render.post.warp_rgb.amount,
            "Warp Red" => a.editor.scene.render.post.warp_rgb.warp_red,
            "Warp Direction" => a.editor.scene.render.post.warp_rgb.direction,
            _ => a.editor.scene.render.post.warp_rgb.smoothing,
        };
        assert!(
            got > before,
            "{key} dragged ({before} -> {got}, want > {want})"
        );
    }
    let warp: WarpRgb = a.editor.scene.render.post.warp_rgb.clone();
    assert_eq!(
        a.editor.history.undo.last().map(|r| r.label.as_str()),
        Some("Render Settings")
    );
    // Undo removes the last drag; redo brings it back.
    let before_undo = a.editor.scene.render.post.warp_rgb.smoothing;
    a.run(Command::Undo);
    assert_eq!(a.editor.scene.render.post.warp_rgb.smoothing, 1.0);
    assert!(before_undo > 1.0);
    a.run(Command::Redo);
    assert_eq!(a.editor.scene.render.post.warp_rgb, warp);

    // Ripple-dependent rows are gated while Ripple is 0.
    let rects = post_rects(&mut a, &ctx);
    let period_rect = rects["Warp Ripple Period"];
    let steps = a.editor.history.undo.len();
    drag_right(
        &mut a,
        &ctx,
        Pos2::new(period_rect.right() - 8.0, period_rect.center().y),
    );
    assert_eq!(a.editor.scene.render.post.warp_rgb.ripple_period, 0.08);
    assert_eq!(a.editor.history.undo.len(), steps);

    // Channel spread, ripple and the ripple-dependent rows edit and commit.
    let rects = post_rects(&mut a, &ctx);
    let spread = rects["Warp Channel Spread"];
    drag_right(
        &mut a,
        &ctx,
        Pos2::new(spread.right() - 8.0, spread.center().y),
    );
    assert!(a.editor.scene.render.post.warp_rgb.channel_spread > 0.0);
    let rects = post_rects(&mut a, &ctx);
    let ripple = rects["Warp Ripple"];
    drag_right(
        &mut a,
        &ctx,
        Pos2::new(ripple.right() - 8.0, ripple.center().y),
    );
    assert!(a.editor.scene.render.post.warp_rgb.ripple > 0.0);
    for (key, before) in [
        ("Warp Channel Phase", 0.0),
        ("Warp Ripple Period", 0.08),
        ("Warp Ripple Phase", 0.0),
        ("Warp Ripple Falloff", 0.0),
    ] {
        let rects = post_rects(&mut a, &ctx);
        let rect = rects[key];
        drag_right(&mut a, &ctx, Pos2::new(rect.right() - 8.0, rect.center().y));
        let got = match key {
            "Warp Channel Phase" => a.editor.scene.render.post.warp_rgb.channel_phase,
            "Warp Ripple Period" => a.editor.scene.render.post.warp_rgb.ripple_period,
            "Warp Ripple Phase" => a.editor.scene.render.post.warp_rgb.ripple_phase,
            _ => a.editor.scene.render.post.warp_rgb.ripple_falloff,
        };
        assert!(got > before, "{key} dragged ({before} -> {got})");
    }
    let warp: WarpRgb = a.editor.scene.render.post.warp_rgb.clone();
    // Undo removes the last modifier drag; redo brings it back.
    a.run(Command::Undo);
    assert_ne!(a.editor.scene.render.post.warp_rgb, warp);
    a.run(Command::Redo);
    assert_eq!(a.editor.scene.render.post.warp_rgb, warp);

    // Save and reopen keeps every edited field.
    let file = std::env::temp_dir().join(format!(
        "operandi-pfx-ui-{}-warp.opscene",
        std::process::id()
    ));
    let _ = std::fs::remove_file(&file);
    assert!(a.save(file.clone()), "{}", a.status);
    let bytes = std::fs::read(&file).unwrap();
    let back = operandi_core::persistence::decode(&bytes).unwrap();
    assert_eq!(back.render.post.warp_rgb, warp);
    assert_eq!(
        back.render.post.hot_pixels,
        a.editor.scene.render.post.hot_pixels
    );
    assert_eq!(back.render.post.clamp, a.editor.scene.render.post.clamp);
    let _ = std::fs::remove_file(&file);
}

#[test]
fn lut_path_picker_enable_gate_edit_undo_and_reopen() {
    let mut a = app();
    let ctx = egui::Context::default();
    theme::install(&ctx);
    // Turning LUT on with no path is refused by validation and names why.
    let steps = a.editor.history.undo.len();
    let rects = post_rects(&mut a, &ctx);
    click_at(&mut a, &ctx, rects["LUT"].center());
    assert!(!a.editor.scene.render.post.lut.enabled);
    assert!(
        a.status.contains("LUT File") || a.last_failure.is_some(),
        "refusal names the missing path: {}",
        a.status
    );
    assert_eq!(a.editor.history.undo.len(), steps);

    // The File row stays editable while LUT is off; Amount is gated.
    let rects = post_rects(&mut a, &ctx);
    type_into(&mut a, &ctx, rects["LUT File"], "looks/film.cube");
    assert_eq!(a.editor.scene.render.post.lut.file, "looks/film.cube");
    assert!(!a.editor.scene.render.post.lut.enabled);
    let steps = a.editor.history.undo.len();
    let rects = post_rects(&mut a, &ctx);
    let amount = rects["LUT Amount"];
    drag_left(
        &mut a,
        &ctx,
        Pos2::new(amount.right() - 8.0, amount.center().y),
    );
    assert_eq!(a.editor.scene.render.post.lut.amount, 1.0);
    assert_eq!(a.editor.history.undo.len(), steps);

    // Now LUT can be enabled and its amount edited down from 100 %.
    let rects = post_rects(&mut a, &ctx);
    click_at(&mut a, &ctx, rects["LUT"].center());
    assert!(a.editor.scene.render.post.lut.enabled);
    let rects = post_rects(&mut a, &ctx);
    let amount = rects["LUT Amount"];
    drag_left(
        &mut a,
        &ctx,
        Pos2::new(amount.right() - 8.0, amount.center().y),
    );
    assert!(a.editor.scene.render.post.lut.amount < 1.0);
    let edited = a.editor.scene.render.post.lut.clone();

    // Browse... opens the file panel and stores the chosen path as authored.
    let chosen =
        std::env::temp_dir().join(format!("operandi-pfx-ui-{}-look.cube", std::process::id()));
    let _ = std::fs::write(&chosen, "LUT_1D_SIZE 2\n0 0 0\n1 1 1\n");
    let answer: crate::file_chooser::HeldAnswer = Default::default();
    a.held_panel = Some(answer.clone());
    let rects = post_rects(&mut a, &ctx);
    click_at(&mut a, &ctx, rects["Browse…"].center());
    assert!(a.choosing.is_some(), "file panel opened: {}", a.status);
    *answer.borrow_mut() = Some(Some(chosen.clone()));
    a.poll_choice(&ctx);
    assert_eq!(
        a.editor.scene.render.post.lut.file,
        chosen.to_string_lossy()
    );
    assert_eq!(a.editor.scene.render.post.lut.amount, edited.amount);
    assert!(a.editor.scene.render.post.lut.enabled);
    // Undo the pick and redo it.
    a.run(Command::Undo);
    assert_eq!(a.editor.scene.render.post.lut.file, edited.file);
    a.run(Command::Redo);
    assert_eq!(
        a.editor.scene.render.post.lut.file,
        chosen.to_string_lossy()
    );

    // Save and reopen keeps the chosen path and amount.
    let file = std::env::temp_dir().join(format!(
        "operandi-pfx-ui-{}-lut.opscene",
        std::process::id()
    ));
    let _ = std::fs::remove_file(&file);
    assert!(a.save(file.clone()), "{}", a.status);
    let bytes = std::fs::read(&file).unwrap();
    let back = operandi_core::persistence::decode(&bytes).unwrap();
    assert_eq!(back.render.post.lut, a.editor.scene.render.post.lut);
    let _ = std::fs::remove_file(&file);
    let _ = std::fs::remove_file(&chosen);
}

#[test]
fn curve_point_rows_reject_bad_text_accept_good_and_reopen() {
    use operandi_core::post_effects::CurvePoints;
    let mut a = app();
    let ctx = egui::Context::default();
    theme::install(&ctx);
    let rects = post_rects(&mut a, &ctx);
    let master = rects["Curve Master Points"];
    let steps = a.editor.history.undo.len();
    // Non-increasing x is refused; the curve and history stay untouched.
    type_into(&mut a, &ctx, master, "0,0 0,0");
    assert!(a.editor.scene.render.post.curve_points.is_empty());
    assert_eq!(a.editor.history.undo.len(), steps);
    // A valid list commits once and round-trips through the row.
    let rects = post_rects(&mut a, &ctx);
    type_into(
        &mut a,
        &ctx,
        rects["Curve Master Points"],
        "0,0 0.5,0.8 1,1",
    );
    let want = CurvePoints::parse("0,0 0.5,0.8 1,1").unwrap();
    assert_eq!(a.editor.scene.render.post.curve_points, want);
    assert_eq!(
        a.editor.history.undo.last().map(|r| r.label.as_str()),
        Some("Render Settings")
    );
    // Hue points take a different range and also commit/undo.
    let rects = post_rects(&mut a, &ctx);
    type_into(&mut a, &ctx, rects["Curve Hue Points"], "0,10 180,-20");
    let hue = CurvePoints::parse("0,10 180,-20").unwrap();
    assert_eq!(a.editor.scene.render.post.curve_hue, hue);
    a.run(Command::Undo);
    assert!(a.editor.scene.render.post.curve_hue.is_empty());
    assert_eq!(a.editor.scene.render.post.curve_points, want);
    a.run(Command::Redo);
    assert_eq!(a.editor.scene.render.post.curve_hue, hue);
    // Save and reopen preserves both point lists.
    let file = std::env::temp_dir().join(format!(
        "operandi-pfx-ui-{}-curves.opscene",
        std::process::id()
    ));
    let _ = std::fs::remove_file(&file);
    assert!(a.save(file.clone()), "{}", a.status);
    let bytes = std::fs::read(&file).unwrap();
    let back = operandi_core::persistence::decode(&bytes).unwrap();
    assert_eq!(back.render.post.curve_points, want);
    assert_eq!(back.render.post.curve_hue, hue);
    let _ = std::fs::remove_file(&file);
}
