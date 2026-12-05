//! The §5.2 cycle-through check, Cycles half: a cube rendered through
//! [`camera_view`] must land where that same `View` projects it, including a
//! film-shifted camera. The tetopath half is `camera_framing_matches_the_view`
//! in `crates/operandi-tetopath`. Together they catch a right/up/forward or
//! film-fit mistake in either renderer.
#![cfg_attr(not(feature = "cycles"), allow(dead_code))]
use super::*;
use operandi_core::camera_light;
use operandi_core::mesh::Mesh;
use operandi_core::scene::Transform;

/// A red unit cube at the origin, a camera 4 m down +Z looking at it, and the
/// default light. `film_offset` is in metres on the camera's film.
fn framed_scene(film_offset: [f64; 2]) -> Scene {
    let mut scene = Scene::default();
    scene.new_mesh().expect("add the cube");
    scene.active_mut().expect("a cube item").mesh =
        Mesh::box_mesh(DVec3::new(-0.5, -0.5, -0.5), DVec3::new(0.5, 0.5, 0.5), 1)
            .expect("a unit cube")
            .into();
    scene
        .add_default_camera_and_light()
        .expect("add a camera and light");
    let eye = DVec3::new(0.0, 0.0, 4.0);
    let id = scene.render_camera().expect("the default camera");
    let item = scene
        .items
        .iter_mut()
        .find(|i| i.id == id)
        .expect("the camera item");
    // XYZ rotation order, as `look_at_rotation` returns angles in.
    item.transform = Transform {
        translation: eye,
        rotation: camera_light::look_at_rotation(eye, DVec3::ZERO),
        ..Transform::default()
    };
    item.camera.as_mut().expect("camera settings").film_offset = film_offset;
    // A saturated surface finds the silhouette independently of exposure.
    for node in &mut scene.shader_tree.nodes {
        if let NodeKind::Material(material) = &mut node.kind {
            material.diffuse_color = [0.9, 0.1, 0.1];
        }
    }
    scene
}

/// Where `view` puts the cube's eight corners, as a pixel bounding box.
fn projected_cube(view: &View, width: u32, height: u32) -> (f64, f64, f64, f64) {
    let aspect = f64::from(width) / f64::from(height.max(1));
    let tan = view.half_height_tan;
    let mut bounds = (f64::MAX, f64::MAX, f64::MIN, f64::MIN);
    for x in [-0.5_f64, 0.5] {
        for y in [-0.5_f64, 0.5] {
            for z in [-0.5_f64, 0.5] {
                let rel = DVec3::new(x, y, z) - view.position;
                let depth = rel.dot(view.forward);
                // Camera-plane coordinates in units of half the picture's
                // height; the picture spans `aspect` either side in x.
                let u = rel.dot(view.right) / (depth * tan);
                let v = rel.dot(view.up) / (depth * tan);
                // Cycles moves the view plane by the film offset, so a
                // positive shift moves the picture's content the other way.
                let px = f64::from(width) * ((u / aspect - view.shift[0]) + 1.0) / 2.0;
                let py = f64::from(height) * (1.0 - v + view.shift[1]) / 2.0;
                bounds.0 = bounds.0.min(px);
                bounds.1 = bounds.1.min(py);
                bounds.2 = bounds.2.max(px);
                bounds.3 = bounds.3.max(py);
            }
        }
    }
    bounds
}

/// The lit red pixels' bounding box in `image`.
fn red_bounds(image: &Image) -> Option<(f64, f64, f64, f64)> {
    let (mut min_x, mut min_y) = (i32::MAX, i32::MAX);
    let (mut max_x, mut max_y) = (-1, -1);
    for y in 0..image.height as usize {
        for x in 0..image.width as usize {
            let i = (y * image.width as usize + x) * 4;
            let (r, g, b) = (image.rgba[i], image.rgba[i + 1], image.rgba[i + 2]);
            if r > 0.005 && r > g * 1.5 && r > b * 1.5 {
                min_x = min_x.min(x as i32);
                min_y = min_y.min(y as i32);
                max_x = max_x.max(x as i32);
                max_y = max_y.max(y as i32);
            }
        }
    }
    (max_x >= 0).then(|| (min_x as f64, min_y as f64, max_x as f64, max_y as f64))
}

fn render_through(film_offset: [f64; 2], width: u32, height: u32) -> (Image, View) {
    let scene = framed_scene(film_offset);
    let aspect = f64::from(width) / f64::from(height.max(1));
    let view = scene_camera_view(&scene, aspect).expect("the scene camera as a View");
    let mut settings = Settings::studio(width, height, view);
    settings.samples = 8;
    settings.gpu = false;
    settings.denoise = false;
    settings.threads = 1;
    let meshes = scene_meshes(&scene).expect("meshes");
    let image = render(&meshes, &settings).expect("render");
    (image, view)
}

fn assert_framing(film_offset: [f64; 2], width: u32, height: u32) {
    let (image, view) = render_through(film_offset, width, height);
    let got = red_bounds(&image).expect("the cube rendered");
    let want = projected_cube(&view, width, height);
    for (name, got, want) in [
        ("left", got.0, want.0),
        ("top", got.1, want.1),
        ("right", got.2, want.2),
        ("bottom", got.3, want.3),
    ] {
        assert!(
            (got - want).abs() <= 6.0,
            "{name} edge: Cycles puts it at {got}, the View projects {want} \
             ({}x{}, offset {film_offset:?})",
            width,
            height,
        );
    }
}

#[test]
fn cube_frames_where_the_camera_view_projects_it() {
    assert_framing([0.0, 0.0], 160, 120);
}

#[test]
fn film_shift_moves_the_picture_where_the_view_says() {
    // 3.6 mm across the fitted 36 mm picture width: 0.2 half-widths.
    assert_framing([0.0036, 0.0], 160, 120);
}
