//! The Cloth Filter tool in the app (CB-6): panel rows, commands, gesture,
//! undo/cancel/save and every filter kind.

use crate::sculpting::sculpt_cloth_filter::LiveClothFilter;
use crate::tests::draw;
use crate::toolbox_form_tests::button_by_line;
use crate::*;
use egui::{Context, Event, Modifiers, PointerButton, Pos2, Vec2};
use operandi_core::sculpt_cloth::{
    CLOTH_FILTER_MASS_RANGE, ClothFilterAxis, ClothFilterKind, ClothFilterOrientation,
    ClothFilterSettings,
};

const SIZE: Vec2 = Vec2::new(1200., 800.);
const N: u32 = 16;

fn grid() -> operandi_core::Mesh {
    let mut mesh = operandi_core::Mesh::default();
    for j in 0..=N {
        for i in 0..=N {
            mesh.vertices.push(DVec3::new(
                1. * i as f64 / N as f64 - 0.5,
                1. * j as f64 / N as f64 - 0.5,
                0.,
            ));
        }
    }
    for j in 0..N {
        for i in 0..N {
            let a = j * (N + 1) + i;
            mesh.faces.push(Face {
                vertices: vec![a, a + 1, a + N + 2, a + N + 1],
                uv: None,
                material: Default::default(),
                smooth: false,
                part: None,
                material_label: None,
            });
        }
    }
    mesh
}

fn app() -> (Operandi, Context) {
    let mut a = Operandi::empty();
    a.load_sculpt_settings();
    a.run(Command::NewMesh);
    a.editor.scene.active_mut().unwrap().mesh = grid().into();
    a.editor.history.undo.clear();
    a.camera.view = View::Front;
    a.camera.target = DVec3::ZERO;
    a.camera.distance = 3.;
    a.category = toolbox::Category::Sculpt;
    let ctx = Context::default();
    theme::install(&ctx);
    frame(&mut a, &ctx, vec![]);
    frame(&mut a, &ctx, vec![]);
    (a, ctx)
}

fn frame(a: &mut Operandi, ctx: &Context, events: Vec<Event>) {
    draw(a, ctx, SIZE, events);
    a.keep_sculpt_exclusive();
    a.save_sculpt_settings();
}

fn press(p: Pos2, pressed: bool, button: PointerButton, modifiers: Modifiers) -> Event {
    Event::PointerButton {
        pos: p,
        button,
        pressed,
        modifiers,
    }
}

fn centre(a: &Operandi) -> Pos2 {
    a.camera
        .project(DVec3::ZERO, a.viewport_rect)
        .map(|(p, _)| p)
        .unwrap()
}

fn filter_settings(a: &Operandi) -> ClothFilterSettings {
    use crate::tool_form::ToolFields;
    crate::sculpting::sculpt_cloth_filter::ClothFilterFields::params(a).unwrap()
}

fn filter_fields(a: &Operandi) -> Vec<String> {
    use crate::tool_form::ToolFields;
    crate::sculpting::sculpt_cloth_filter::ClothFilterFields::form(a, &filter_settings(a))
        .fields()
        .into_iter()
        .map(|f| f.row.key.clone())
        .collect()
}

/// A horizontal drag from `c` by `dx` points over `steps` frames.
fn drag(a: &mut Operandi, ctx: &Context, c: Pos2, dx: f32, steps: usize) {
    frame(a, ctx, vec![Event::PointerMoved(c)]);
    frame(
        a,
        ctx,
        vec![press(c, true, PointerButton::Primary, Modifiers::NONE)],
    );
    for k in 1..=steps {
        frame(
            a,
            ctx,
            vec![Event::PointerMoved(
                c + vec2(dx * k as f32 / steps as f32, 0.),
            )],
        );
    }
    frame(
        a,
        ctx,
        vec![press(
            c + vec2(dx, 0.),
            false,
            PointerButton::Primary,
            Modifiers::NONE,
        )],
    );
    frame(a, ctx, vec![]);
}

#[test]
fn cloth_filter_tool_rows_commands_and_defaults() {
    let (mut a, ctx) = app();
    let _ = button_by_line(&a, "Sculpt Cloth Filter");
    assert!(!a.line_state("Sculpt Cloth Filter").unwrap().on);
    a.execute("sculpt.clothFilter");
    assert!(a.line_state("Sculpt Cloth Filter").unwrap().on);
    assert_eq!(a.tool_panel_kind(), panels::ToolPanel::ClothFilter);
    assert_eq!(filter_settings(&a), ClothFilterSettings::default());
    assert_eq!(
        filter_fields(&a),
        vec![
            "sculpt_cloth_filter_type",
            "sculpt_cloth_filter_mass",
            "sculpt_cloth_filter_damping",
            "sculpt_cloth_filter_orientation",
            "sculpt_cloth_filter_axis_x",
            "sculpt_cloth_filter_axis_y",
            "sculpt_cloth_filter_axis_z",
            "sculpt_cloth_filter_collision",
        ]
    );
    // Axis rows are greyed unless Scale is the filter kind (UIC-117).
    let p = ClothFilterSettings {
        kind: ClothFilterKind::Scale,
        ..ClothFilterSettings::default()
    };
    use crate::tool_form::ToolFields;
    let form = crate::sculpting::sculpt_cloth_filter::ClothFilterFields::form(&a, &p);
    assert!(form.fields()[4].disabled_tip.is_none());
    let form = crate::sculpting::sculpt_cloth_filter::ClothFilterFields::form(
        &a,
        &ClothFilterSettings::default(),
    );
    assert!(form.fields()[4].disabled_tip.is_some());

    a.execute("tool.set sculpt.clothFilter ?");
    assert_eq!(a.status, "1");
    a.execute("tool.set {sculpt.clothFilter} off");
    assert!(!a.line_state("Sculpt Cloth Filter").unwrap().on);
    a.execute("tool.set sculpt.clothFilter on");
    assert!(a.line_state("Sculpt Cloth Filter").unwrap().on);
    a.execute("Sculpt Cloth Filter");
    assert!(!a.line_state("Sculpt Cloth Filter").unwrap().on);
    frame(&mut a, &ctx, vec![]);
}

#[test]
fn cloth_filter_drag_is_one_undo_step_and_saves() {
    let (mut a, ctx) = app();
    let before = a.editor.scene.active().unwrap().mesh.vertices.clone();
    a.execute("sculpt.clothFilter");
    let c = centre(&a);

    // A press with no horizontal movement records nothing.
    frame(&mut a, &ctx, vec![Event::PointerMoved(c)]);
    frame(
        &mut a,
        &ctx,
        vec![press(c, true, PointerButton::Primary, Modifiers::NONE)],
    );
    assert_eq!(a.editor.scene.active().unwrap().mesh.vertices, before);
    frame(
        &mut a,
        &ctx,
        vec![press(c, false, PointerButton::Primary, Modifiers::NONE)],
    );
    assert!(a.editor.history.undo.is_empty());

    // Horizontal drag moves the mesh as one Cloth Filter Stroke.
    drag(&mut a, &ctx, c, 80., 6);
    assert!(a.sculpt.filter.is_none());
    let after = a.editor.scene.active().unwrap().mesh.vertices.clone();
    assert_ne!(after, before);
    assert_eq!(a.editor.history.undo.len(), 1);
    assert_eq!(a.editor.history.undo[0].label, "Cloth Filter Stroke");
    a.run(Command::Undo);
    assert_eq!(a.editor.scene.active().unwrap().mesh.vertices, before);
    a.run(Command::Redo);
    assert_eq!(a.editor.scene.active().unwrap().mesh.vertices, after);
    let path = a
        .environment
        .paths()
        .data_root()
        .join("cloth-filter-test-save.opscene");
    operandi_core::persistence::save(&path, &a.editor.scene).unwrap();
    let loaded = operandi_core::persistence::load(&path).unwrap();
    assert_eq!(loaded.active().unwrap().mesh.vertices, after);
    let _ = std::fs::remove_file(path);

    // Esc during a held drag restores the press-time mesh and records nothing.
    let undone = a.editor.history.undo.len();
    frame(&mut a, &ctx, vec![Event::PointerMoved(c)]);
    frame(
        &mut a,
        &ctx,
        vec![press(c, true, PointerButton::Primary, Modifiers::NONE)],
    );
    for k in 1..=6 {
        frame(
            &mut a,
            &ctx,
            vec![Event::PointerMoved(c + vec2(80. * k as f32 / 6., 0.))],
        );
    }
    assert_ne!(a.editor.scene.active().unwrap().mesh.vertices, after);
    frame(&mut a, &ctx, vec![crate::tests::key(egui::Key::Escape)]);
    assert_eq!(a.editor.scene.active().unwrap().mesh.vertices, after);
    assert_eq!(a.editor.history.undo.len(), undone);
    frame(
        &mut a,
        &ctx,
        vec![press(
            c + vec2(80., 0.),
            false,
            PointerButton::Primary,
            Modifiers::NONE,
        )],
    );
    assert_eq!(a.editor.scene.active().unwrap().mesh.vertices, after);
}

#[test]
fn every_cloth_filter_kind_changes_the_mesh_in_its_expected_direction() {
    let cases = [
        (ClothFilterKind::Gravity, 2, -1),
        (ClothFilterKind::Inflate, 2, 1),
        (ClothFilterKind::Expand, 0, 1),
        (ClothFilterKind::Pinch, 2, 1),
    ];
    for (kind, coord, sign) in cases {
        let (mut a, ctx) = app();
        a.sculpt.filter_settings = ClothFilterSettings {
            kind,
            damping: 1.,
            ..ClothFilterSettings::default()
        };
        a.execute("sculpt.clothFilter");
        let before = a.editor.scene.active().unwrap().mesh.vertices.clone();
        let c = centre(&a);
        drag(&mut a, &ctx, c, 100., 6);
        let after = a.editor.scene.active().unwrap().mesh.vertices.clone();
        let mut moved = 0;
        for (b, p) in before.iter().zip(&after) {
            let d = *p - *b;
            if d.length() > 1e-6
                && (!matches!(kind, ClothFilterKind::Expand | ClothFilterKind::Pinch)
                    || b.x != 0.
                    || b.y != 0.)
            {
                moved += 1;
                // Gravity pulls down (−Z), Inflate along +Z normals,
                // Pinch pulls toward the press point (centre: inward X/Y),
                // Expand grows the edges outward.
                let axis = if kind == ClothFilterKind::Pinch {
                    d.x * -b.x + d.y * -b.y
                } else if kind == ClothFilterKind::Expand {
                    d.x * b.x + d.y * b.y
                } else {
                    d[coord]
                };
                assert!(
                    axis * sign as f64 > 0.,
                    "{kind:?}: unexpected delta {d:?} at {b:?}"
                );
            }
        }
        assert!(moved > 0, "{kind:?}: no points moved");
        assert_eq!(
            a.editor.history.undo.last().unwrap().label,
            "Cloth Filter Stroke"
        );
    }
}

#[test]
fn cloth_filter_scale_obeys_axis_and_orientation() {
    let (mut a, ctx) = app();
    a.sculpt.filter_settings = ClothFilterSettings {
        kind: ClothFilterKind::Scale,
        damping: 1.,
        axis: ClothFilterAxis::X,
        ..ClothFilterSettings::default()
    };
    a.execute("sculpt.clothFilter");
    let before = a.editor.scene.active().unwrap().mesh.vertices.clone();
    let c = centre(&a);
    drag(&mut a, &ctx, c, 120., 6);
    let after = a.editor.scene.active().unwrap().mesh.vertices.clone();
    let (max_x, max_other) = before
        .iter()
        .zip(&after)
        .fold((0_f64, 0_f64), |(mx, mo), (b, p)| {
            (
                mx.max((p.x - b.x).abs()),
                mo.max((p.y - b.y).abs()).max((p.z - b.z).abs()),
            )
        });
    assert!(max_x > 1e-6, "Scale X should move points along X: {max_x}");
    assert!(
        max_other < max_x / 5.,
        "masked axes should only take structural bleed: {max_other} vs {max_x}"
    );
    // Orientation is saved and round-trips through prefs.
    a.sculpt.filter_settings.orientation = ClothFilterOrientation::View;
    a.save_sculpt_settings();
    let (_b, other_ctx) = app();
    drop(other_ctx);
    assert_eq!(
        filter_settings(&a).orientation,
        ClothFilterOrientation::View
    );
    let saved = crate::sculpt_ui::Saved::load(&a.environment.paths().sculpt_settings());
    assert_eq!(saved.filter.orientation, ClothFilterOrientation::View);
    assert_eq!(saved.filter.axis, ClothFilterAxis::X);
}

#[test]
fn cloth_filter_settings_validate_ranges() {
    let heavy = ClothFilterSettings {
        mass: CLOTH_FILTER_MASS_RANGE.1 + 1.,
        ..ClothFilterSettings::default()
    };
    assert!(heavy.validate().is_err());
    let undamped = ClothFilterSettings {
        mass: 0.5,
        damping: 2.,
        ..ClothFilterSettings::default()
    };
    assert!(undamped.validate().is_err());
    let valid = ClothFilterSettings {
        mass: 0.5,
        damping: 0.2,
        ..ClothFilterSettings::default()
    };
    assert!(valid.validate().is_ok());
}

#[test]
fn cloth_filter_uses_strength_from_the_pointer_drag() {
    let (mut a, ctx) = app();
    a.execute("sculpt.clothFilter");
    let c = centre(&a);
    frame(&mut a, &ctx, vec![Event::PointerMoved(c)]);
    frame(
        &mut a,
        &ctx,
        vec![press(c, true, PointerButton::Primary, Modifiers::NONE)],
    );
    assert_eq!(filter_strength(&a.sculpt.filter), 0.);
    frame(&mut a, &ctx, vec![Event::PointerMoved(c + vec2(100., 0.))]);
    assert!((filter_strength(&a.sculpt.filter) - 0.1).abs() < 1e-9);
    frame(&mut a, &ctx, vec![Event::PointerMoved(c + vec2(50., 0.))]);
    assert!((filter_strength(&a.sculpt.filter) - 0.05).abs() < 1e-9);
    frame(
        &mut a,
        &ctx,
        vec![press(
            c + vec2(50., 0.),
            false,
            PointerButton::Primary,
            Modifiers::NONE,
        )],
    );
}

fn filter_strength(filter: &Option<crate::sculpting::sculpt_cloth_filter::LiveClothFilter>) -> f64 {
    filter.as_ref().map_or(0., LiveClothFilter::strength)
}
