//! The render world from environments (specifications:
//! environments-2026-11-09, "ENV"): the studio default, the §4 formulas in
//! Cycles, "newest visible wins" per ray kind (§6, §10), and scenes.
use super::*;
use operandi_core::environment::EnvironmentMaterial;

/// Operandi's spherical image frame in Cycles' equirectangular one (the
/// coordinate remap the deleted C bridge applied; kept here as the
/// reference the packet's `to_image` is checked against).
fn image_frame_to_cycles() -> glam::DMat3 {
    glam::DMat3::from_cols(
        glam::DVec3::new(0.0, 1.0, 0.0),
        glam::DVec3::new(0.0, 0.0, 1.0),
        glam::DVec3::new(1.0, 0.0, 0.0),
    )
}

/// A Light Probe's image frame in Cycles' mirror-ball one (see above).
fn probe_frame_to_cycles() -> glam::DMat3 {
    glam::DMat3::from_cols(
        glam::DVec3::new(1.0, 0.0, 0.0),
        glam::DVec3::new(0.0, 0.0, 1.0),
        glam::DVec3::new(0.0, -1.0, 0.0),
    )
}

const RED: [f32; 3] = [1.0, 0.0, 0.0];
const GREEN: [f32; 3] = [0.0, 1.0, 0.0];

fn close(a: [f32; 3], b: [f32; 3], tolerance: f32) -> bool {
    (0..3).all(|i| (a[i] - b[i]).abs() <= tolerance)
}

fn constant(color: [f32; 3]) -> EnvironmentLayer {
    EnvironmentLayer::flat(color, 1.0)
}

/// The default 4 Color Gradient environment (ENV §3), Intensity 1.
fn four_color() -> EnvironmentLayer {
    EnvironmentLayer {
        material: EnvironmentMaterial::default(),
        intensity: 1.0,
        up: DVec3::Y,
        visible: [true; 4],
        material_opacity: 1.0,
        material_invert: false,
        layers: Vec::new(),
        item_inverse: glam::DMat3::IDENTITY,
        sky: None,
    }
}

fn up(degrees: f64) -> DVec3 {
    let r = degrees.to_radians();
    DVec3::new(0.0, r.sin(), -r.cos())
}

/// Studio settings (no scene) keep the old flat sky: [0.55, 0.6, 0.7] ×
/// 0.6, seen by every ray.
#[test]
fn studio_world_is_the_old_flat_sky() {
    let s = Settings::studio(
        4,
        4,
        View::perspective(DVec3::Z, DVec3::X, DVec3::Y, -DVec3::Z, 0.5),
    );
    assert_eq!(s.world, vec![EnvironmentLayer::flat([0.55, 0.6, 0.7], 0.6)]);
    for direction in [DVec3::Y, -DVec3::Y, DVec3::X] {
        let c = s.world[0].radiance(direction);
        assert!(close(c, [0.33, 0.36, 0.42], 1e-6), "{c:?}");
    }
    assert!(close(
        environment_fog_color(&s.world),
        [0.33, 0.36, 0.42],
        1e-6
    ));
    assert_eq!(environment_fog_color(&[]), [0.0; 3]);
}

/// ENV §4's worked check on the Rust side: 30° up is 0.865.
#[test]
fn worked_check_in_the_reference() {
    let e = four_color();
    assert!((e.radiance(up(30.0))[0] - 0.865).abs() < 1e-6);
    assert!(close(e.radiance(DVec3::Y), [0.9; 3], 1e-6));
    assert!(close(e.radiance(-DVec3::Y), [0.03; 3], 1e-6));
    // The up axis turns the gradient.
    let tipped = EnvironmentLayer {
        up: -DVec3::Y,
        ..four_color()
    };
    assert!(close(tipped.radiance(DVec3::Y), [0.03; 3], 1e-6));
}

/// Rotation's sign (HDRI stage 1): an environment image turned +90° on its
/// Texture Locator heading reads, in Cycles' Environment Texture, the same
/// pixel the viewport sky reads (`environment_image_uv`), and what was
/// straight ahead (+Z) is then seen along +X.
#[test]
fn environment_image_rotation_matches_the_viewport() {
    let mut editor = operandi_core::Editor::default();
    editor
        .dispatch(operandi_core::Command::SetEnvironmentImage {
            path: "/hdri/sky.hdr".into(),
            width: 64,
            height: 32,
            item: None,
        })
        .unwrap();
    let env = editor.scene.environments().next().unwrap().id;
    let (locator, _) = editor.scene.environment_image_heading(env).unwrap();
    let mut t = editor
        .scene
        .items
        .iter()
        .find(|i| i.id == locator)
        .unwrap()
        .transform
        .clone();
    t.rotation.y = 90f64.to_radians();
    editor
        .dispatch(operandi_core::Command::ItemTransform {
            item: locator,
            transform: t,
        })
        .unwrap();
    let item = editor.scene.items.iter().find(|i| i.id == env).unwrap();
    let layer = EnvironmentLayer::of(&editor.scene, item).unwrap();
    let to_image = layer.layers[0].to_image;
    // Cycles: direction_to_equirectangular, v from the bottom row.
    let cycles_uv = |d: DVec3| {
        let c = image_frame_to_cycles() * to_image * d.normalize();
        let u = 0.5 - c.y.atan2(c.x) / std::f64::consts::TAU;
        let v = 0.5 + c.z.atan2(c.x.hypot(c.y)) / std::f64::consts::PI;
        [u.rem_euclid(1.0), 1.0 - v]
    };
    for d in [
        DVec3::X,
        DVec3::Z,
        -DVec3::X,
        DVec3::new(0.3, 0.5, -0.8),
        DVec3::new(-0.6, -0.2, 0.1),
    ] {
        let a = cycles_uv(d);
        let b = operandi_core::environment::environment_image_uv(to_image, d);
        assert!(
            (a[0] - b[0]).abs() < 1e-9 && (a[1] - b[1]).abs() < 1e-9,
            "{d}: {a:?} {b:?}"
        );
    }
    let ahead = operandi_core::environment::environment_image_uv(glam::DMat3::IDENTITY, DVec3::Z);
    let seen = operandi_core::environment::environment_image_uv(to_image, DVec3::X);
    assert!((ahead[0] - seen[0]).abs() < 1e-9);
}

/// Light Probe (ETL-Q02): Cycles' Mirror Ball Environment Texture reads
/// the pixel `environment_probe_uv` gives, turned by the locator.
#[test]
fn light_probe_matches_the_viewport() {
    let mut editor = operandi_core::Editor::default();
    editor
        .dispatch(operandi_core::Command::SetEnvironmentImage {
            path: "/hdri/ball.hdr".into(),
            width: 64,
            height: 64,
            item: None,
        })
        .unwrap();
    let env = editor.scene.environments().next().unwrap().id;
    let (locator, _) = editor.scene.environment_image_heading(env).unwrap();
    let item = editor.scene.items.iter().find(|i| i.id == locator).unwrap();
    let mut settings = item.texture_locator().unwrap().clone();
    settings.projection = operandi_core::shader_tree::Projection::LightProbe;
    let mut transform = item.transform.clone();
    transform.rotation = DVec3::new(0.2, 0.9, -0.3);
    editor
        .dispatch(operandi_core::Command::ShaderTree(
            operandi_core::shader_tree::ShaderTreeEdit::SetLocator {
                locator,
                settings: Box::new(settings),
                transform,
                continuing: false,
            },
        ))
        .unwrap();
    let item = editor.scene.items.iter().find(|i| i.id == env).unwrap();
    let layer = EnvironmentLayer::of(&editor.scene, item).unwrap();
    assert!(layer.layers[0].light_probe);
    let to_image = layer.layers[0].to_image;
    // Cycles: direction_to_mirrorball, v from the bottom row.
    let cycles_uv = |d: DVec3| {
        let mut c = probe_frame_to_cycles() * to_image * d.normalize();
        c.y -= 1.0;
        c /= 2.0 * (-0.5 * c.y).max(0.0).sqrt();
        [0.5 * (c.x + 1.0), 1.0 - 0.5 * (c.z + 1.0)]
    };
    for d in [
        DVec3::X,
        DVec3::Z,
        -DVec3::X,
        DVec3::new(0.3, 0.5, -0.8),
        DVec3::new(-0.6, -0.2, 0.1),
    ] {
        let a = cycles_uv(d);
        let b = operandi_core::environment::environment_probe_uv(to_image, d);
        assert!(
            (a[0] - b[0]).abs() < 1e-9 && (a[1] - b[1]).abs() < 1e-9,
            "{d}: {a:?} {b:?}"
        );
    }
}

/// HDRI stage 5: a world with an environment picture is importance
/// sampled (the bridge builds Cycles' background light for it); a
/// gradient or constant world isn't, and the lights' rebuild key follows.
#[test]
fn an_environment_picture_turns_on_world_importance_sampling() {
    let mut world = vec![four_color()];
    assert!(!world_samples_image(&world));
    world[0].layers.push(EnvironmentTexture {
        source: EnvironmentTextureSource::Constant(RED),
        opacity: 1.0,
        mix: 0,
        invert: false,
        to_image: glam::DMat3::IDENTITY,
        light_probe: false,
    });
    assert!(!world_samples_image(&world));
    world.push(constant(GREEN));
    world[1].layers.push(EnvironmentTexture {
        source: EnvironmentTextureSource::Image("/hdri/sky.hdr".into()),
        opacity: 1.0,
        mix: 0,
        invert: false,
        to_image: glam::DMat3::IDENTITY,
        light_probe: false,
    });
    assert!(world_samples_image(&world));
    // From a scene: Load Image… on the environment turns it on.
    let mut editor = operandi_core::Editor::default();
    editor.scene.ensure_environment().unwrap();
    assert!(!world_samples_image(&scene_world(&editor.scene)));
    editor
        .dispatch(operandi_core::Command::SetEnvironmentImage {
            path: "/hdri/sky.hdr".into(),
            width: 8,
            height: 4,
            item: None,
        })
        .unwrap();
    assert!(world_samples_image(&scene_world(&editor.scene)));
}
