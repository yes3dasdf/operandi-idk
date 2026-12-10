//! Direct Caustics (Direct Caustics spec v1, DC-01..03): caustics cast by
//! the scene's own lights through glass, rendered with Cycles' manifold
//! next event estimation and Operandi's caustics-only lights.
use super::*;
use operandi_core::camera_light::LightSettings;
use operandi_core::scene::Transform;

/// A spot light 3 m up aiming straight down, cone 10°, that does only
/// caustics (Affect Diffuse and Specular 0, Affect Caustics 100 %), and
/// optionally a second wide spot with Affect Caustics 0 (DC-03).
fn lights(direct: bool, caustics: f64, fill: bool) -> Scene {
    let mut scene = Scene::default();
    scene.render.direct_caustics.enabled = direct;
    let down = Transform {
        translation: DVec3::new(0.0, 3.0, 0.0),
        rotation: DVec3::new(-std::f64::consts::FRAC_PI_2, 0.0, 0.0),
        ..Default::default()
    };
    let mut spot = LightSettings::new(LightKind::Spot);
    spot.cone_angle = 10f64.to_radians();
    spot.radius = 0.0;
    spot.affect_diffuse = 0.0;
    spot.affect_specular = 0.0;
    spot.stored.affect_caustics = caustics;
    scene.add_light(spot, down.clone()).unwrap();
    if fill {
        let mut wide = LightSettings::new(LightKind::Spot);
        wide.cone_angle = 120f64.to_radians();
        wide.stored.affect_caustics = 0.0;
        scene.add_light(wide, down).unwrap();
    }
    scene
}

#[test]
fn caustics_only_copies_follow_affect_caustics() {
    // Off: the caustic light lights nothing, so it is left out.
    assert!(scene_lights(&lights(false, 1.0, false)).is_empty());
    // On: one caustics-only copy at Affect Caustics' share.
    let full = scene_lights(&lights(true, 1.0, false));
    assert_eq!(full.len(), 1);
    assert!(full[0].caustics_only && !full[0].visible_to_camera);
    assert!((full[0].direction - -DVec3::Y).length() < 1e-9);
    let half = scene_lights(&lights(true, 0.5, false));
    assert!((half[0].strength[0] - 0.5 * full[0].strength[0]).abs() < 1e-4);
    // DC-02: Affect Caustics 0 leaves nothing.
    assert!(scene_lights(&lights(true, 0.0, false)).is_empty());
    // DC-03: the fill light stays an ordinary light with no copy.
    let both = scene_lights(&lights(true, 1.0, true));
    assert_eq!(both.iter().filter(|l| l.caustics_only).count(), 1);
    assert_eq!(both.len(), 2);
    assert!(Rays::from_render(&lights(true, 1.0, false).render).direct_caustics);
}
