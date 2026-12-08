//! Light extras (W5): emission exposure, tetopath's shadow samples,
//! softness and bias, two-sided area emission and the rig role. The editor
//! side is the source of truth; the tetopath packet test checks the same
//! values reach the engine.
use operandi_core::camera_light::*;
use operandi_core::*;

fn new_scene() -> Editor {
    let mut e = Editor::default();
    e.scene.new_mesh().unwrap();
    e.scene.add_default_camera_and_light().unwrap();
    e.next_item_id = e.scene.next_id;
    e
}

fn new_light(e: &mut Editor, kind: LightKind) -> u64 {
    e.dispatch(Command::NewLight(kind)).unwrap();
    e.scene.selection.item.unwrap()
}

fn light(e: &Editor, id: u64) -> &LightSettings {
    scene_light(&e.scene, id)
}

fn scene_light(scene: &Scene, id: u64) -> &LightSettings {
    scene
        .items
        .iter()
        .find(|i| i.id == id)
        .unwrap()
        .light
        .as_ref()
        .unwrap()
}

fn edit(e: &mut Editor, id: u64, edit: LightEdit) -> Result<()> {
    e.dispatch(Command::EditLight { item: id, edit })
}

fn round_trip(scene: &Scene) -> Scene {
    persistence::decode(&persistence::encode(scene).unwrap()).unwrap()
}

#[test]
fn defaults_change_nothing_and_keep_the_old_version() {
    // All six extras at their defaults leave the light exactly as before:
    // the scene still saves at the version it had, and reopens unchanged.
    let mut e = new_scene();
    let id = new_light(&mut e, LightKind::Area);
    let l = light(&e, id);
    assert_eq!(l.exposure, 0.0);
    assert_eq!(l.shadow_samples, 1);
    assert_eq!(l.shadow_softness, 0.0);
    assert_eq!(l.shadow_bias, 0.0);
    assert!(!l.two_sided);
    assert!(!l.bounce_card);
    assert_eq!(l.role, LightRole::Other);
    assert!(
        String::from_utf8_lossy(&persistence::encode(&e.scene).unwrap())
            .contains("\"version\": 33")
    );
    assert_eq!(round_trip(&e.scene), e.scene);
}

#[test]
fn every_extra_is_one_named_undo_step() {
    let mut e = new_scene();
    let id = new_light(&mut e, LightKind::Area);
    let before = light(&e, id).clone();
    for (change, name) in [
        (LightEdit::Exposure(1.5), "Light Exposure"),
        (LightEdit::ShadowSamples(8), "Shadow Samples"),
        (LightEdit::ShadowSoftness(0.5), "Shadow Softness"),
        (LightEdit::ShadowBias(0.01), "Shadow Bias"),
        (LightEdit::TwoSided(true), "Two-Sided"),
        (LightEdit::BounceCard(true), "Bounce Card"),
        (LightEdit::Role(LightRole::Key), "Light Role"),
    ] {
        let steps = e.history.undo.len();
        edit(&mut e, id, change).unwrap();
        assert_eq!(e.history.undo.len(), steps + 1, "{name}: one undo step");
        assert_eq!(&e.history.undo.last().unwrap().label, name);
    }
    assert_eq!(light(&e, id).exposure, 1.5);
    assert_eq!(light(&e, id).shadow_samples, 8);
    assert_eq!(light(&e, id).shadow_softness, 0.5);
    assert_eq!(light(&e, id).shadow_bias, 0.01);
    assert!(light(&e, id).two_sided);
    assert!(light(&e, id).bounce_card);
    assert_eq!(light(&e, id).role, LightRole::Key);
    for _ in 0..7 {
        e.dispatch(Command::Undo).unwrap();
    }
    assert_eq!(light(&e, id), &before);
    for _ in 0..7 {
        e.dispatch(Command::Redo).unwrap();
    }
    assert_eq!(light(&e, id).role, LightRole::Key);
}

#[test]
fn out_of_range_values_are_refused() {
    let mut e = new_scene();
    let id = new_light(&mut e, LightKind::Spot);
    for change in [
        LightEdit::Exposure(20.5),
        LightEdit::ShadowSamples(0),
        LightEdit::ShadowSamples(17),
        LightEdit::ShadowSoftness(1.5),
        LightEdit::ShadowBias(1.5),
    ] {
        assert!(edit(&mut e, id, change).is_err());
    }
    assert_eq!(light(&e, id), &LightSettings::new(LightKind::Spot));
}

#[test]
fn extras_save_at_the_new_version_and_reopen() {
    let mut e = new_scene();
    let id = new_light(&mut e, LightKind::Area);
    edit(&mut e, id, LightEdit::Exposure(-1.25)).unwrap();
    edit(&mut e, id, LightEdit::ShadowSamples(12)).unwrap();
    edit(&mut e, id, LightEdit::ShadowSoftness(0.75)).unwrap();
    edit(&mut e, id, LightEdit::ShadowBias(0.02)).unwrap();
    edit(&mut e, id, LightEdit::TwoSided(true)).unwrap();
    edit(&mut e, id, LightEdit::BounceCard(true)).unwrap();
    edit(&mut e, id, LightEdit::Role(LightRole::Fill)).unwrap();
    let bytes = persistence::encode(&e.scene).unwrap();
    assert!(
        String::from_utf8_lossy(&bytes).contains("\"version\": 95"),
        "a light with extras needs native version 95"
    );
    let reopened = persistence::decode(&bytes).unwrap();
    assert_eq!(reopened, e.scene);
    let l = scene_light(&reopened, id);
    assert_eq!(l.exposure, -1.25);
    assert_eq!(l.shadow_samples, 12);
    assert_eq!(l.shadow_softness, 0.75);
    assert_eq!(l.shadow_bias, 0.02);
    assert!(l.two_sided);
    assert!(l.bounce_card);
    assert_eq!(l.role, LightRole::Fill);
}

#[test]
fn role_labels_cover_the_rig() {
    let labels: Vec<_> = LightRole::ALL.iter().map(|r| r.label()).collect();
    assert_eq!(labels, ["Key", "Fill", "Rim", "Practical", "Other"]);
}
