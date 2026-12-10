//! The Live Render strip's tests (render/live_strip.rs): every control is a
//! thin call into the Preview's own state, so these check that state rather
//! than a second copy.
use crate::preview::Quality;
use crate::tests::box_app;

#[test]
fn live_opens_starts_and_stops_the_preview() {
    let mut a = box_app();
    assert!(!a.preview.open);
    a.preview_live_toggle();
    assert!(a.preview.open, "Live opens the Preview");
    assert!(
        a.preview.autostart,
        "Live starts even when the preference opens the Preview paused"
    );
    a.preview_live_toggle();
    assert!(!a.preview.open, "Stop closes it");
    assert!(!a.preview.has_picture(), "Stop lets go of the picture");
}

#[test]
fn sync_now_keeps_the_display_chain_and_the_quality() {
    let mut a = box_app();
    a.preview.lut = crate::preview::Lut::Aces;
    a.preview.saved.exposure_ev = 1.5;
    a.preview.camera = Some(42);
    a.preview_set_quality(Quality::Draft);
    a.preview_sync_now();
    assert!(a.preview.open, "Sync opens the Preview when it is closed");
    assert_eq!(a.preview.lut, crate::preview::Lut::Aces);
    assert_eq!(a.preview.saved.exposure_ev, 1.5);
    assert_eq!(a.preview.camera, Some(42));
    assert_eq!(Quality::of_saved(&a.preview.saved), Some(Quality::Draft));
    assert!(a.status.contains("synced"), "{}", a.status);
}

#[test]
fn quality_presets_write_only_the_preview_settings() {
    let mut a = box_app();
    let before = a.editor.scene.clone();
    for quality in Quality::ALL {
        a.preview_set_quality(quality);
        assert_eq!(
            (
                a.preview.saved.samples,
                a.preview.saved.threshold,
                a.preview.saved.adaptive_min_samples
            ),
            quality.values()
        );
        assert_eq!(Quality::of_saved(&a.preview.saved), Some(quality));
    }
    assert_eq!(a.editor.scene, before, "no scene or Render item write");
}

#[test]
fn snapshot_without_a_picture_reports_and_saves_nothing() {
    let mut a = box_app();
    a.preview_snapshot();
    assert!(a.status.contains("no picture"), "{}", a.status);
}
