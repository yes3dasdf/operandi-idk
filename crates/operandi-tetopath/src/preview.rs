//! Live preview through tetopath (M1/M2).
//!
//! The Preview's render thread calls [`render_preview`] (one finished frame)
//! or [`render_preview_live`] (progressive frames) with the same neutral
//! `RenderMesh` and `Settings` packet Cycles gets, so the two engines see one
//! scene description. M1 publishes per-publish linear film snapshots (plan of
//! record §5.4): tetopath's display/post stack stays off and the Preview owns
//! exposure and display. Frames are copied in the Rust adapter; no tetopath
//! callback touches egui.

use std::path::PathBuf;
use std::time::{Duration, Instant};

use operandi_cycles::{Image, RenderControl, RenderMesh, Settings};

use crate::packet::{Report, build_packet};
use crate::{Backend, Config, Film, LiveSession, Message, State, Status};

/// How often tetopath publishes a linear film to the preview. 12 ms is the
/// cadence tetopath's own preview uses. The first and last frames always
/// publish; [`MIN_FRAME_GAP`] paces what actually reaches the UI.
const PUBLISH_INTERVAL_MS: i32 = 12;
/// How long to wait for a status before checking for a new film.
const POLL: Duration = Duration::from_millis(20);
/// The shortest gap between two frames handed to the UI.
const MIN_FRAME_GAP: Duration = Duration::from_millis(40);

/// tetopath accepts an internal film scale of 1, 2 or 4 (the output stays
/// the picture size); anything else renders at 1.
fn film_scale(scale: u32) -> i32 {
    match scale {
        2 | 4 => scale as i32,
        _ => 1,
    }
}

/// Renders one finished frame and returns it as linear RGBA, top row first.
///
/// `note` is called once with the translation report (unsupported materials,
/// lights or world features) before rendering starts, so the caller can show
/// why the picture is not the Cycles picture. Cancelling `control` returns an
/// error, like Cycles' `render_live`.
pub fn render_preview<F>(
    meshes: &[RenderMesh],
    settings: &Settings,
    control: &RenderControl,
    backend: Backend,
    mut note: F,
) -> Result<Image, String>
where
    F: FnMut(&Report),
{
    if settings.width == 0 || settings.height == 0 {
        return Err("tetopath: the preview has no pixels to render".into());
    }
    let dir = temp_dir();
    let packet = build_packet(meshes, settings, &dir)?;
    note(&packet.report);
    let result = render_packet(&packet, settings, control, backend);
    // The OBJ payloads are only needed while the supervisor plans the scene.
    let _ = std::fs::remove_dir_all(&packet.base_dir);
    result
}

fn render_packet(
    packet: &crate::packet::ScenePacket,
    settings: &Settings,
    control: &RenderControl,
    backend: Backend,
) -> Result<Image, String> {
    let session = LiveSession::new()?;
    session.set_scene_json(&packet.json, Some(&packet.base_dir))?;
    let config = Config {
        width: settings.width as i32,
        height: settings.height as i32,
        spp: settings.samples.max(1) as i32,
        film_scale: film_scale(settings.film_scale),
        backend,
        label: "preview".into(),
        ..Config::default()
    };
    let generation = session.start(&config)?;

    let started = Instant::now();
    let mut paused = false;
    let mut finished = false;
    let film = loop {
        if control.cancelled() {
            let _ = session.cancel();
            return Err("tetopath: preview cancelled".into());
        }
        if control.pause_requested() != paused {
            paused = !paused;
            if paused {
                session.pause()?;
            } else {
                session.resume()?;
            }
        }
        if control.finish_requested() && !finished {
            session.finish()?;
            finished = true;
        }
        if settings.time_limit > 0.0 && started.elapsed().as_secs_f32() >= settings.time_limit {
            session.finish()?;
            finished = true;
        }
        match session.wait_message(Duration::from_millis(50)) {
            Some(Message::Status(status)) => match status.state {
                State::Done => break None,
                State::Failed => {
                    let reason = if status.error.is_empty() {
                        session.last_error()
                    } else {
                        status.error
                    };
                    return Err(format!("tetopath: render failed: {reason}"));
                }
                State::Idle if started.elapsed() > Duration::from_secs(2) => {
                    return Err("tetopath: the renderer stopped without a frame".into());
                }
                _ => {}
            },
            Some(Message::Linear(film)) => break Some(film),
            None => {}
        }
    };
    let film = match film {
        Some(film) => film,
        None => session.snapshot_film(generation, 5_000)?,
    };
    film_to_image(film, settings, backend)
}

/// Renders progressively: `frame` receives each newly published linear film
/// while the generation runs, then [`render_preview_live`] returns the final
/// image. The Preview shows the frames as samples accumulate; a pause holds
/// the last frame, finish stops at the next batch, and cancel returns an
/// error, all as in the Cycles path.
///
/// `note` reports what [`build_packet`] could not translate. Frames come from
/// on-demand linear snapshots, so no AOV or post byte ever enters the linear
/// image path (§5.4). `status` reports each changed engine status, including
/// `Status::denoise` (the filter that actually ran, fallbacks named); the
/// Preview shows it in its status bar.
// Three live streams (notes, frames, status) plus the render inputs; a struct
// of callbacks would add a boilerplate type at every call site for no gain.
#[allow(clippy::too_many_arguments)]
pub fn render_preview_live<F, G, H>(
    meshes: &[RenderMesh],
    settings: &Settings,
    control: &RenderControl,
    backend: Backend,
    mut note: F,
    mut frame: G,
    mut status: H,
) -> Result<Image, String>
where
    F: FnMut(&Report),
    G: FnMut(Film),
    H: FnMut(&Status),
{
    if settings.width == 0 || settings.height == 0 {
        return Err("tetopath: the preview has no pixels to render".into());
    }
    let dir = temp_dir();
    let result = render_live(
        meshes,
        settings,
        control,
        backend,
        &mut note,
        &mut frame,
        &mut status,
        &dir,
    );
    let _ = std::fs::remove_dir_all(&dir);
    result
}

// Mirrors `render_preview_live`'s streams plus the packet's temp directory.
#[allow(clippy::too_many_arguments)]
fn render_live<F, G, H>(
    meshes: &[RenderMesh],
    settings: &Settings,
    control: &RenderControl,
    backend: Backend,
    note: &mut F,
    frame: &mut G,
    on_status: &mut H,
    dir: &std::path::Path,
) -> Result<Image, String>
where
    F: FnMut(&Report),
    G: FnMut(Film),
    H: FnMut(&Status),
{
    let packet = build_packet(meshes, settings, dir)?;
    note(&packet.report);

    // The live state machine gives this job one generation and a stable plan
    // key. Its generation guard also drops statuses from a superseded render
    // if a future caller keeps the session across packets (§5.3).
    let mut live = crate::live::Preview::open()?;
    let config = Config {
        width: settings.width as i32,
        height: settings.height as i32,
        spp: settings.samples.max(1) as i32,
        film_scale: film_scale(settings.film_scale),
        backend,
        publish_interval_ms: PUBLISH_INTERVAL_MS,
        label: "preview".into(),
        ..Config::default()
    };
    let live_packet = crate::live::Packet {
        scene: packet.json.clone(),
        base_dir: packet.base_dir.clone(),
        camera_id: packet.camera_id,
        config,
    };
    let outcome = live
        .apply(&live_packet)?
        .ok_or("tetopath: the preview did not start")?;
    let generation = outcome.generation;

    let started = Instant::now();
    let mut paused = false;
    let mut finished = false;
    let mut key = None;
    // The last denoise line handed to the caller, so a status that repeats it
    // (every publish does) is not sent again.
    let mut last_denoise: Option<String> = None;
    // The first film is published immediately; later ones respect the gap.
    let mut last_frame = Instant::now() - MIN_FRAME_GAP;
    let mut final_film = None;
    loop {
        if control.cancelled() {
            let _ = live.cancel();
            return Err("tetopath: preview cancelled".into());
        }
        if control.pause_requested() != paused {
            paused = !paused;
            if paused {
                live.pause()?;
            } else {
                live.resume()?;
            }
        }
        if control.finish_requested() && !finished {
            live.finish()?;
            finished = true;
        }
        if settings.time_limit > 0.0
            && started.elapsed().as_secs_f32() >= settings.time_limit
            && !finished
        {
            live.finish()?;
            finished = true;
        }

        // One message per tick; a stale generation's status is ignored. The
        // snapshot below supplies the pacing wait.
        if let Some(message) = live.session().try_message() {
            match message {
                Message::Status(status) if status.generation == generation => {
                    if last_denoise.as_deref() != Some(status.denoise.as_str()) {
                        last_denoise = Some(status.denoise.clone());
                        on_status(&status);
                    }
                    match status.state {
                        State::Done => break,
                        State::Failed => {
                            let reason = if status.error.is_empty() {
                                live.session().last_error()
                            } else {
                                status.error
                            };
                            return Err(format!("tetopath: render failed: {reason}"));
                        }
                        State::Idle if started.elapsed() > Duration::from_secs(2) => {
                            return Err("tetopath: the renderer stopped without a frame".into());
                        }
                        _ => {}
                    }
                }
                Message::Status(_) => {} // superseded generation
                Message::Linear(film) => {
                    final_film = Some(film);
                    break;
                }
            }
        }

        // A snapshot taken while rendering is served at the next publish
        // boundary, so a real timeout (not 0) is needed to catch one. While
        // paused it returns the held film, which the key check recognises as
        // unchanged.
        if !paused
            && last_frame.elapsed() >= MIN_FRAME_GAP
            && let Ok(film) = live
                .session()
                .snapshot_film(generation, POLL.as_millis() as i32)
        {
            let next = film_key(&film);
            if key != Some(next) {
                key = Some(next);
                last_frame = Instant::now();
                frame(film);
            }
        }
    }
    let film = match final_film {
        Some(film) => film,
        None => live.session().snapshot_film(generation, 5_000)?,
    };
    film_to_image(film, settings, backend)
}

/// Converts a linear film into the Preview's linear RGBA image (top row
/// first). Public so the app can show the progressive frames too.
pub fn film_to_image(film: Film, settings: &Settings, backend: Backend) -> Result<Image, String> {
    let (width, height) = (film.width.max(0) as u32, film.height.max(0) as u32);
    if width == 0 || height == 0 {
        return Err("tetopath: the renderer returned an empty film".into());
    }
    let count = (width as usize) * (height as usize);
    if film.rgb.len() < count * 3 {
        return Err(format!(
            "tetopath: the film has {} floats, expected {}",
            film.rgb.len(),
            count * 3
        ));
    }
    let (pixels, _) = film.rgb.as_chunks::<3>();
    let mut rgba = Vec::with_capacity(count * 4);
    for pixel in pixels.iter().take(count) {
        rgba.extend_from_slice(&[pixel[0], pixel[1], pixel[2], 1.0]);
    }
    Ok(Image {
        width,
        height,
        rgba,
        device: match backend {
            Backend::Metal => "tetopath (Metal)".into(),
            Backend::Cpu => "tetopath (CPU)".into(),
        },
        used_gpu: backend == Backend::Metal,
        // tetopath's post stack is off in this milestone.
        denoised: false,
        samples: settings.samples.max(1),
        light_groups: Vec::new(),
        passes: Vec::new(),
        values: Vec::new(),
        cryptomatte_manifests: Vec::new(),
    })
}

/// A cheap identity for a film, used to avoid showing the same accumulated
/// picture twice. A strided sample keeps the per-poll cost bounded at large
/// preview sizes; the length and extent catch a film change with the same
/// sample values.
fn film_key(film: &Film) -> u64 {
    fn mix(hash: u64, value: u64) -> u64 {
        (hash ^ value).wrapping_mul(0x100_0000_01b3)
    }
    let mut hash = mix(0xcbf2_9ce4_8422_2325, film.rgb.len() as u64);
    hash = mix(hash, film.width as u64);
    hash = mix(hash, film.height as u64);
    let step = (film.rgb.len() / 1024).max(1);
    for value in film.rgb.iter().step_by(step) {
        hash = mix(hash, value.to_bits() as u64);
    }
    hash
}

fn temp_dir() -> PathBuf {
    use std::sync::atomic::{AtomicU64, Ordering};
    static COUNTER: AtomicU64 = AtomicU64::new(0);
    std::env::temp_dir().join(format!(
        "operandi-tetopath-preview-{}-{}",
        std::process::id(),
        COUNTER.fetch_add(1, Ordering::Relaxed)
    ))
}

/// A unit cube for the native tests (the CPU oracle and Metal paths).
#[cfg(all(test, feature = "tetopath"))]
pub(crate) fn cube() -> RenderMesh {
    let positions = vec![
        [-0.5, -0.5, -0.5],
        [0.5, -0.5, -0.5],
        [0.5, 0.5, -0.5],
        [-0.5, 0.5, -0.5],
        [-0.5, -0.5, 0.5],
        [0.5, -0.5, 0.5],
        [0.5, 0.5, 0.5],
        [-0.5, 0.5, 0.5],
    ];
    let triangles = vec![
        [0, 2, 1],
        [0, 3, 2],
        [4, 5, 6],
        [4, 6, 7],
        [0, 1, 5],
        [0, 5, 4],
        [1, 2, 6],
        [1, 6, 5],
        [2, 3, 7],
        [2, 7, 6],
        [3, 0, 4],
        [3, 4, 7],
    ];
    RenderMesh {
        positions,
        triangles,
        smooth: vec![0; 12],
        ..RenderMesh::default()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn settings() -> Settings {
        Settings::studio(
            2,
            1,
            operandi_cycles::View::perspective(
                glam::DVec3::ZERO,
                glam::DVec3::X,
                glam::DVec3::Y,
                glam::DVec3::NEG_Z,
                0.3,
            ),
        )
    }

    #[test]
    fn film_becomes_linear_rgba() {
        let mut settings = settings();
        settings.samples = 4;
        let film = Film {
            rgb: vec![1.0, 0.5, 0.25, 0.0, 0.0, 0.0],
            width: 2,
            height: 1,
        };
        let image = film_to_image(film, &settings, Backend::Cpu).expect("image");
        assert_eq!(image.width, 2);
        assert_eq!(image.height, 1);
        assert_eq!(image.rgba, vec![1.0, 0.5, 0.25, 1.0, 0.0, 0.0, 0.0, 1.0]);
        assert!(!image.used_gpu);
        assert_eq!(image.samples, 4);
    }

    #[test]
    fn short_film_is_an_error() {
        let film = Film {
            rgb: vec![0.0; 3],
            width: 2,
            height: 2,
        };
        assert!(film_to_image(film, &settings(), Backend::Cpu).is_err());
    }

    #[test]
    fn film_key_changes_only_with_the_picture() {
        let film = Film {
            rgb: vec![0.1; 3 * 1024],
            width: 32,
            height: 32,
        };
        let same = film.clone();
        let mut changed = film.clone();
        changed.rgb[512 * 3] = 0.9;
        let mut resized = film.clone();
        resized.width = 64;
        assert_eq!(film_key(&film), film_key(&same));
        assert_ne!(film_key(&film), film_key(&changed));
        assert_ne!(film_key(&film), film_key(&resized));
    }
}

/// The single-frame path against the real library: a cube through a
/// `Settings` packet must come back as a lit, correctly sized RGBA image.
#[cfg(all(test, feature = "tetopath"))]
mod native {
    use super::*;
    use operandi_cycles::View;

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
        // The studio default turns denoising on, and tetopath reports that it
        // cannot denoise; these tests check the frame, not that note.
        settings.denoise = false;
        // Keep a stuck render from hanging the test suite.
        settings.time_limit = 60.0;
        settings
    }

    #[test]
    fn cpu_backend_renders_one_frame() {
        crate::tests::use_installed_resources();
        let control = RenderControl::default();
        let mut summary = None;
        let image = render_preview(
            &[cube()],
            &cube_settings(48),
            &control,
            Backend::Cpu,
            |report| {
                summary = Some(report.summary());
            },
        )
        .expect("the CPU oracle renders the packet");

        assert_eq!((image.width, image.height), (48, 48));
        assert_eq!(image.rgba.len(), 48 * 48 * 4);
        assert!(image.rgba.iter().any(|v| *v > 0.0), "the frame is black");
        assert_eq!(image.samples, 2);
        // A plain constant material is fully representable.
        assert_eq!(summary.as_deref(), Some(""));
    }

    /// W1: a 2× internal film scale still returns the picture's own size;
    /// tetopath accumulates at 2× and box-resolves back down.
    #[test]
    fn cpu_backend_film_scale_keeps_the_output_size() {
        crate::tests::use_installed_resources();
        let mut settings = cube_settings(24);
        settings.film_scale = 2;
        let control = RenderControl::default();
        let image = render_preview(&[cube()], &settings, &control, Backend::Cpu, |_| {})
            .expect("the CPU oracle renders the scaled film");
        assert_eq!((image.width, image.height), (24, 24));
        assert!(image.rgba.iter().any(|v| *v > 0.0), "the frame is black");
    }

    /// A mesh with per-corner UVs and normals loads through tetopath's OBJ
    /// reader: the face field is `v/vt/vn`, not the invalid `v/vt//vn`.
    #[test]
    fn uv_and_normal_faces_load() {
        crate::tests::use_installed_resources();
        let mut mesh = cube();
        mesh.uvs = (0..36).map(|i| [(i % 4) as f32 * 0.25, 0.5]).collect();
        mesh.normals = vec![[0.0, 1.0, 0.0]; 36];
        let control = RenderControl::default();
        let image = render_preview(&[mesh], &cube_settings(16), &control, Backend::Cpu, |_| {})
            .expect("the CPU oracle loads UV and normal faces");
        assert!(image.rgba.iter().any(|v| *v > 0.0), "the frame is black");
    }

    /// The live path on the CPU oracle: it is a one-shot backend (tetopath's
    /// `render_core` publishes only its final film), so one frame is all it
    /// can contribute. The pipeline and the final image must still agree.
    #[test]
    fn cpu_backend_delivers_a_frame_and_a_final_image() {
        crate::tests::use_installed_resources();
        let mut settings = cube_settings(32);
        settings.samples = 16;
        let control = RenderControl::default();
        let mut frames = 0usize;
        let mut extents = Vec::new();
        let image = render_preview_live(
            &[cube()],
            &settings,
            &control,
            Backend::Cpu,
            |_| {},
            |film| {
                frames += 1;
                extents.push((film.width, film.height));
            },
            |_| {},
        )
        .expect("the CPU oracle renders through the live path");

        assert_eq!(frames, 1, "the CPU oracle publishes only its final film");
        assert!(extents.iter().all(|&e| e == (32, 32)));
        assert_eq!((image.width, image.height), (32, 32));
        assert_eq!(image.samples, 16);
        assert!(image.rgba.iter().any(|v| *v > 0.0), "the frame is black");
    }

    /// Q3: the denoise status reaches the host through `Status::denoise`, and
    /// a method the build cannot run names its fallback instead of hiding it.
    #[test]
    fn denoise_status_reaches_the_live_callback() {
        crate::tests::use_installed_resources();
        let mut settings = cube_settings(16);
        settings.samples = 4;
        settings.denoise = true;
        settings.denoise_method = "auto".into();
        let control = RenderControl::default();
        let mut seen: Vec<String> = Vec::new();
        render_preview_live(
            &[cube()],
            &settings,
            &control,
            Backend::Cpu,
            |_| {},
            |_| {},
            |status| seen.push(status.denoise.clone()),
        )
        .expect("the CPU oracle renders with denoise on");

        let last = seen.last().expect("a status arrived");
        assert!(
            last.contains("bilateral") || last.contains("oidn") || last.contains("atrous"),
            "the status names the filter that ran, got {seen:?}"
        );
    }

    /// Q3b: the engine's own denoise reaches the linear film the Preview reads,
    /// not only the display bytes. With the same scene and samples, auto must
    /// change the pixels while the raw oracle stays deterministic.
    #[test]
    fn auto_denoise_changes_the_preview_film() {
        crate::tests::use_installed_resources();
        let control = RenderControl::default();
        let mut settings = cube_settings(32);
        settings.samples = 4;
        settings.denoise = false;
        let raw = render_preview(&[cube()], &settings, &control, Backend::Cpu, |_| {})
            .expect("the raw frame renders");
        let again = render_preview(&[cube()], &settings, &control, Backend::Cpu, |_| {})
            .expect("the raw frame renders again");
        assert_eq!(raw.rgba, again.rgba, "the CPU oracle is deterministic");

        settings.denoise = true;
        settings.denoise_method = "auto".into();
        let denoised = render_preview(&[cube()], &settings, &control, Backend::Cpu, |_| {})
            .expect("the denoised frame renders");
        let mean = raw
            .rgba
            .iter()
            .zip(&denoised.rgba)
            .map(|(a, b)| (a - b).abs())
            .sum::<f32>()
            / raw.rgba.len() as f32;
        assert!(
            mean > 1e-5,
            "auto denoise must change the film the Preview shows, mean |diff| = {mean}"
        );
    }

    /// Q3 comparison probe: RMSE against a high-sample reference plus wall
    /// time for every denoise arm and sample count. It prints a CSV table; the
    /// numbers go in the docs/additions todo, not in an assertion, so a
    /// driver or a macOS version change is reported rather than failing the
    /// suite.
    ///
    /// OIDN is not in the vendored build, so "auto" is the bilateral floor
    /// here; a build with `third_party/oidn` fills in the OIDN row.
    ///
    /// cargo test --release -p operandi-tetopath --features tetopath -- \
    ///   denoise_sweep --ignored --nocapture
    #[test]
    #[ignore = "renders a Metal sweep; run with --ignored --nocapture"]
    fn denoise_sweep() {
        crate::tests::use_installed_resources();
        let size = 128;
        let control = RenderControl::default();
        let mut reference_settings = cube_settings(size);
        reference_settings.samples = 256;
        reference_settings.denoise = false;
        reference_settings.time_limit = 120.0;
        let reference = render_preview(
            &[cube()],
            &reference_settings,
            &control,
            Backend::Metal,
            |_| {},
        )
        .expect("the reference renders");
        let reference: Vec<f32> = reference
            .rgba
            .chunks(4)
            .flat_map(|p| [p[0], p[1], p[2]])
            .collect();

        println!("spp,arm,status,ms,rmse");
        for spp in [1u32, 4, 16] {
            for (arm, method, denoise) in [
                ("off", "", false),
                ("auto", "auto", true),
                ("metalfx", "metalfx", true),
            ] {
                let mut settings = cube_settings(size);
                settings.samples = spp;
                settings.denoise = denoise;
                settings.denoise_method = method.into();
                settings.time_limit = 120.0;
                let mut last = String::new();
                let started = Instant::now();
                let image = render_preview_live(
                    &[cube()],
                    &settings,
                    &control,
                    Backend::Metal,
                    |_| {},
                    |_| {},
                    |status| {
                        if !status.denoise.is_empty() {
                            last = status.denoise.clone();
                        }
                    },
                )
                .expect("the sweep arm renders");
                let ms = started.elapsed().as_secs_f64() * 1000.0;
                let mut squared = 0.0f64;
                for (i, pixel) in image.rgba.chunks(4).enumerate() {
                    for c in 0..3 {
                        let d = f64::from(pixel[c]) - f64::from(reference[i * 3 + c]);
                        squared += d * d;
                    }
                }
                let count = image.rgba.len() / 4 * 3;
                let rmse = (squared / count as f64).sqrt();
                println!("{spp},{arm},{last},{ms:.1},{rmse:.6}");
            }
        }
    }

    /// A camera-facing quad at z = 0, two units across, with UVs from (0, 0)
    /// bottom-left to (1, 1) as on the file.
    fn quad_mesh() -> RenderMesh {
        let mut quad = RenderMesh {
            positions: vec![
                [-1.0, -1.0, 0.0],
                [1.0, -1.0, 0.0],
                [1.0, 1.0, 0.0],
                [-1.0, 1.0, 0.0],
            ],
            triangles: vec![[0, 1, 2], [0, 2, 3]],
            smooth: vec![1, 1],
            ..RenderMesh::default()
        };
        quad.uvs = vec![
            [0.0, 0.0],
            [1.0, 0.0],
            [1.0, 1.0],
            [0.0, 0.0],
            [1.0, 1.0],
            [0.0, 1.0],
        ];
        quad
    }

    /// A 48×48 orthographic-ish camera looking down −Z at the quad, with
    /// denoising off (reported by the packet tests, not these).
    fn quad_settings() -> Settings {
        let eye = glam::DVec3::new(0.0, 0.0, 3.0);
        let mut settings = Settings::studio(
            48,
            48,
            View::perspective(eye, glam::DVec3::X, glam::DVec3::Y, glam::DVec3::NEG_Z, 0.5),
        );
        settings.samples = 8;
        settings.denoise = false;
        settings.time_limit = 60.0;
        settings
    }

    /// A textured quad proves the whole M2 image path: the packet's
    /// `TexImage` item and link are accepted by the real planner, and the
    /// picture shows the file's four quadrants in the right places, so the
    /// V flip between Cycles' V-up UVs and tetopath's top-left image origin
    /// is right too.
    #[test]
    fn cpu_backend_renders_an_image_texture() {
        use operandi_core::shader_eval::Input;
        use operandi_cycles::{RenderShader, ShaderOp};

        crate::tests::use_installed_resources();
        let dir = std::env::temp_dir().join(format!(
            "operandi-tetopath-texture-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        std::fs::create_dir_all(&dir).unwrap();
        // 64x64 PPM so each screen corner samples well inside one quadrant:
        // red, green on the top row; blue, yellow on the bottom.
        let ppm = String::from("P6\n64 64\n255\n");
        let mut bytes = Vec::with_capacity(64 * 64 * 3);
        for y in 0..64 {
            for x in 0..64 {
                let top = y < 32;
                let left = x < 32;
                bytes.extend_from_slice(match (top, left) {
                    (true, true) => &[255, 0, 0],
                    (true, false) => &[0, 255, 0],
                    (false, true) => &[0, 0, 255],
                    (false, false) => &[255, 255, 0],
                });
            }
        }
        let path = dir.join("quadrants.ppm");
        std::fs::write(&path, [ppm.as_bytes(), &bytes].concat()).unwrap();

        let mut quad = quad_mesh();
        let mut shader = RenderShader::compile(
            &operandi_core::shader_tree::ShaderTree::default()
                .evaluate(&operandi_core::shader_eval::Context {
                    item: 1,
                    ancestors: &[],
                    material: "Default",
                    part: None,
                    sets: &[],
                    locators: &[],
                })
                .principled(),
            &operandi_core::scene::Scene::default(),
        );
        shader.ops.clear();
        shader.inputs.fill(-1);
        shader.images = vec![path.to_string_lossy().into_owned()];
        shader.image_filters = vec![1];
        shader.image_raw = vec![0];
        shader.image_vectors = vec![-1];
        shader.image_extensions = vec![0];
        shader.ops.push(ShaderOp {
            op: ShaderOp::IMAGE_COLOR,
            mode: 0,
            a: -1,
            b: -1,
            fac: -1,
            value: [0.0; 3],
            image: 0,
            xform: [0.0; 12],
        });
        shader.inputs[Input::BaseColor as usize] = 0;
        quad.shader = Some(shader);

        let settings = quad_settings();
        let control = RenderControl::default();
        let mut summary = None;
        let image = render_preview(&[quad], &settings, &control, Backend::Cpu, |report| {
            summary = Some(report.summary())
        })
        .expect("the CPU oracle renders the textured quad");
        assert_eq!(summary.as_deref(), Some(""), "the packet is representable");

        let pixel = |x: u32, y: u32| {
            let i = ((y * image.width + x) * 4) as usize;
            [image.rgba[i], image.rgba[i + 1], image.rgba[i + 2]]
        };
        // The quad sits in the middle of the frame; sample inside each of
        // its quadrants. Screen y = 0 is the top of the frame, which is
        // V = 1: the file's top row.
        let top_left = pixel(19, 19);
        let top_right = pixel(29, 19);
        let bottom_left = pixel(19, 29);
        let bottom_right = pixel(29, 29);
        assert!(
            top_left[0] > top_left[1] && top_left[0] > top_left[2],
            "top-left should be red, got {top_left:?}"
        );
        assert!(
            top_right[1] > top_right[0] && top_right[1] > top_right[2],
            "top-right should be green, got {top_right:?}"
        );
        assert!(
            bottom_left[2] > bottom_left[0] && bottom_left[2] > bottom_left[1],
            "bottom-left should be blue, got {bottom_left:?}"
        );
        assert!(
            bottom_right[0] > bottom_right[2] && bottom_right[1] > bottom_right[2],
            "bottom-right should be yellow, got {bottom_right:?}"
        );
        let _ = std::fs::remove_dir_all(&dir);
    }

    /// The default tree's shader with its op list cleared, so a test can
    /// add exactly the relief chain it wants.
    fn default_shader() -> operandi_cycles::RenderShader {
        let mut shader = operandi_cycles::RenderShader::compile(
            &operandi_core::shader_tree::ShaderTree::default()
                .evaluate(&operandi_core::shader_eval::Context {
                    item: 1,
                    ancestors: &[],
                    material: "Default",
                    part: None,
                    sets: &[],
                    locators: &[],
                })
                .principled(),
            &operandi_core::scene::Scene::default(),
        );
        shader.ops.clear();
        shader.inputs.fill(-1);
        shader
    }

    /// A quad whose relief is one raw image: a bump height (a linear ramp)
    /// or a tangent-space normal map. The bump amplitude becomes the packet's
    /// `bumpHeight`, exactly as `bump_texture` does.
    fn relief_quad(path: &std::path::Path, bump_amplitude: Option<f32>) -> RenderMesh {
        use operandi_cycles::ShaderOp;

        let mut quad = quad_mesh();
        let mut shader = default_shader();
        shader.images = vec![path.to_string_lossy().into_owned()];
        shader.image_filters = vec![1];
        shader.image_raw = vec![1];
        shader.image_vectors = vec![-1];
        shader.image_extensions = vec![0];
        shader.ops.push(ShaderOp {
            op: ShaderOp::IMAGE_COLOR,
            mode: 0,
            a: -1,
            b: -1,
            fac: -1,
            value: [0.0; 3],
            image: 0,
            xform: [0.0; 12],
        });
        match bump_amplitude {
            Some(amplitude) => {
                // height × amplitude: LUMA(image) → MIX(Multiply, 1, …).
                shader.ops.push(ShaderOp {
                    op: ShaderOp::LUMA,
                    mode: 0,
                    a: 0,
                    b: -1,
                    fac: -1,
                    value: [0.0; 3],
                    image: -1,
                    xform: [0.0; 12],
                });
                shader.ops.push(const_op([1.0; 3]));
                shader.ops.push(const_op([amplitude; 3]));
                shader.ops.push(ShaderOp {
                    op: ShaderOp::MIX,
                    mode: operandi_core::shader_eval::Mix::Multiply.cycles_code(),
                    a: 1,
                    b: 3,
                    fac: 2,
                    value: [0.0; 3],
                    image: -1,
                    xform: [0.0; 12],
                });
                shader.bump = 4;
            }
            None => shader.normal_map = 0,
        }
        quad.shader = Some(shader);
        quad
    }

    /// Writes a 64-pixel horizontal grey ramp (black to white).
    fn write_height_ramp(dir: &std::path::Path) -> std::path::PathBuf {
        let (width, height) = (64, 1);
        let mut ppm = format!("P6\n{width} {height}\n255\n").into_bytes();
        for x in 0..width {
            let value = (x * 255 / (width - 1)) as u8;
            ppm.extend_from_slice(&[value, value, value]);
        }
        let path = dir.join("height.ppm");
        std::fs::write(&path, ppm).unwrap();
        path
    }

    /// Writes a 1-pixel PPM of one colour (a constant normal map).
    fn write_colour_image(dir: &std::path::Path, rgb: [u8; 3]) -> std::path::PathBuf {
        let path = dir.join("normal.ppm");
        std::fs::write(&path, [b"P6\n1 1\n255\n".as_slice(), &rgb].concat()).unwrap();
        path
    }

    /// The centre pixel of a small render.
    fn centre(image: &operandi_cycles::Image) -> [f32; 3] {
        let i = (((image.height / 2) * image.width + image.width / 2) * 4) as usize;
        [image.rgba[i], image.rgba[i + 1], image.rgba[i + 2]]
    }

    fn render_quad(quad: RenderMesh) -> operandi_cycles::Image {
        let control = RenderControl::default();
        render_preview(&[quad], &quad_settings(), &control, Backend::Cpu, |_| {})
            .expect("the CPU oracle renders the relief quad")
    }

    /// A bump height map tilts the shading normal, so the same quad is lit
    /// differently from a flat one: the packet's `bump`/`bumpHeight` pair is
    /// accepted by the real planner and changes the picture.
    #[test]
    fn cpu_backend_renders_a_bump_map() {
        crate::tests::use_installed_resources();
        let dir = scratch_dir("bump-map");
        let path = write_height_ramp(&dir);

        let mut plain = quad_mesh();
        plain.shader = Some(default_shader());
        let flat = centre(&render_quad(plain));
        let bumped = centre(&render_quad(relief_quad(&path, Some(0.5))));
        let brightness = |c: [f32; 3]| c[0] + c[1] + c[2];
        assert!(
            (brightness(bumped) - brightness(flat)).abs() > 0.02 * brightness(flat),
            "flat {flat:?}, bumped {bumped:?}"
        );
        let _ = std::fs::remove_dir_all(&dir);
    }

    /// A tilted tangent-space normal map changes the shading too, so the
    /// `normal`/`normalScale` pair reaches tetopath's shading normal.
    #[test]
    fn cpu_backend_renders_a_normal_map() {
        crate::tests::use_installed_resources();
        let dir = scratch_dir("normal-map");
        // A 45° tilt toward +X: 2·(1, 0.5, 1) − 1 = (1, 0, 1).
        let path = write_colour_image(&dir, [255, 128, 255]);

        let mut plain = quad_mesh();
        plain.shader = Some(default_shader());
        let flat = centre(&render_quad(plain));
        let mapped = centre(&render_quad(relief_quad(&path, None)));
        let brightness = |c: [f32; 3]| c[0] + c[1] + c[2];
        assert!(
            (brightness(mapped) - brightness(flat)).abs() > 0.02 * brightness(flat),
            "flat {flat:?}, normal-mapped {mapped:?}"
        );
        let _ = std::fs::remove_dir_all(&dir);
    }

    /// A white Lambert plane under one point light of known radiant intensity
    /// reads the analytic radiance. This pins the light-unit calibration, not
    /// just "something lit": Cycles' strength is total power, while
    /// tetopath's intensity is radiant intensity.
    #[test]
    fn cpu_backend_renders_a_calibrated_point_light() {
        use operandi_cycles::{LightShape, SceneLight};

        crate::tests::use_installed_resources();
        let mut settings = quad_settings();
        settings.samples = 4;
        settings.base_color = [0.5; 3];
        settings.roughness = 1.0;
        settings.world.clear();
        settings.sun_strength = 0.0;
        // π W/sr one metre above the quad: E = π, L = albedo · E / π = 0.5.
        let radiant_intensity = std::f64::consts::PI;
        settings.lights = Some(vec![SceneLight {
            shape: LightShape::Point { radius: 0.0 },
            position: glam::DVec3::new(0.0, 0.0, 1.0),
            right: glam::DVec3::X,
            up: glam::DVec3::Y,
            direction: glam::DVec3::NEG_Z,
            // Cycles' strength is total power: P = 4πI.
            strength: [(4.0 * std::f64::consts::PI * radiant_intensity) as f32; 3],
            cast_shadow: true,
            visible_to_camera: false,
            affects_diffuse: true,
            affects_specular: false,
            visible_to_reflection: true,
            visible_to_refraction: true,
            ies: None,
            lightgroup: None,
            layers: Vec::new(),
            gobo_tan_half: 0.0,
            light_membership: None,
            shadow_membership: None,
            caustics_only: false,
        }]);
        let control = RenderControl::default();
        let image = render_preview(&[quad_mesh()], &settings, &control, Backend::Cpu, |_| {})
            .expect("the CPU oracle renders the lit quad");
        // Pixel (23, 24) is just off the quad's diagonal and the light's
        // axis; its point is about 1.001 m from the light, so the analytic
        // radiance is albedo · I / (π r²) ≈ 0.499.
        let i = ((24 * image.width + 23) * 4) as usize;
        let got = image.rgba[i];
        assert!((got - 0.5).abs() < 0.02, "centre {got}");
    }

    /// Writes a PPM equirectangular image with a red left half and a blue
    /// right half, so the rendered longitude shows up as a colour.
    fn write_longitude_image(dir: &std::path::Path) -> std::path::PathBuf {
        let (width, height) = (64, 32);
        let mut ppm = format!("P6\n{width} {height}\n255\n").into_bytes();
        for _ in 0..height {
            for x in 0..width {
                if x < width / 2 {
                    ppm.extend_from_slice(&[255, 0, 0]);
                } else {
                    ppm.extend_from_slice(&[0, 0, 255]);
                }
            }
        }
        let path = dir.join("longitude.ppm");
        std::fs::write(&path, ppm).unwrap();
        path
    }

    fn scratch_dir(name: &str) -> std::path::PathBuf {
        let dir = std::env::temp_dir().join(format!(
            "operandi-tetopath-{name}-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        std::fs::create_dir_all(&dir).unwrap();
        dir
    }

    /// The packet's HDRI path (image, yaw, intensity) goes through the real
    /// planner: the picture reads the red half looking along +X and the blue
    /// half along -X, so the image's longitude is not mirrored or turned.
    #[test]
    fn cpu_backend_renders_an_environment_image_in_the_right_longitude() {
        use operandi_cycles::{EnvironmentLayer, EnvironmentTexture, EnvironmentTextureSource};

        crate::tests::use_installed_resources();
        let dir = scratch_dir("environment-image");
        let path = write_longitude_image(&dir);

        let mut settings = quad_settings();
        settings.width = 16;
        settings.height = 16;
        settings.samples = 4;
        settings.lights = Some(Vec::new());
        let mut layer = EnvironmentLayer::flat([0.0; 3], 1.0);
        layer.layers = vec![EnvironmentTexture {
            source: EnvironmentTextureSource::Image(path.to_string_lossy().into_owned()),
            opacity: 1.0,
            mix: 0,
            invert: false,
            to_image: glam::DMat3::IDENTITY,
            light_probe: false,
        }];
        settings.world = vec![layer];

        let centre = |forward: glam::DVec3| {
            let mut settings = settings.clone();
            settings.view = operandi_cycles::View::perspective(
                glam::DVec3::ZERO,
                forward.cross(glam::DVec3::Y),
                glam::DVec3::Y,
                forward,
                0.2,
            );
            let control = RenderControl::default();
            let image = render_preview(&[], &settings, &control, Backend::Cpu, |_| {})
                .expect("the CPU oracle renders the environment");
            let i = (((image.height / 2) * image.width + image.width / 2) * 4) as usize;
            [image.rgba[i], image.rgba[i + 1], image.rgba[i + 2]]
        };

        let along_x = centre(glam::DVec3::X);
        assert!(
            along_x[0] > along_x[2],
            "+X should read the image's red half, got {along_x:?}"
        );
        let along_neg_x = centre(glam::DVec3::NEG_X);
        assert!(
            along_neg_x[2] > along_neg_x[0],
            "-X should read the image's blue half, got {along_neg_x:?}"
        );
        let _ = std::fs::remove_dir_all(&dir);
    }

    /// A 2 Color Gradient renders red above the horizon and blue below it,
    /// so the legacy two-lobe mapping is the one Cycles' gradient follows.
    #[test]
    fn cpu_backend_renders_a_two_colour_environment() {
        use operandi_core::environment::EnvironmentType;
        use operandi_cycles::EnvironmentLayer;

        crate::tests::use_installed_resources();
        let mut settings = quad_settings();
        settings.width = 16;
        settings.height = 16;
        settings.samples = 4;
        settings.lights = Some(Vec::new());
        let mut layer = EnvironmentLayer::flat([0.0; 3], 1.0);
        layer.material.kind = EnvironmentType::TwoColor;
        layer.material.zenith = [1.0, 0.0, 0.0];
        layer.material.nadir = [0.0, 0.0, 1.0];
        settings.world = vec![layer];
        settings.view = operandi_cycles::View::perspective(
            glam::DVec3::new(0.0, 0.0, 3.0),
            glam::DVec3::X,
            glam::DVec3::Y,
            glam::DVec3::NEG_Z,
            0.7,
        );

        let control = RenderControl::default();
        let image = render_preview(&[], &settings, &control, Backend::Cpu, |_| {})
            .expect("the CPU oracle renders the environment");
        let pixel = |x: u32, y: u32| {
            let i = ((y * image.width + x) * 4) as usize;
            [image.rgba[i], image.rgba[i + 1], image.rgba[i + 2]]
        };
        let top = pixel(8, 3);
        let bottom = pixel(8, 12);
        assert!(
            top[0] > top[2],
            "above the horizon should be the zenith colour, got {top:?}"
        );
        assert!(
            bottom[2] > bottom[0],
            "below the horizon should be the nadir colour, got {bottom:?}"
        );
    }

    /// A constant `CONST` op for the procedural chains below.
    fn const_op(colour: [f32; 3]) -> operandi_cycles::ShaderOp {
        operandi_cycles::ShaderOp {
            op: operandi_cycles::ShaderOp::CONST,
            mode: 0,
            a: -1,
            b: -1,
            fac: -1,
            value: colour,
            image: -1,
            xform: [0.0; 12],
        }
    }

    /// A checker layer renders its two zones in the same cells as Cycles.
    /// Operandi's even cells are its zone 2, so tetopath's `colorA` (even
    /// parity) must be zone 2 and `colorB` zone 1; the locator scale is
    /// doubled because Operandi halves its cells.
    #[test]
    fn cpu_backend_renders_a_checker_texture() {
        use operandi_core::shader_eval::Input;
        use operandi_cycles::{RenderShader, ShaderOp};

        crate::tests::use_installed_resources();
        let mut quad = quad_mesh();
        let mut shader = RenderShader::compile(
            &operandi_core::shader_tree::ShaderTree::default()
                .evaluate(&operandi_core::shader_eval::Context {
                    item: 1,
                    ancestors: &[],
                    material: "Default",
                    part: None,
                    sets: &[],
                    locators: &[],
                })
                .principled(),
            &operandi_core::scene::Scene::default(),
        );
        shader.ops.clear();
        shader.inputs.fill(-1);
        // A locator of half-size units: the packet doubles it, so tetopath's
        // cells are one world unit and the quad spans two cells per axis.
        shader.ops.push(ShaderOp {
            op: ShaderOp::LOCATOR,
            mode: 0,
            a: -1,
            b: -1,
            fac: -1,
            value: [0.0; 3],
            image: -1,
            xform: [0.5, 0.0, 0.0, 0.0, 0.0, 0.5, 0.0, 0.0, 0.0, 0.0, 0.5, 0.0],
        });
        // Square checker on the locator's Z axis, no transition.
        shader.ops.push(ShaderOp {
            op: ShaderOp::PATTERN,
            mode: 0,
            a: 0,
            b: -1,
            fac: -1,
            value: [0.0; 3],
            image: -1,
            xform: [0.0, 2.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0],
        });
        // Zone 1 red, zone 2 green; MIX(t, zone1, zone2).
        shader.ops.push(const_op([1.0, 0.0, 0.0]));
        shader.ops.push(const_op([0.0, 1.0, 0.0]));
        shader.ops.push(ShaderOp {
            op: ShaderOp::MIX,
            mode: operandi_core::shader_eval::Mix::Blend.cycles_code(),
            a: 2,
            b: 3,
            fac: 1,
            value: [0.0; 3],
            image: -1,
            xform: [0.0; 12],
        });
        shader.inputs[Input::BaseColor as usize] = 4;
        quad.shader = Some(shader);

        let control = RenderControl::default();
        let mut summary = None;
        let image = render_preview(
            &[quad],
            &quad_settings(),
            &control,
            Backend::Cpu,
            |report| summary = Some(report.summary()),
        )
        .expect("the CPU oracle renders the checker quad");
        assert_eq!(summary.as_deref(), Some(""), "the packet is representable");

        let pixel = |x: u32, y: u32| {
            let i = ((y * image.width + x) * 4) as usize;
            [image.rgba[i], image.rgba[i + 1], image.rgba[i + 2]]
        };
        // Screen top-left is world (−x, +y): floor(−0.16) + floor(0.16) = −1,
        // an odd cell, so zone 1 (red). Its diagonal neighbours are even
        // cells, so zone 2 (green).
        let top_left = pixel(19, 19);
        let top_right = pixel(29, 19);
        let bottom_left = pixel(19, 29);
        let bottom_right = pixel(29, 29);
        assert!(
            top_left[0] > top_left[1] && top_left[0] > top_left[2],
            "top-left should be zone 1 red, got {top_left:?}"
        );
        assert!(
            top_right[1] > top_right[0] && top_right[1] > top_right[2],
            "top-right should be zone 2 green, got {top_right:?}"
        );
        assert!(
            bottom_left[1] > bottom_left[0] && bottom_left[1] > bottom_left[2],
            "bottom-left should be zone 2 green, got {bottom_left:?}"
        );
        assert!(
            bottom_right[0] > bottom_right[1] && bottom_right[0] > bottom_right[2],
            "bottom-right should be zone 1 red, got {bottom_right:?}"
        );
    }

    /// A noise layer is accepted by the planner and draws a varying field,
    /// while the report states that the field is tetopath's own, not Cycles'.
    #[test]
    fn cpu_backend_renders_a_noise_texture() {
        use operandi_core::shader_eval::Input;
        use operandi_cycles::{RenderShader, ShaderOp};

        crate::tests::use_installed_resources();
        let mut quad = quad_mesh();
        let mut shader = RenderShader::compile(
            &operandi_core::shader_tree::ShaderTree::default()
                .evaluate(&operandi_core::shader_eval::Context {
                    item: 1,
                    ancestors: &[],
                    material: "Default",
                    part: None,
                    sets: &[],
                    locators: &[],
                })
                .principled(),
            &operandi_core::scene::Scene::default(),
        );
        shader.ops.clear();
        shader.inputs.fill(-1);
        shader.ops.push(ShaderOp {
            op: ShaderOp::LOCATOR,
            mode: 0,
            a: -1,
            b: -1,
            fac: -1,
            value: [0.0; 3],
            image: -1,
            xform: [1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0],
        });
        // Fractal, 4 octaves, ratio 2, gain 0.5.
        shader.ops.push(ShaderOp {
            op: ShaderOp::PATTERN,
            mode: 3,
            a: 0,
            b: -1,
            fac: -1,
            value: [0.0; 3],
            image: -1,
            xform: [0.0, 0.0, 4.0, 2.0, 0.5, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0],
        });
        shader.ops.push(const_op([0.05, 0.05, 0.05]));
        shader.ops.push(const_op([0.95, 0.95, 0.95]));
        shader.ops.push(ShaderOp {
            op: ShaderOp::MIX,
            mode: operandi_core::shader_eval::Mix::Blend.cycles_code(),
            a: 2,
            b: 3,
            fac: 1,
            value: [0.0; 3],
            image: -1,
            xform: [0.0; 12],
        });
        shader.inputs[Input::BaseColor as usize] = 4;
        quad.shader = Some(shader);

        let control = RenderControl::default();
        let mut summary = None;
        let image = render_preview(
            &[quad],
            &quad_settings(),
            &control,
            Backend::Cpu,
            |report| summary = Some(report.summary()),
        )
        .expect("the CPU oracle renders the noise quad");
        let summary = summary.expect("a report");
        assert!(
            summary.contains("value noise"),
            "the report should name tetopath's own field: {summary}"
        );

        // A varying field: the quad's darkest and brightest interior pixels
        // must differ, which a constant fallback would not.
        let mut low = f32::INFINITY;
        let mut high = f32::NEG_INFINITY;
        for y in 14..34 {
            for x in 14..34 {
                let i = ((y * image.width + x) * 4) as usize;
                low = low.min(image.rgba[i]);
                high = high.max(image.rgba[i]);
            }
        }
        assert!(
            high - low > 0.1,
            "the noise field should vary, got {low}..{high}"
        );
    }

    /// A cancel that arrives before the first batch is honoured without a
    /// frame, exactly as in the Cycles path.
    #[test]
    fn pre_cancelled_render_returns_an_error() {
        crate::tests::use_installed_resources();
        let control = RenderControl::default();
        control.cancel();
        let result = render_preview_live(
            &[cube()],
            &cube_settings(32),
            &control,
            Backend::Cpu,
            |_| {},
            |_| panic!("a cancelled render must not publish a frame"),
            |_| {},
        );
        assert!(result.is_err(), "a cancelled render must return an error");
    }

    /// The real progressive path needs Metal: `gpu_render` calls the progress
    /// callback once per sample batch, so several films are published. On the
    /// CPU oracle (above) there is only the final one.
    #[test]
    #[ignore = "needs a Metal device; run with --ignored --nocapture and OPERANDI_TETOPATH_BACKEND unset"]
    fn metal_publishes_progressive_frames() {
        crate::tests::use_installed_resources();
        let mut settings = cube_settings(256);
        settings.samples = 512;
        let control = RenderControl::default();
        let mut frames = 0usize;
        let mut extents = Vec::new();
        let image = render_preview_live(
            &[cube()],
            &settings,
            &control,
            Backend::Metal,
            |_| {},
            |film| {
                frames += 1;
                extents.push((film.width, film.height));
                eprintln!("progressive frame {frames}");
            },
            |_| {},
        )
        .expect("Metal renders progressively");

        assert!(frames >= 2, "expected intermediate frames, got {frames}");
        assert!(extents.iter().all(|&e| e == (256, 256)));
        assert_eq!((image.width, image.height), (256, 256));
    }
}
