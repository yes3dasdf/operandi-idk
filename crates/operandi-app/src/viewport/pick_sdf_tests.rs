//! TET-SDF: an SDF item picks by its march box in the viewport (pick_sdf.rs).
//!
//! Acceptance criteria:
//! 1. In Item mode a click inside the box's drawn extent selects the SDF
//!    item, as a click on a mesh does.
//! 2. A mesh in front of the box still picks; a box entirely behind it does
//!    not steal the click.
//! 3. A box that isn't drawn (the item's eye off, Visible No) or a Select No
//!    item is passed over (CP-A01).
//! 4. Other modes don't pick boxes.
use crate::tests::box_app;
use crate::*;
use operandi_core::item_common::{Choice, ItemCommonEdit};
use operandi_core::item_list::AddItemKind;

fn view_rect() -> Rect {
    Rect::from_min_size(Pos2::ZERO, vec2(800., 600.))
}

/// The 2 m box seen from the top, in Item mode, with the selection cleared.
fn scene() -> (Operandi, u64, Rect) {
    let mut a = box_app();
    let mesh = a.editor.scene.items[0].id;
    a.camera.distance = 20.;
    a.run(Command::Mode(Mode::Item));
    a.run(Command::ClearSelection);
    (a, mesh, view_rect())
}

/// A new Mandelbulb moved to `at`; the selection cleared.
fn add_sdf(a: &mut Operandi, at: DVec3) -> u64 {
    a.run(Command::AddItem(AddItemKind::Mandelbulb));
    let id = a.editor.scene.selection.item.unwrap();
    a.editor.scene.item_mut(id).unwrap().transform.translation = at;
    a.run(Command::ClearSelection);
    id
}

fn on_box(a: &Operandi, at: DVec3, r: Rect) -> Pos2 {
    a.camera.project(at, r).expect("the box is in view").0
}

#[test]
fn a_click_on_the_march_box_selects_the_sdf_item() {
    let (mut a, _mesh, r) = scene();
    let sdf = add_sdf(&mut a, DVec3::new(5., 0., 0.));
    let p = on_box(&a, DVec3::new(5., 0., 0.), r);
    assert_eq!(a.pick_component(p, r), Some((sdf, Component::Item)));
    assert!(a.select_at(p, r, Modifiers::NONE));
    assert_eq!(a.editor.scene.selected_items(), [sdf]);
}

#[test]
fn a_mesh_in_front_of_the_box_still_wins() {
    let (mut a, mesh, r) = scene();
    // The box sits below the cube: the top-view ray reaches the cube first.
    let _sdf = add_sdf(&mut a, DVec3::new(0., -3., 0.));
    let p = on_box(&a, DVec3::ZERO, r);
    assert_eq!(a.pick_component(p, r), Some((mesh, Component::Item)));
}

#[test]
fn a_click_away_from_the_box_picks_nothing() {
    let (mut a, _mesh, r) = scene();
    let _sdf = add_sdf(&mut a, DVec3::new(5., 0., 0.));
    let away = on_box(&a, DVec3::new(10., 0., 0.), r);
    assert_eq!(a.pick_component(away, r), None);
    a.select_at(away, r, Modifiers::NONE);
    assert!(a.editor.scene.selected_items().is_empty());
}

#[test]
fn hidden_and_select_no_sdf_boxes_are_not_picked() {
    let (mut a, _mesh, r) = scene();
    let sdf = add_sdf(&mut a, DVec3::new(5., 0., 0.));
    let p = on_box(&a, DVec3::new(5., 0., 0.), r);
    a.editor.scene.item_mut(sdf).unwrap().visible = false;
    assert_eq!(a.pick_component(p, r), None);
    a.editor.scene.item_mut(sdf).unwrap().visible = true;
    a.run(Command::EditItemCommon {
        items: vec![sdf],
        edit: ItemCommonEdit::Select(Choice::No),
    });
    assert_eq!(a.pick_component(p, r), None);
}

#[test]
fn other_modes_do_not_pick_boxes() {
    let (mut a, _mesh, r) = scene();
    let _sdf = add_sdf(&mut a, DVec3::new(5., 0., 0.));
    let p = on_box(&a, DVec3::new(5., 0., 0.), r);
    a.run(Command::Mode(Mode::Polygon));
    assert_eq!(a.pick_component(p, r), None);
    a.run(Command::Mode(Mode::Item));
    assert!(a.pick_component(p, r).is_some());
}

#[test]
fn field_scale_resizes_the_pickable_box() {
    let (mut a, _mesh, r) = scene();
    let sdf = add_sdf(&mut a, DVec3::new(5., 0., 0.));
    // Default Field Scale 1: bounds span ±1.5 around the item.
    let outside_default = on_box(&a, DVec3::new(5. + 2., 0., 0.), r);
    assert_eq!(a.pick_component(outside_default, r), None);
    // Field Scale 2: bounds span ±3, so the point at +2 is inside.
    a.editor
        .scene
        .item_mut(sdf)
        .unwrap()
        .sdf
        .as_mut()
        .unwrap()
        .scale = 2.0;
    let inside_scaled = on_box(&a, DVec3::new(5. + 2., 0., 0.), r);
    assert_eq!(
        a.pick_component(inside_scaled, r),
        Some((sdf, Component::Item))
    );
    // Field Scale 0.5: the box shrinks to ±0.75 and the centre still picks.
    a.editor
        .scene
        .item_mut(sdf)
        .unwrap()
        .sdf
        .as_mut()
        .unwrap()
        .scale = 0.5;
    let outside_shrunk = on_box(&a, DVec3::new(5. + 1., 0., 0.), r);
    assert_eq!(a.pick_component(outside_shrunk, r), None);
    let centre = on_box(&a, DVec3::new(5., 0., 0.), r);
    assert_eq!(a.pick_component(centre, r), Some((sdf, Component::Item)));
}

#[test]
fn uniform_item_scale_resizes_the_pickable_box() {
    let (mut a, _mesh, r) = scene();
    let sdf = add_sdf(&mut a, DVec3::new(5., 0., 0.));
    let outside_default = on_box(&a, DVec3::new(5. + 2., 0., 0.), r);
    assert_eq!(a.pick_component(outside_default, r), None);
    a.editor.scene.item_mut(sdf).unwrap().transform.scale = DVec3::splat(2.0);
    let inside_scaled = on_box(&a, DVec3::new(5. + 2., 0., 0.), r);
    assert_eq!(
        a.pick_component(inside_scaled, r),
        Some((sdf, Component::Item))
    );
}

#[test]
fn a_ray_enters_the_near_face_and_misses_outside() {
    let (lo, hi) = (DVec3::splat(-1.), DVec3::splat(1.));
    let z = DVec3::Z;
    assert_eq!(
        super::pick_sdf::ray_box(DVec3::new(0., 0., -5.), z, lo, hi),
        Some(4.)
    );
    assert_eq!(
        super::pick_sdf::ray_box(DVec3::new(3., 0., -5.), z, lo, hi),
        None
    );
    // Starting inside enters at once.
    assert_eq!(super::pick_sdf::ray_box(DVec3::ZERO, z, lo, hi), Some(0.));
    // A box entirely behind the ray's origin is not hit.
    assert_eq!(
        super::pick_sdf::ray_box(DVec3::new(0., 0., 5.), z, lo, hi),
        None
    );
}
