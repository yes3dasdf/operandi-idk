//! Operandi render data → tetopath scene items (M1, first slice: cameras).
//!
//! The plan of record (docs/additions/tetopath-live-renderer.md §5.2) says
//! the camera mapping is the part the user judges the port by. This module
//! translates a Cycles-neutral `View` (the same one the Preview builds) to
//! a tetopath `Camera` item, and refuses what tetopath cannot represent
//! rather than guessing.

use operandi_render::{LensShape, View};
use serde_json::{Value, json};

/// What the adapter needs beyond the `View` to make a tetopath camera.
///
/// `View` deliberately carries no film width or clipping switch, but
/// tetopath's f-stop and clip channels need both — this is the "extend the
/// adapter" option from the mapping table, not a scene-format change.
#[derive(Clone, Copy, Debug)]
pub struct CameraSpec<'a> {
    pub view: &'a View,
    /// Picture aspect (width / height), from the Preview area.
    pub aspect: f64,
    /// The camera item's film width in metres (0.036 by default).
    pub film_width_m: f64,
    /// CP-V16 Lens Distortion, -1..1 (0 renders rectilinear).
    pub lens_distortion: f64,
    /// The camera item's render-only lens shape (aperture, vignette,
    /// pixel aspect, perspective correction and Seidel terms).
    pub lens: LensShape,
    /// `false` disables clipping (0 depth channels in tetopath).
    pub clipping: bool,
}

fn channel(kind: &str, value: Value) -> Value {
    json!({ "type": kind, "v": value })
}

fn color(v: [f64; 3]) -> Value {
    channel("color", json!(v))
}

/// Realistic lens (tetopath design 25 §6g): the glass prescription
/// replaces the synthetic distortion, Seidel set and optical vignette
/// `camera_channels` skips while it is on (the packet's gating turns
/// them off with a note; this keeps a direct caller honest too).
fn insert_realistic_lens(channels: &mut serde_json::Map<String, Value>, lens: &LensShape) {
    if !lens.realistic_lens {
        return;
    }
    channels.insert("realisticLens".into(), channel("bool", json!(true)));
    channels.insert(
        "lensPreset".into(),
        channel("string", json!(lens.lens_preset.label())),
    );
}

/// Translates `spec` into the channels of a tetopath `Camera` item.
///
/// Returns an error naming the unsupported feature. Panoramic projections
/// are refused in v1: tetopath has no spherical/cylindrical path, and a
/// silent perspective substitution would render a different picture.
pub fn camera_channels(spec: &CameraSpec<'_>) -> Result<Value, String> {
    let view = spec.view;
    if view.panorama.is_some() {
        return Err("tetopath: panoramic cameras are not supported (v1)".into());
    }
    if !spec.aspect.is_finite() || spec.aspect <= 0.0 {
        return Err("tetopath: camera aspect must be positive".into());
    }
    if view.half_height_tan <= 0.0 || !view.half_height_tan.is_finite() {
        return Err("tetopath: camera field of view must be positive".into());
    }

    let position = [view.position.x, view.position.y, view.position.z];
    let target = [
        view.position.x + view.forward.x,
        view.position.y + view.forward.y,
        view.position.z + view.forward.z,
    ];
    let up = [view.up.x, view.up.y, view.up.z];
    let mut channels = serde_json::Map::new();
    channels.insert("position".into(), color(position));
    channels.insert("target".into(), color(target));
    channels.insert("up".into(), color(up));

    // tetopath's CameraForm::vertical_fov prefers focalLength + filmWidth
    // over the fov channel, so set all three consistently, in millimetres.
    // The fov channel is still written for scene viewers that read it.
    let fov_deg = (2.0 * view.half_height_tan.atan()).to_degrees();
    channels.insert("fov".into(), channel("float", json!(fov_deg)));
    let film_width_mm = (spec.film_width_m * 1000.0).max(f64::EPSILON);
    channels.insert("filmWidth".into(), channel("float", json!(film_width_mm)));

    if let Some(half_height) = view.orthographic {
        // orthoWidth is world units across the image width.
        if half_height <= 0.0 || !half_height.is_finite() {
            return Err("tetopath: orthographic height must be positive".into());
        }
        channels.insert(
            "projection".into(),
            channel("string", json!("Orthographic")),
        );
        channels.insert(
            "orthoWidth".into(),
            channel("float", json!(2.0 * half_height * spec.aspect)),
        );
    } else {
        // focal length from the vertical half-angle and the picture aspect:
        // 2*atan(film/(2*focal*aspect)) == 2*atan(half_height_tan).
        let focal_mm = film_width_mm / (2.0 * spec.aspect * view.half_height_tan);
        channels.insert("projection".into(), channel("string", json!("Perspective")));
        channels.insert("focalLength".into(), channel("float", json!(focal_mm)));
    }

    // View.shift is in half-widths/half-heights; tetopath stores fractions
    // of width/height and doubles them at the ray origin.
    channels.insert(
        "lensShiftX".into(),
        channel("float", json!(view.shift[0] * 0.5)),
    );
    channels.insert(
        "lensShiftY".into(),
        channel("float", json!(view.shift[1] * 0.5)),
    );

    // Lens Distortion warps the film plane radially, -1..1, positive =
    // barrel. Zero is tetopath's own default, so a plain scene writes no
    // channel and renders exactly as before.
    if spec.lens_distortion != 0.0 && !spec.lens.realistic_lens {
        if !spec.lens_distortion.is_finite() || spec.lens_distortion.abs() > 1.0 {
            return Err(format!(
                "tetopath: lens distortion {} is outside -1..1",
                spec.lens_distortion
            ));
        }
        channels.insert(
            "lensDistortion".into(),
            channel("float", json!(spec.lens_distortion)),
        );
    }

    // The lens shape is render-only. Each channel is written only when it
    // leaves tetopath's own default, so a camera that never touched these
    // rows produces exactly the scene it did before.
    let lens = spec.lens;
    let range = |value: f64, lo: f64, hi: f64, name: &str| -> Result<(), String> {
        if !(value.is_finite() && (lo..=hi).contains(&value)) {
            return Err(format!("tetopath: {name} {value} is outside {lo}..{hi}"));
        }
        Ok(())
    };
    if lens.aperture_aspect != 1.0 {
        range(lens.aperture_aspect, 0.1, 10.0, "aperture aspect")?;
        channels.insert(
            "apertureAspect".into(),
            channel("float", json!(lens.aperture_aspect)),
        );
    }
    if lens.aperture_roundedness != 0.0 {
        range(lens.aperture_roundedness, 0.0, 1.0, "aperture roundedness")?;
        channels.insert(
            "apertureRoundedness".into(),
            channel("float", json!(lens.aperture_roundedness)),
        );
    }
    if lens.aperture_edge != 0.0 {
        range(lens.aperture_edge, 0.0, 1.0, "aperture edge")?;
        channels.insert(
            "apertureEdge".into(),
            channel("float", json!(lens.aperture_edge)),
        );
    }
    if lens.central_obstruction != 0.0 {
        range(lens.central_obstruction, 0.0, 0.99, "central obstruction")?;
        channels.insert(
            "centralObstruction".into(),
            channel("float", json!(lens.central_obstruction)),
        );
    }
    if lens.pixel_aspect != 1.0 {
        range(lens.pixel_aspect, 0.01, 100.0, "pixel aspect")?;
        channels.insert(
            "pixelAspectRatio".into(),
            channel("float", json!(lens.pixel_aspect)),
        );
    }
    if lens.perspective_correction {
        channels.insert("perspectiveCorrection".into(), channel("bool", json!(true)));
    }
    if lens.optical_vignette_distance != 0.0 && !lens.realistic_lens {
        range(
            lens.optical_vignette_distance,
            0.0,
            1.0e6,
            "optical vignette distance",
        )?;
        channels.insert(
            "opticalVignetteDistance".into(),
            channel("float", json!(lens.optical_vignette_distance)),
        );
    }
    if lens.optical_vignette_scale != 1.0 && !lens.realistic_lens {
        range(
            lens.optical_vignette_scale,
            0.0,
            100.0,
            "optical vignette scale",
        )?;
        channels.insert(
            "opticalVignetteScale".into(),
            channel("float", json!(lens.optical_vignette_scale)),
        );
    }
    if lens.seidel_aberrations && !lens.realistic_lens {
        channels.insert("seidelAberrations".into(), channel("bool", json!(true)));
    }
    for (value, name, channel_name) in [
        (
            lens.spherical_aberration,
            "spherical aberration",
            "sphericalAberration",
        ),
        (lens.coma, "coma", "coma"),
        (lens.astigmatism, "astigmatism", "astigmatism"),
        (lens.field_curvature, "field curvature", "fieldCurvature"),
    ] {
        if value != 0.0 && !lens.realistic_lens {
            range(value, -1.0, 1.0, name)?;
            channels.insert(channel_name.into(), channel("float", json!(value)));
        }
    }

    insert_realistic_lens(&mut channels, &lens);

    let (near, far) = if spec.clipping { view.clip } else { (0.0, 0.0) };
    channels.insert("nearClipDepth".into(), channel("float", json!(near)));
    channels.insert("farClipDepth".into(), channel("float", json!(far)));

    if let Some(dof) = view.dof {
        // tetopath's f-stop is focal(mm) / aperture diameter(mm), while
        // the View carries an aperture radius in metres.
        let f_stop = if dof.aperture_radius > 0.0 {
            film_width_mm
                / (2.0 * spec.aspect * view.half_height_tan)
                / (2.0 * dof.aperture_radius * 1000.0)
        } else {
            0.0
        };
        channels.insert("fStop".into(), channel("float", json!(f_stop)));
        channels.insert(
            "focusDistance".into(),
            channel("float", json!(dof.focus_distance)),
        );
        channels.insert("apertureBlades".into(), channel("int", json!(dof.blades)));
        // tetopath names this channel in degrees; the View keeps radians.
        channels.insert(
            "apertureRotation".into(),
            channel("float", json!(dof.blades_rotation.to_degrees())),
        );
    }

    Ok(Value::Object(channels))
}

/// Builds the camera `Camera` item (id 2, by convention) for a scene.
pub fn camera_item(spec: &CameraSpec<'_>) -> Result<Value, String> {
    Ok(json!({
        "id": 2,
        "name": "camera",
        "type": "Camera",
        "channels": camera_channels(spec)?,
    }))
}

#[cfg(test)]
mod tests {
    use super::*;
    use glam::DVec3;
    use operandi_render::{Dof, Panorama, View};

    fn view() -> View {
        View::perspective(
            DVec3::new(0.0, 0.0, 4.0),
            DVec3::X,
            DVec3::Y,
            DVec3::NEG_Z,
            0.36397023426620234, // tan(20°)
        )
    }

    fn spec(view: &View) -> CameraSpec<'_> {
        CameraSpec {
            view,
            aspect: 1.0,
            film_width_m: 0.036,
            lens_distortion: 0.0,
            lens: LensShape::default(),
            clipping: false,
        }
    }

    #[test]
    fn perspective_camera_follows_the_view() {
        let view = view();
        let channels = camera_channels(&spec(&view)).expect("translate");
        assert_eq!(channels["position"]["v"], json!([0.0, 0.0, 4.0]));
        assert_eq!(channels["target"]["v"], json!([0.0, 0.0, 3.0]));
        assert_eq!(channels["up"]["v"], json!([0.0, 1.0, 0.0]));
        assert_eq!(channels["projection"]["v"], "Perspective");
        let fov = channels["fov"]["v"].as_f64().unwrap();
        assert!((fov - 40.0).abs() < 1e-6, "fov {fov}");
        // 36 mm / (2 * 1 * tan 20°) — tetopath's vertical_fov inverts this.
        let focal = channels["focalLength"]["v"].as_f64().unwrap();
        assert!((focal - focal_from_view()).abs() < 0.01, "focal {focal}");
        assert_eq!(channels["filmWidth"]["v"], 36.0);
        assert_eq!(channels["nearClipDepth"]["v"], 0.0);
        assert_eq!(channels["farClipDepth"]["v"], 0.0);
    }

    #[test]
    fn film_shift_is_halved_for_tetopath() {
        let mut view = view();
        view.shift = [0.4, -0.2];
        let channels = camera_channels(&spec(&view)).expect("translate");
        assert_eq!(channels["lensShiftX"]["v"], 0.2);
        assert_eq!(channels["lensShiftY"]["v"], -0.1);
    }

    #[test]
    fn orthographic_camera_uses_world_width() {
        let mut view = view();
        view.orthographic = Some(2.0);
        let mut s = spec(&view);
        s.aspect = 16.0 / 9.0;
        let channels = camera_channels(&s).expect("translate");
        assert_eq!(channels["projection"]["v"], "Orthographic");
        let width = channels["orthoWidth"]["v"].as_f64().unwrap();
        assert!((width - 2.0 * 2.0 * 16.0 / 9.0).abs() < 1e-9, "{width}");
        assert!(channels.get("focalLength").is_none());
    }

    #[test]
    fn depth_of_field_maps_fstop_and_blades() {
        let mut view = view();
        view.dof = Some(Dof {
            aperture_radius: 0.01, // 10 mm radius, 20 mm diameter
            focus_distance: 3.5,
            blades: 6,
            blades_rotation: std::f64::consts::FRAC_PI_4,
        });
        let channels = camera_channels(&spec(&view)).expect("translate");
        let f_stop = channels["fStop"]["v"].as_f64().unwrap();
        assert!((f_stop - focal_from_view() / 20.0).abs() < 1e-6, "{f_stop}");
        assert_eq!(channels["focusDistance"]["v"], 3.5);
        assert_eq!(channels["apertureBlades"]["v"], 6);
        assert!((channels["apertureRotation"]["v"].as_f64().unwrap() - 45.0).abs() < 1e-6);
    }

    fn focal_from_view() -> f64 {
        36.0 / (2.0 * 0.36397023426620234)
    }

    #[test]
    fn lens_distortion_maps_to_its_channel() {
        let view = view();
        // Zero is tetopath's default: no channel, so old scenes are unchanged.
        let channels = camera_channels(&spec(&view)).expect("translate");
        assert!(channels.get("lensDistortion").is_none());
        let mut s = spec(&view);
        s.lens_distortion = -0.35;
        let channels = camera_channels(&s).expect("translate");
        assert_eq!(channels["lensDistortion"]["v"], -0.35);
        // Out of tetopath's -1..1 range is refused, not clamped silently.
        let mut s = spec(&view);
        s.lens_distortion = 1.5;
        let error = camera_channels(&s).unwrap_err();
        assert!(error.contains("lens distortion"), "{error}");
    }

    #[test]
    fn the_camera_film_back_sets_its_own_width() {
        let view = view();
        let mut s = spec(&view);
        s.film_width_m = 0.05;
        let channels = camera_channels(&s).expect("translate");
        assert_eq!(channels["filmWidth"]["v"], 50.0);
        // The view's vertical FOV survives: focal is derived from the film
        // back, so a 50 mm film asks for a longer focal than a 36 mm one.
        let focal = channels["focalLength"]["v"].as_f64().unwrap();
        let expected = 50.0 / (2.0 * 0.36397023426620234);
        assert!((focal - expected).abs() < 1e-6, "focal {focal}");
    }

    #[test]
    fn the_lens_shape_channels_are_written_only_when_set() {
        let view = view();
        let channels = camera_channels(&spec(&view)).expect("translate");
        for key in [
            "apertureAspect",
            "apertureRoundedness",
            "apertureEdge",
            "centralObstruction",
            "pixelAspectRatio",
            "perspectiveCorrection",
            "opticalVignetteDistance",
            "opticalVignetteScale",
            "seidelAberrations",
            "sphericalAberration",
            "coma",
            "astigmatism",
            "fieldCurvature",
        ] {
            assert!(channels.get(key).is_none(), "{key} at its default");
        }

        let mut s = spec(&view);
        s.lens = LensShape {
            aperture_aspect: 1.5,
            aperture_roundedness: 0.25,
            aperture_edge: 0.5,
            central_obstruction: 0.4,
            pixel_aspect: 2.0,
            perspective_correction: true,
            optical_vignette_distance: 0.08,
            optical_vignette_scale: 0.9,
            seidel_aberrations: true,
            spherical_aberration: -0.2,
            coma: 0.3,
            astigmatism: -0.4,
            field_curvature: 0.5,
            ..LensShape::default()
        };
        let channels = camera_channels(&s).expect("translate");
        assert_eq!(channels["apertureAspect"]["v"], 1.5);
        assert_eq!(channels["apertureRoundedness"]["v"], 0.25);
        assert_eq!(channels["apertureEdge"]["v"], 0.5);
        assert_eq!(channels["centralObstruction"]["v"], 0.4);
        assert_eq!(channels["pixelAspectRatio"]["v"], 2.0);
        assert_eq!(channels["perspectiveCorrection"]["v"], true);
        assert_eq!(channels["opticalVignetteDistance"]["v"], 0.08);
        assert_eq!(channels["opticalVignetteScale"]["v"], 0.9);
        assert_eq!(channels["seidelAberrations"]["v"], true);
        assert_eq!(channels["sphericalAberration"]["v"], -0.2);
        assert_eq!(channels["coma"]["v"], 0.3);
        assert_eq!(channels["astigmatism"]["v"], -0.4);
        assert_eq!(channels["fieldCurvature"]["v"], 0.5);
    }

    #[test]
    fn an_out_of_range_lens_shape_is_refused() {
        let view = view();
        let mut s = spec(&view);
        s.lens.pixel_aspect = 0.0;
        let error = camera_channels(&s).unwrap_err();
        assert!(error.contains("pixel aspect"), "{error}");
        let mut s = spec(&view);
        s.lens.central_obstruction = 1.0;
        let error = camera_channels(&s).unwrap_err();
        assert!(error.contains("central obstruction"), "{error}");
    }

    #[test]
    fn panoramic_cameras_are_refused() {
        let mut view = view();
        view.panorama = Some(Panorama {
            cylindrical: false,
            vr: false,
        });
        let error = camera_channels(&spec(&view)).unwrap_err();
        assert!(error.contains("panoramic"), "{error}");
    }
}
