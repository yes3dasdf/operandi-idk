//! A final still through tetopath (Render > Render Viewport, F9).
//!
//! The Render window needs the same lifecycle the Preview has: pause, resume,
//! finish early, cancel, progressive frames and a final linear image. tetopath
//! already owns all of that in [`crate::preview::render_preview_live`]; this
//! module adapts it to the window by publishing each frame through the shared
//! [`RenderControl`] and by reporting tetopath's own progress and denoise
//! words, instead of keeping a second render loop.
//!
//! Region rendering is not a tetopath feature (the packet refuses it), so the
//! Render window's region tool is gone; this module refuses a region setting
//! rather than quietly rendering the whole picture.

use operandi_render::{Image, RenderControl, RenderMesh, Settings};

use crate::packet::Report;
use crate::preview::{film_to_image, render_preview_live};
use crate::{Backend, Film, Status};

/// Renders one finished still, as the Render window's `Renderer` seam.
///
/// Frames are published to `control` as they accumulate, so the window shows
/// the picture filling in. Pause, finish and cancel are read from `control`
/// exactly as the Preview reads them.
pub fn render_still(
    meshes: &[RenderMesh],
    settings: &Settings,
    control: &RenderControl,
    backend: Backend,
) -> Result<Image, String> {
    if settings.region.is_some() {
        return Err("tetopath renders the whole picture: region rendering is not supported".into());
    }
    if settings.width == 0 || settings.height == 0 {
        return Err("the render has no pixels to render".into());
    }
    let mut last_pass = 0u32;
    let mut last_denoise = String::new();
    let mut note = |report: &Report| {
        // The packet's translation report belongs in the render's notes,
        // beside a kit renderer's notes.
        if !report.unsupported.is_empty() {
            control.add_note(report.summary());
        }
    };
    let mut frame = |film: Film| {
        if let Ok(image) = film_to_image(film, settings, backend) {
            control.show_preview(&image.rgba);
        }
    };
    let mut status = |status: &Status| {
        if status.passes > 0 {
            last_pass = status.pass.clamp(0, status.passes) as u32;
        }
        if !status.denoise.is_empty() && status.denoise != last_denoise {
            last_denoise = status.denoise.clone();
            control.set_status(Some(status.denoise.clone()));
        }
    };
    let mut image = render_preview_live(
        meshes,
        settings,
        control,
        backend,
        &mut note,
        &mut frame,
        &mut status,
    )?;
    // tetopath's denoise runs in the display/post stage and reaches the
    // linear film it publishes, so the picture is denoised when asked for.
    image.denoised = settings.denoise;
    // A finished-early render reports the samples it actually reached; a
    // completed one reports the target (the last pass equals it).
    if last_pass > 0 {
        image.samples = image.samples.min(last_pass.max(1));
    }
    Ok(image)
}

#[cfg(all(test, feature = "tetopath"))]
mod native {
    use super::*;
    use operandi_render::View;

    /// A flat grid of `n` x `n` quads (2 * n * n triangles) for the
    /// large-mesh probe.
    fn grid(n: usize) -> RenderMesh {
        let side = (n + 1) as u32;
        let mut positions = Vec::with_capacity(side as usize * side as usize);
        for y in 0..=n {
            for x in 0..=n {
                positions.push([
                    (x as f32 / n as f32 - 0.5) * 2.0,
                    (y as f32 / n as f32 - 0.5) * 2.0,
                    0.0,
                ]);
            }
        }
        let mut triangles = Vec::with_capacity(2 * n * n);
        for y in 0..n as u32 {
            for x in 0..n as u32 {
                let corner = y * side + x;
                triangles.push([corner, corner + 1, corner + side + 1]);
                triangles.push([corner, corner + side + 1, corner + side]);
            }
        }
        RenderMesh {
            positions,
            smooth: vec![0; triangles.len()],
            triangles,
            ..RenderMesh::default()
        }
    }

    fn cube_settings(size: u32) -> Settings {
        let eye = glam::DVec3::new(0.0, 1.2, 3.2);
        let target = glam::DVec3::new(0.0, 0.3, 0.0);
        let mut settings = Settings::studio(
            size,
            size,
            View::perspective(
                eye,
                glam::DVec3::X,
                glam::DVec3::Y,
                (target - eye).normalize(),
                0.35,
            ),
        );
        settings.samples = 2;
        settings.denoise = false;
        settings.time_limit = 60.0;
        settings
    }

    #[test]
    fn cpu_backend_renders_a_still_and_reports_progress() {
        crate::tests::use_installed_resources();
        let control = RenderControl::default();
        let image = render_still(
            &[crate::preview::cube()],
            &cube_settings(32),
            &control,
            Backend::Cpu,
        )
        .expect("the CPU oracle renders the still");
        assert_eq!((image.width, image.height), (32, 32));
        assert_eq!(image.rgba.len(), 32 * 32 * 4);
        assert!(image.rgba.iter().any(|v| *v > 0.0), "the frame is black");
        assert_eq!(image.samples, 2);
        // The window's progress strip and the picture fill in from the
        // control, not from a second render loop.
        assert!(
            control.progress().samples_total > 0,
            "the still reported no progress"
        );
        assert!(
            control.progress().samples_done > 0,
            "the still's progress never advanced"
        );
        assert!(
            control.preview_since(0).is_some(),
            "the still published no frame"
        );
    }

    #[test]
    fn a_region_setting_is_refused_by_name() {
        let control = RenderControl::default();
        let mut settings = cube_settings(8);
        settings.region = Some(operandi_render::Region {
            x: 0,
            y: 0,
            width: 4,
            height: 4,
        });
        let err = render_still(&[crate::preview::cube()], &settings, &control, Backend::Cpu)
            .expect_err("tetopath has no region render");
        assert!(err.contains("region"), "{err}");
    }

    /// Q2: the still's Render Outputs come back on its image, so the app's
    /// output pictures (and their EXR passes) are written from a real render.
    #[test]
    fn a_still_carries_its_render_outputs() {
        crate::tests::use_installed_resources();
        let control = RenderControl::default();
        let mut settings = cube_settings(16);
        settings.passes = vec![operandi_render::Pass::Depth];
        let image = render_still(&[crate::preview::cube()], &settings, &control, Backend::Cpu)
            .expect("the CPU oracle renders the still's outputs");
        let depth = image
            .passes
            .iter()
            .find(|(p, _)| *p == operandi_render::Pass::Depth)
            .map(|(_, v)| v)
            .expect("the Depth output did not come back");
        assert_eq!(depth.len(), 16 * 16 * 4);
        assert!(
            depth.iter().any(|v| *v > 0.0),
            "the cube is in front of the camera, so some depth is positive"
        );
    }

    #[test]
    fn cancel_stops_the_still() {
        let control = RenderControl::default();
        control.cancel();
        let err = render_still(
            &[crate::preview::cube()],
            &cube_settings(8),
            &control,
            Backend::Cpu,
        )
        .expect_err("a cancelled still returns no picture");
        assert!(err.contains("cancel"), "{err}");
    }

    /// Finish is honoured before the target is reached: the still still
    /// returns a picture the window can keep.
    #[test]
    fn finishing_early_keeps_the_picture() {
        crate::tests::use_installed_resources();
        let control = RenderControl::default();
        let mut settings = cube_settings(16);
        settings.samples = 8;
        control.finish();
        let image = render_still(&[crate::preview::cube()], &settings, &control, Backend::Cpu)
            .expect("a finished still keeps what it rendered");
        assert_eq!((image.width, image.height), (16, 16));
        assert_eq!(image.rgba.len(), 16 * 16 * 4);
    }

    /// The product backend, when the machine has a Metal device. Ignored by
    /// default like the Preview's Metal probes.
    #[test]
    #[ignore = "needs a Metal device; run with --ignored --nocapture and OPERANDI_TETOPATH_BACKEND unset"]
    fn metal_backend_renders_a_still() {
        crate::tests::use_installed_resources();
        let control = RenderControl::default();
        let image = render_still(
            &[crate::preview::cube()],
            &cube_settings(16),
            &control,
            Backend::Metal,
        )
        .expect("Metal renders the still");
        assert_eq!((image.width, image.height), (16, 16));
        assert!(image.rgba.iter().any(|v| *v > 0.0), "the frame is black");
    }

    /// Phase 7 of the hard fork: the product backend takes a large mesh
    /// (131k triangles) and returns a lit frame, so final renders don't
    /// depend on a small-scene-only path.
    ///
    /// cargo test --release -p operandi-tetopath --features tetopath -- \
    ///   metal_backend_renders_a_large_mesh --ignored --nocapture
    #[test]
    #[ignore = "needs a Metal device; run with --ignored --nocapture and OPERANDI_TETOPATH_BACKEND unset"]
    fn metal_backend_renders_a_large_mesh() {
        crate::tests::use_installed_resources();
        let mesh = grid(256);
        let triangles = mesh.triangles.len();
        assert!(
            triangles >= 100_000,
            "the probe mesh is not large: {triangles}"
        );
        let control = RenderControl::default();
        let started = std::time::Instant::now();
        let image = render_still(&[mesh], &cube_settings(64), &control, Backend::Metal)
            .expect("Metal renders the large mesh");
        eprintln!(
            "large mesh: {triangles} triangles, 64x64, 2 samples, {} ms",
            started.elapsed().as_millis()
        );
        assert!(image.rgba.iter().any(|v| *v > 0.0), "the frame is black");
    }
}
