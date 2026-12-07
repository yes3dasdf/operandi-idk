//! P4 golden images: the same neutral packet through Cycles and tetopath
//! must agree on framing and exposure (docs/additions/tetopath-integration-todo.md).
//!
//! This is the second half of P4. The first half compares the tetopath CLI
//! and library byte for byte; this one renders one simple scene through both
//! engines and checks what a user sees first: the object sits in the same
//! place and the picture has the same brightness. Materials, noise and
//! sampling stay outside the tolerance on purpose — the renderer notes own
//! those differences.
//!
//! Opt-in, needs both built libraries (scripts/build-cycles.sh and
//! scripts/build-tetopath.sh):
//!
//! ```text
//! cargo test -p operandi-app --features cycles,tetopath \
//!     cycles_and_tetopath_agree_on_framing_and_exposure -- --ignored --nocapture
//! ```

use glam::DVec3;
use operandi_cycles::RenderControl;
use operandi_tetopath::Backend;

/// Picture size for the comparison. Small enough for the CPU backends, large
/// enough that framing differences show in the masks.
const WIDTH: u32 = 160;
const HEIGHT: u32 = 120;
/// Samples per pixel: above the noise floor, far below what a golden image
/// of the materials would need.
const SAMPLES: u32 = 32;

/// Where the framing numbers came from, so a failure says what moved.
#[derive(Debug)]
struct Framing {
    /// Object centroid offset in fractions of the picture's width/height.
    centroid: (f32, f32),
    /// tetopath's mask size over Cycles' (1.0 is equal).
    width_ratio: f32,
    height_ratio: f32,
    area_ratio: f32,
}

/// One box lit by the studio sun and world, both engines' shared defaults.
fn parity_scene() -> operandi_core::Scene {
    let mut scene = operandi_core::Scene::default();
    scene.new_mesh().expect("a new mesh item");
    {
        let item = scene.active_mut().expect("an active item");
        item.mesh = operandi_core::Mesh::box_mesh(DVec3::ZERO, DVec3::splat(1.0), 2)
            .expect("a unit box")
            .into();
        for face in &mut item.mesh.faces {
            face.material = "Parity Red".into();
        }
    }
    // A red surface keeps the object separable from the bluish studio world
    // whatever the exposure, so the framing check does not depend on the two
    // engines' shading models agreeing.
    scene.materials.insert(
        "Parity Red".into(),
        operandi_core::Material {
            color: [0.8, 0.1, 0.06],
            diffuse: 1.0,
            ..Default::default()
        },
    );
    scene
}

/// A three-quarter view of the box, close enough that the silhouette has
/// background around it on every side.
fn parity_view() -> operandi_cycles::View {
    let eye = DVec3::new(2.0, 1.3, 2.6);
    let forward = (-eye).normalize();
    let right = forward.cross(DVec3::Y).normalize();
    let up = right.cross(forward);
    operandi_cycles::View::perspective(eye, right, up, forward, 0.35)
}

fn luminance(rgba: &[f32]) -> Vec<f32> {
    rgba.as_chunks::<4>()
        .0
        .iter()
        .map(|p| 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2])
        .collect()
}

fn mean(values: &[f32]) -> f32 {
    if values.is_empty() {
        return 0.0;
    }
    values.iter().sum::<f32>() / values.len() as f32
}

/// Which pixels show the red box: `r - b` well above the bluish world's.
fn object_mask(rgba: &[f32]) -> Vec<bool> {
    let strongest = rgba
        .as_chunks::<4>()
        .0
        .iter()
        .map(|p| p[0] - p[2])
        .fold(0.0f32, f32::max);
    let cut = strongest * 0.4;
    rgba.as_chunks::<4>()
        .0
        .iter()
        .map(|p| p[0] - p[2] > cut)
        .collect()
}

/// Centroid and extents of `mask`, in fractions of the picture.
fn framing_of(mask: &[bool]) -> Option<(f32, f32, f32, f32, f32)> {
    let (w, h) = (WIDTH as f32, HEIGHT as f32);
    let (mut sx, mut sy, mut count) = (0.0f32, 0.0f32, 0u32);
    let (mut lo_x, mut hi_x, mut lo_y, mut hi_y) = (w, -1.0f32, h, -1.0f32);
    for (index, &on) in mask.iter().enumerate() {
        if !on {
            continue;
        }
        let x = (index as u32 % WIDTH) as f32;
        let y = (index as u32 / WIDTH) as f32;
        sx += x;
        sy += y;
        count += 1;
        lo_x = lo_x.min(x);
        hi_x = hi_x.max(x);
        lo_y = lo_y.min(y);
        hi_y = hi_y.max(y);
    }
    if count == 0 {
        return None;
    }
    let n = count as f32;
    Some((
        sx / n / w,
        sy / n / h,
        (hi_x - lo_x + 1.0) / w,
        (hi_y - lo_y + 1.0) / h,
        n / (w * h),
    ))
}

fn framing(cycles: &[f32], tetopath: &[f32]) -> Framing {
    let a = framing_of(&object_mask(cycles)).expect("Cycles drew the box");
    let b = framing_of(&object_mask(tetopath)).expect("tetopath drew the box");
    Framing {
        centroid: (b.0 - a.0, b.1 - a.1),
        width_ratio: b.2 / a.2,
        height_ratio: b.3 / a.3,
        area_ratio: b.4 / a.4,
    }
}

/// Framing and exposure in one pass, so the ignored test reads as the two
/// criteria in the P4 entry.
#[test]
#[ignore = "needs both renderers: cargo test -p operandi-app --features cycles,tetopath -- --ignored"]
fn cycles_and_tetopath_agree_on_framing_and_exposure() {
    let scene = parity_scene();
    let meshes = operandi_cycles::scene_meshes(&scene).expect("render meshes");
    let mut settings = operandi_cycles::Settings::studio(WIDTH, HEIGHT, parity_view());
    settings.samples = SAMPLES;
    settings.denoise = false;
    settings.adaptive_threshold = 0.0;
    settings.time_limit = 0.0;
    // Both on the CPU: one backend to reason about, and the comparison does
    // not depend on a graphics card's fast-math.
    settings.gpu = false;

    let cycles = operandi_cycles::render(&meshes, &settings).expect("Cycles render");

    let mut report = String::new();
    let tetopath = operandi_tetopath::preview::render_preview(
        &meshes,
        &settings,
        &RenderControl::default(),
        Backend::Cpu,
        |r| report = r.summary(),
    )
    .expect("tetopath render");
    eprintln!("tetopath translation report: {report:?}");

    assert_eq!((tetopath.width, tetopath.height), (WIDTH, HEIGHT));

    // Exposure: the same scene at the same EV is within about half a stop
    // either way. The measured value is printed so a drift shows.
    let cycles_luma = luminance(&cycles.rgba);
    let tetopath_luma = luminance(&tetopath.rgba);
    let exposure = mean(&tetopath_luma) / mean(&cycles_luma);
    eprintln!("exposure ratio (tetopath / Cycles): {exposure:.3}");

    let f = framing(&cycles.rgba, &tetopath.rgba);
    eprintln!("framing: {f:?}");

    assert!(
        (0.7..=1.4).contains(&exposure),
        "the engines disagree on exposure: ratio {exposure:.3}"
    );
    assert!(
        f.centroid.0.abs() < 0.02 && f.centroid.1.abs() < 0.02,
        "the box moved: centroid offset {:?}",
        f.centroid
    );
    assert!(
        (0.9..=1.1).contains(&f.width_ratio) && (0.9..=1.1).contains(&f.height_ratio),
        "the box changed size: width x{:.3}, height x{:.3}",
        f.width_ratio,
        f.height_ratio
    );
    assert!(
        (0.8..=1.25).contains(&f.area_ratio),
        "the silhouette changed: area x{:.3}",
        f.area_ratio
    );
}

/// The metrics themselves, without a renderer: one picture compared with
/// itself passes, a shifted one moves the centroid and a brighter one moves
/// the exposure ratio. Keeps a broken helper from hiding behind `#[ignore]`.
#[test]
fn the_parity_metrics_see_a_shift_and_a_gain() {
    let mut picture = vec![0.0f32; (WIDTH * HEIGHT * 4) as usize];
    let mut paint = |x0: u32, y0: u32| {
        for y in y0..y0 + 20 {
            for x in x0..x0 + 30 {
                let i = ((y * WIDTH + x) * 4) as usize;
                picture[i] = 0.8;
                picture[i + 1] = 0.1;
                picture[i + 2] = 0.06;
                picture[i + 3] = 1.0;
            }
        }
    };
    paint(40, 50);
    let same = framing(&picture, &picture);
    assert_eq!(same.centroid, (0.0, 0.0));
    assert!((same.width_ratio - 1.0).abs() < 1e-6);

    // Shift the box and double its brightness.
    let mut moved = vec![0.0f32; picture.len()];
    let mut paint_moved = |x0: u32, y0: u32| {
        for y in y0..y0 + 20 {
            for x in x0..x0 + 30 {
                let i = ((y * WIDTH + x) * 4) as usize;
                moved[i] = 1.6;
                moved[i + 1] = 0.2;
                moved[i + 2] = 0.12;
                moved[i + 3] = 1.0;
            }
        }
    };
    paint_moved(50, 50);
    let shifted = framing(&picture, &moved);
    assert!(shifted.centroid.0.abs() > 0.02, "{shifted:?}");
    let gain = mean(&luminance(&moved)) / mean(&luminance(&picture));
    assert!((gain - 2.0).abs() < 0.05, "gain {gain}");
}
