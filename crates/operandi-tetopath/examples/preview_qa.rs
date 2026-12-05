//! Temporary QA helper: render one saved scene through the same Preview
//! path the app uses, and print the translation report and any error.
//!
//! cargo run -p operandi-tetopath --features tetopath --example preview_qa -- <scene.opscene> [cpu|metal]

use glam::DVec3;
use operandi_core::{Editor, evaluate::Purpose};
use operandi_tetopath::{Backend, preview::render_preview};

fn main() {
    let mut args = std::env::args().skip(1);
    let path = args.next().expect("scene path");
    let backend = match args.next().as_deref() {
        Some("cpu") => Backend::Cpu,
        _ => Backend::Metal,
    };

    let root = std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("../../development/tetopath/install/share/tetopath");
    for (name, file) in [
        ("TETOPATH_METALLIB", "tetopath.metallib"),
        ("TETOPATH_SHADER_MANIFEST", "shader_manifest.json"),
    ] {
        if std::env::var_os(name).is_none() {
            unsafe { std::env::set_var(name, root.join(file)) };
        }
    }

    let scene = operandi_core::persistence::load(std::path::Path::new(&path)).expect("load scene");
    let editor = Editor {
        scene,
        ..Editor::default()
    };
    let scene = editor.evaluated(Purpose::Final).into_owned();
    let meshes = operandi_cycles::scene_meshes_at(&scene, true).expect("meshes");

    let eye = DVec3::new(0.0, 1.2, 3.2);
    let target = DVec3::new(0.0, 0.3, 0.0);
    let view = operandi_cycles::View::perspective(
        eye,
        DVec3::X,
        DVec3::Y,
        (target - eye).normalize(),
        0.35,
    );
    let mut settings = operandi_cycles::Settings::studio(160, 160, view)
        .with_only_scene_lights(&scene)
        .with_scene_world(&scene);
    settings.samples = 4;
    settings.denoise = false;
    settings.time_limit = 30.0;

    println!("meshes: {}", meshes.len());
    if let Ok(packet) = operandi_tetopath::packet::build_packet(
        &meshes,
        &settings,
        std::path::Path::new("development/gui-qa/packet-dump"),
    ) {
        println!("packet: {}", packet.base_dir.display());
        println!("SUMMARY: {:?}", packet.report.summary());
    }
    let control = operandi_cycles::RenderControl::default();
    let result = render_preview(&meshes, &settings, &control, backend, |report| {
        println!("SUMMARY: {:?}", report.summary());
        for entry in &report.unsupported {
            println!("  UNSUPPORTED: {entry}");
        }
    });
    match result {
        Ok(image) => println!(
            "OK {}x{} samples {} nonzero {}",
            image.width,
            image.height,
            image.samples,
            image.rgba.iter().any(|v| *v > 0.0)
        ),
        Err(e) => println!("ERR: {e}"),
    }
}
