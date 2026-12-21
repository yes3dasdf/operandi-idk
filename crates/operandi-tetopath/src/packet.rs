//! Operandi render data → a tetopath `.mrx` scene (M1/M2).
//!
//! The adapter input is the same neutral packet Cycles gets: `RenderMesh`
//! values (world space when placed) plus `Settings` (view, lights, world,
//! samples). This module turns that into the scene JSON tetopath's
//! supervisor loads, and writes the mesh payloads next to it.
//!
//! Two rules from the plan of record drive the code:
//!
//! - meshes are baked into world space (plan §6: one less class of transform
//!   bugs across the boundary), and
//! - anything tetopath cannot represent is added to [`Report`] instead of
//!   being silently dropped.

use std::fmt::Write as _;
use std::fs;
use std::path::{Path, PathBuf};

use operandi_core::material::specular_reflectance;
use operandi_core::osl::{OslParameter, OslShader};
use operandi_core::shader_eval::{Input, Mix};
use operandi_render::{
    EnvironmentLayer, EnvironmentTextureSource, LightShape, Pass, RenderMesh, RenderShader,
    SceneLight, Settings, ShaderOp,
};
use serde_json::{Map, Value, json};

use crate::scene::{CameraSpec, camera_item};

/// The scene and payload folder one preview frame renders from.
#[derive(Debug)]
pub struct ScenePacket {
    /// The `.mrx` document text.
    pub json: String,
    /// Folder the scene's `meshFile` paths resolve against.
    pub base_dir: PathBuf,
    /// Id of the Camera item tetopath should look through.
    pub camera_id: u64,
    /// Bits of [`crate::AovChannel::bit`] the Render Outputs ask for (Q2);
    /// 0 when no output needs a data pass.
    pub aov_mask: u32,
    /// True when a light's links became tetopath `include`/`exclude` names.
    /// tetopath's Metal transport refuses linked lights, so the preview
    /// renders this packet on the CPU.
    pub uses_light_linking: bool,
    /// Features the packet could not represent.
    pub report: Report,
}

/// What the translation had to leave out.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Report {
    pub unsupported: Vec<String>,
}

/// How many distinct reasons a report keeps; a broken material on every
/// surface would otherwise produce an unreadable wall.
pub const REPORT_CAP: usize = 32;

impl Report {
    fn note(&mut self, text: impl Into<String>) {
        // Keep the first few reasons.
        if self.unsupported.len() >= REPORT_CAP {
            return;
        }
        let text = text.into();
        if !self.unsupported.contains(&text) {
            self.unsupported.push(text);
        }
    }

    /// The report as one line for the Preview's status bar.
    pub fn summary(&self) -> String {
        match self.unsupported.as_slice() {
            [] => String::new(),
            [one] => format!("tetopath: {one}"),
            [first, rest @ ..] => {
                format!("tetopath: {first} (+{} more)", rest.len())
            }
        }
    }
}

/// The default film width when the camera item does not name one. It only
/// fixes the focal-length unit; the field of view comes from the `View`.
const DEFAULT_FILM_WIDTH_M: f64 = 0.036;

/// Clamps a lens-shape value to the range tetopath accepts, reporting a
/// hand-edited value that is outside it. A non-finite value falls back to
/// the channel's default.
fn lens_value(
    report: &mut Report,
    value: f64,
    range: std::ops::RangeInclusive<f64>,
    default: f64,
    name: &str,
) -> f64 {
    if !value.is_finite() {
        report.note(format!("{name} is not a number; {default} is used"));
        return default;
    }
    if !range.contains(&value) {
        let clamped = value.clamp(*range.start(), *range.end());
        report.note(format!(
            "{name} {value} is outside {}..{}; {clamped} is used",
            range.start(),
            range.end()
        ));
        return clamped;
    }
    value
}

/// The realistic-lens gate (tetopath design 25 §6g): the glass supplies
/// distortion, aberrations and mechanical vignetting, so tetopath refuses
/// a build with the synthetic Lens Distortion, Seidel set or optical
/// vignette switched on beside it, and it needs a preset, a perspective
/// camera and a focus distance. Like the Depth of Field gating above,
/// turn the offending parts off with a note rather than failing the
/// whole render. `lens_distortion` is the packet's sanitized value.
fn gate_realistic_lens(
    lens: &mut operandi_render::LensShape,
    lens_distortion: &mut f64,
    view: &operandi_render::View,
    report: &mut Report,
) {
    use operandi_core::camera_light::LensPreset;
    if !lens.realistic_lens {
        return;
    }
    let off = |report: &mut Report, lens: &mut operandi_render::LensShape, why: &str| {
        report.note(format!(
            "Realistic Lens {why}; it is off (the thin lens renders)"
        ));
        lens.realistic_lens = false;
    };
    if lens.lens_preset == LensPreset::Off {
        off(report, lens, "needs a glass preset but Lens Preset is Off");
        return;
    }
    if view.orthographic.is_some() {
        off(report, lens, "does not support orthographic projection");
        return;
    }
    match view.dof {
        None => off(report, lens, "needs Depth of Field (a focus distance)"),
        Some(dof) if dof.focus_distance <= 0.0 || !dof.focus_distance.is_finite() => {
            off(report, lens, "needs a focus distance above 0")
        }
        _ => {}
    }
    if !lens.realistic_lens {
        return;
    }
    let mut dropped = false;
    if *lens_distortion != 0.0 {
        *lens_distortion = 0.0;
        dropped = true;
    }
    if lens.optical_vignette_distance != 0.0 {
        lens.optical_vignette_distance = 0.0;
        dropped = true;
    }
    if lens.optical_vignette_scale != 1.0 {
        lens.optical_vignette_scale = 1.0;
        dropped = true;
    }
    if lens.seidel_aberrations
        || lens.spherical_aberration != 0.0
        || lens.coma != 0.0
        || lens.astigmatism != 0.0
        || lens.field_curvature != 0.0
    {
        lens.seidel_aberrations = false;
        lens.spherical_aberration = 0.0;
        lens.coma = 0.0;
        lens.astigmatism = 0.0;
        lens.field_curvature = 0.0;
        dropped = true;
    }
    if dropped {
        report.note(
            "Realistic Lens supplies distortion, aberrations and vignetting; \
             the synthetic Lens Distortion, Seidel set and optical vignette are off",
        );
    }
}

/// PFX-3: provisional Warp RGB layer. Off, amount 0, or all channel
/// weights 0 is the exact identity and omitted. The optional channel
/// spread/phase and ripple knobs are written only when non-neutral, so an
/// old Warp RGB packet keeps the same channels and bytes.
fn warp_rgb_item(settings: &Settings) -> Option<Value> {
    let warp_weights = settings.warp_weights;
    if !(settings.warp_rgb && settings.warp_amount > 0.0 && warp_weights.iter().any(|w| *w != 0.0))
    {
        return None;
    }
    let mut channels = Map::new();
    channels.insert(
        "amount".into(),
        channel("float", json!(settings.warp_amount.clamp(0.0, 1.0))),
    );
    channels.insert(
        "warpRed".into(),
        channel("float", json!(warp_weights[0].clamp(0.0, 4.0))),
    );
    channels.insert(
        "warpGreen".into(),
        channel("float", json!(warp_weights[1].clamp(0.0, 4.0))),
    );
    channels.insert(
        "warpBlue".into(),
        channel("float", json!(warp_weights[2].clamp(0.0, 4.0))),
    );
    channels.insert(
        "direction".into(),
        channel("float", json!(settings.warp_direction.clamp(-360.0, 360.0))),
    );
    channels.insert(
        "smoothing".into(),
        channel("float", json!(settings.warp_smoothing.clamp(0.0, 64.0))),
    );
    channels.insert(
        "wrap".into(),
        channel("string", json!(settings.warp_wrap.as_str())),
    );
    if settings.warp_channel_spread != 0.0 {
        channels.insert(
            "channelSpread".into(),
            channel(
                "float",
                json!(settings.warp_channel_spread.clamp(-180.0, 180.0)),
            ),
        );
    }
    if settings.warp_channel_phase != 0.0 {
        channels.insert(
            "channelPhase".into(),
            channel("float", json!(settings.warp_channel_phase.clamp(0.0, 1.0))),
        );
    }
    if settings.warp_ripple != 0.0 {
        channels.insert(
            "ripple".into(),
            channel("float", json!(settings.warp_ripple.clamp(0.0, 1.0))),
        );
    }
    if settings.warp_ripple_period != operandi_core::post_effects::WARP_DEFAULT_RIPPLE_PERIOD {
        channels.insert(
            "ripplePeriod".into(),
            channel("float", json!(settings.warp_ripple_period.clamp(0.01, 0.5))),
        );
    }
    if settings.warp_ripple_phase != 0.0 {
        channels.insert(
            "ripplePhase".into(),
            channel("float", json!(settings.warp_ripple_phase.clamp(0.0, 360.0))),
        );
    }
    if settings.warp_ripple_falloff != 0.0 {
        channels.insert(
            "rippleFalloff".into(),
            channel("float", json!(settings.warp_ripple_falloff.clamp(0.0, 4.0))),
        );
    }
    Some(json!({
        "id": 1_000_113,
        "name": "warpRgb",
        "type": "WarpRgb",
        "channels": channels,
    }))
}

/// Tetopath-native depth-aware fog (PC4/PC7) as a post item, or none at
/// density 0 (tetopath's layer is then the exact identity, like the
/// chromatic aberration and vignette items at zero). The ranges mirror
/// tetopath's reader caps; the scene's values were validated when set.
fn fog_post_item(settings: &Settings) -> Option<Value> {
    if settings.fog_density <= 0.0 {
        return None;
    }
    Some(json!({
        "id": 1_000_103,
        "name": "fog",
        "type": "Fog",
        "channels": {
            "color": color(settings.fog_color),
            "density": channel("float", json!(settings.fog_density.clamp(0.0, 1000.0))),
            "start": channel("float", json!(settings.fog_start.clamp(0.0, 1.0e6))),
            "height": channel("float", json!(settings.fog_height.clamp(-1.0e6, 1.0e6))),
            "heightFalloff": channel("float", json!(settings.fog_height_falloff.clamp(0.0, 1.0e6))),
        },
    }))
}

fn channel(kind: &str, value: Value) -> Value {
    json!({ "type": kind, "v": value })
}

fn color(v: [f64; 3]) -> Value {
    channel("color", json!(v))
}

fn vec3(v: glam::DVec3) -> Value {
    color([v.x, v.y, v.z])
}

fn f64s(v: [f32; 3]) -> [f64; 3] {
    [v[0] as f64, v[1] as f64, v[2] as f64]
}

/// The AOV mask the Render Outputs' passes ask for (Q2), and the names of
/// the passes tetopath cannot produce. Depth, Normal and Diffuse Color map to
/// tetopath's depth, normal and albedo channels; everything else is left out
/// and reported, never silently black.
fn aov_mask(settings: &Settings, report: &mut Report) -> u32 {
    let mut mask = 0;
    let mut unsupported: Vec<&'static str> = Vec::new();
    for &pass in &settings.passes {
        match crate::aov_channel(pass) {
            Some(channel) => mask |= channel.bit(),
            None => {
                let name = pass_label(pass);
                if !unsupported.contains(&name) {
                    unsupported.push(name);
                }
            }
        }
    }
    if !unsupported.is_empty() {
        report.note(format!(
            "Render Output passes tetopath cannot produce are left out: {}",
            unsupported.join(", ")
        ));
    }
    if !settings.values.is_empty() {
        report.note(
            "Render Output material values are not produced on the tetopath path".to_string(),
        );
    }
    mask
}

/// A pass's name for the report, in the Render Outputs' own words where the
/// pass is one of the common ones.
fn pass_label(pass: Pass) -> &'static str {
    use Pass::*;
    match pass {
        Depth => "Depth",
        Normal => "Normal",
        DiffuseDirect => "Diffuse Direct",
        DiffuseIndirect => "Diffuse Indirect",
        DiffuseColor => "Diffuse Color",
        GlossyDirect => "Glossy Direct",
        GlossyIndirect => "Glossy Indirect",
        GlossyColor => "Glossy Color",
        TransmissionDirect => "Transmission Direct",
        TransmissionIndirect => "Transmission Indirect",
        TransmissionColor => "Transmission Color",
        Emission => "Emission",
        Ao => "Ambient Occlusion",
        Incidence => "Shading Incidence",
        ObjectCoordinates => "Object Coordinates",
        Uv => "UV",
        Segment => "Segment",
        VolumeDirect => "Volume Direct",
        VolumeIndirect => "Volume Indirect",
        Background => "Background",
        SampleCount => "Sample Count",
        UnshadowedDirect => "Unshadowed Direct",
        other => {
            if other.crypto_kind().is_some() {
                "Cryptomatte"
            } else if matches!(
                other,
                Group0 | Group1 | Group2 | Group3 | Group4 | Group5 | Group6 | Group7
            ) {
                "Material Group coverage"
            } else {
                "another pass"
            }
        }
    }
}

/// Builds the tetopath scene for `settings` and `meshes`, writing the mesh
/// payloads into `dir` (created if needed).
///
/// The camera is `settings.view`; a camera tetopath cannot represent (a
/// panoramic projection) is an error here rather than a different picture.
pub fn build_packet(
    meshes: &[RenderMesh],
    settings: &Settings,
    dir: &Path,
) -> Result<ScenePacket, String> {
    fs::create_dir_all(dir).map_err(|e| format!("tetopath: cannot make {}: {e}", dir.display()))?;

    let width = settings.width.max(1);
    let height = settings.height.max(1);
    let aspect = f64::from(width) / f64::from(height.max(1));
    let mut report = Report::default();
    // The film back only fixes the focal-length unit; tetopath's picture
    // comes from the View. A missing or invalid camera falls back to the
    // 36 mm default and says so.
    let film_width_m = if settings.film_width_m.is_finite() && settings.film_width_m > 0.0 {
        settings.film_width_m
    } else {
        report.note(format!(
            "Film Width {} m is invalid; {:.0} mm is used",
            settings.film_width_m,
            DEFAULT_FILM_WIDTH_M * 1000.0
        ));
        DEFAULT_FILM_WIDTH_M
    };
    // Lens Distortion is stored as -1..1 but a hand-edited scene may carry
    // more; tetopath fails loudly outside its range, so clamp and report.
    let mut lens_distortion = if settings.lens_distortion.is_finite() {
        settings.lens_distortion.clamp(-1.0, 1.0)
    } else {
        0.0
    };
    if lens_distortion != settings.lens_distortion {
        report.note(format!(
            "Lens Distortion {} is outside -1..1; {lens_distortion} is used",
            settings.lens_distortion
        ));
    }
    // The lens shape is render-only; clamp what a hand-edited scene may
    // carry, and turn off the parts tetopath refuses without Depth of Field
    // or with a bladed aperture rather than failing the whole render.
    let mut lens = settings.lens;
    lens.aperture_aspect = lens_value(
        &mut report,
        lens.aperture_aspect,
        0.1..=10.0,
        1.0,
        "Aperture Aspect",
    );
    lens.aperture_roundedness = lens_value(
        &mut report,
        lens.aperture_roundedness,
        0.0..=1.0,
        0.0,
        "Aperture Roundedness",
    );
    lens.aperture_edge = lens_value(
        &mut report,
        lens.aperture_edge,
        0.0..=1.0,
        0.0,
        "Aperture Edge",
    );
    lens.central_obstruction = lens_value(
        &mut report,
        lens.central_obstruction,
        0.0..=0.99,
        0.0,
        "Central Obstruction",
    );
    lens.pixel_aspect = lens_value(
        &mut report,
        lens.pixel_aspect,
        0.01..=100.0,
        1.0,
        "Pixel Aspect",
    );
    lens.optical_vignette_distance = lens_value(
        &mut report,
        lens.optical_vignette_distance,
        0.0..=1.0e6,
        0.0,
        "Optical Vignette Distance",
    );
    lens.optical_vignette_scale = lens_value(
        &mut report,
        lens.optical_vignette_scale,
        0.0..=100.0,
        1.0,
        "Optical Vignette Scale",
    );
    lens.spherical_aberration = lens_value(
        &mut report,
        lens.spherical_aberration,
        -1.0..=1.0,
        0.0,
        "Spherical Aberration",
    );
    lens.coma = lens_value(&mut report, lens.coma, -1.0..=1.0, 0.0, "Coma");
    lens.astigmatism = lens_value(
        &mut report,
        lens.astigmatism,
        -1.0..=1.0,
        0.0,
        "Astigmatism",
    );
    lens.field_curvature = lens_value(
        &mut report,
        lens.field_curvature,
        -1.0..=1.0,
        0.0,
        "Field Curvature",
    );
    if lens.central_obstruction > 0.0 && settings.view.dof.is_some_and(|dof| dof.blades != 0) {
        report.note("Central Obstruction needs a circular aperture; the bladed aperture is used");
        lens.central_obstruction = 0.0;
    }
    let dof_on = settings.view.dof.is_some();
    let vignette_on = lens.optical_vignette_distance != 0.0 || lens.optical_vignette_scale != 1.0;
    if vignette_on && (settings.view.orthographic.is_some() || !dof_on) {
        report.note("Optical Vignette needs a perspective camera with Depth of Field; it is off");
        lens.optical_vignette_distance = 0.0;
        lens.optical_vignette_scale = 1.0;
    }
    let seidel_on = lens.seidel_aberrations
        && (lens.spherical_aberration != 0.0
            || lens.coma != 0.0
            || lens.astigmatism != 0.0
            || lens.field_curvature != 0.0);
    if seidel_on && (settings.view.orthographic.is_some() || !dof_on) {
        report
            .note("Seidel Aberrations need a perspective camera with Depth of Field; they are off");
        lens.seidel_aberrations = false;
    }
    gate_realistic_lens(&mut lens, &mut lens_distortion, &settings.view, &mut report);
    let spec = CameraSpec {
        view: &settings.view,
        aspect,
        film_width_m,
        lens_distortion,
        lens,
        clipping: true,
    };
    let camera = camera_item(&spec)?;

    let mut items = vec![camera];
    let mut links = Vec::new();
    let mut next_id = CAMERA_ID + 1;
    // One `OslShader` item per material tag. Several meshes may share a
    // tag; tetopath then dedupes the compiled program, and the link is
    // the same for each material item.
    let mut osl_items: std::collections::BTreeMap<String, u64> = Default::default();
    // Every packet object a linked light can reach, by its `.mrx` name and
    // receiver light set (LP-30..32).
    let mut link_receivers: Vec<LinkReceiver> = Vec::new();

    for (index, mesh) in meshes.iter().enumerate() {
        if mesh.triangles.is_empty() || mesh.positions.is_empty() {
            continue;
        }
        let mesh_name = format!("mesh{index}");
        let material_name = format!("mat{index}");
        let file_name = format!("{mesh_name}.obj");
        write_obj(mesh, &dir.join(&file_name))?;

        items.push(json!({
            "id": next_id,
            "name": mesh_name,
            "type": "MeshRef",
            "channels": {
                "meshFile": channel("string", json!(file_name)),
                "position": color([0.0, 0.0, 0.0]),
                "rotation": color([0.0, 0.0, 0.0]),
                "scale": color([1.0, 1.0, 1.0]),
                // Per-face `s` groups carry the flat/smooth split; this flag
                // says whether any triangle asks for smooth shading.
                "smoothShading": channel(
                    "bool",
                    json!(mesh.smooth.is_empty() || mesh.smooth.iter().any(|&s| s != 0)),
                ),
                "subdivisionLevel": channel("int", json!(0)),
                "material": channel("string", json!(material_name)),
            },
        }));
        next_id += 1;
        link_receivers.push(LinkReceiver {
            name: mesh_name.clone(),
            set: mesh.light_set,
        });

        push_material(
            &mut items,
            &mut links,
            &mut next_id,
            &mut osl_items,
            mesh.shader.as_ref(),
            settings,
            &mesh_name,
            &material_name,
            mesh.material_name.as_str(),
            &mut report,
        );
    }

    // Procedural SDF surfaces: tetopath's OslSdf, program 0 (the
    // Mandelbulb), 1 (the Menger sponge), 2 (the quaternion Julia set),
    // 3 (the Mandelbox), 4 (the quaternion Mandelbrot), 5 (the Sierpinski
    // tetrahedron), 6 (the Mandelbulb Julia), 7 (the Burning Ship), 8 (the
    // Mandelbar), 9 (the Celtic), 10 (the bicomplex Mandelbrot),
    // 11 (the Kleinian limit set), 12 (the Apollonian gasket) or 13 (the
    // Koch snowflake prism). Each
    // material tag
    // gets one Material item, shared by every SDF wearing it; an empty tag
    // is the scene's Default material.
    let mut sdf_materials: std::collections::BTreeMap<String, String> = Default::default();
    for (index, sdf) in settings.sdfs.iter().enumerate() {
        if let Err(e) = sdf.validate() {
            return Err(format!("SDF {}: {e}", sdf.name));
        }
        if let Some(problem) = &sdf.placement_problem {
            report.note(format!("SDF {}: {problem}; not rendered", sdf.name));
            continue;
        }
        if sdf.shader.as_ref().is_some_and(RenderShader::needs_uvs) {
            // tetopath gives an OSL SDF hit `u = v = 0`; it has no UV map,
            // so an image samples one texel instead of covering the surface.
            report.note(format!(
                "SDF {}: its material reads an image, but an SDF surface has no UVs; the image is not applied",
                sdf.name
            ));
        }
        let sdf_name = format!("sdf{index}");
        let tag = sdf.material.as_str();
        let material_name = match sdf_materials.get(tag) {
            Some(name) => name.clone(),
            None => {
                let name = format!("sdfMat{}", sdf_materials.len());
                push_material(
                    &mut items,
                    &mut links,
                    &mut next_id,
                    &mut osl_items,
                    sdf.shader.as_ref(),
                    settings,
                    &sdf_name,
                    &name,
                    tag,
                    &mut report,
                );
                sdf_materials.insert(tag.to_owned(), name.clone());
                name
            }
        };
        items.push(json!({
            "id": next_id,
            "name": sdf_name,
            "type": "OslSdf",
            "channels": {
                "program": channel("int", json!(sdf.program)),
                "boundsMin": color(sdf.bounds_min),
                "boundsMax": color(sdf.bounds_max),
                "epsilon": channel("float", json!(sdf.epsilon)),
                "maxSteps": channel("int", json!(sdf.max_steps)),
                "maxDistance": channel("float", json!(sdf.max_distance)),
                "stepScale": channel("float", json!(sdf.step_scale)),
                "power": channel("float", json!(sdf.power)),
                "iterations": channel("int", json!(sdf.iterations)),
                "center": color(sdf.center),
                "scale": channel("float", json!(sdf.scale)),
                "bailout": channel("float", json!(sdf.bailout)),
                "juliaC": color([sdf.julia_c[0], sdf.julia_c[1], sdf.julia_c[2]]),
                "juliaW": channel("float", json!(sdf.julia_c[3])),
                // The Koch prism (13) and the Koch surface (15) keep their
                // slab/shell half-thickness in the unused `julia_c[0]` slot.
                "halfThickness": channel("float", json!(sdf.julia_c[0])),
                // The Menger sponge's fold period rides the same slot for
                // program 1 (the catalogue's "fold offset").
                "foldOffset": channel("float", json!(sdf.julia_c[0])),
                "variant": channel("int", json!(sdf.variant)),
                "polyhedron": channel("int", json!(sdf.polyhedron)),
                // Program 17's surface kind (0 gyroid, 1 Schwarz P,
                // 2 Schwarz D); the periodic surface's frequency rides the
                // `power` channel and its shell half-thickness the
                // `halfThickness` channel above.
                "surfaceKind": channel("int", json!(sdf.surface)),
                // Program 18's planar set (0 Mandelbrot, 1 Burning Ship,
                // 2 Tricorn, 3 Celtic, 4 Buffalo); its slab half-thickness
                // rides the `halfThickness` channel above.
                "planarKind": channel("int", json!(sdf.planar_kind)),
                "foldScale": channel("float", json!(sdf.fold_scale)),
                "minRadius": channel("float", json!(sdf.min_radius)),
                "fixedRadius": channel("float", json!(sdf.fixed_radius)),
                "boxLimit": channel("float", json!(sdf.box_limit)),
                "boxRotationOn": channel("bool", json!(sdf.rotate)),
                "boxRotation": color(sdf.rotation_axis),
                "boxRotationAngle": channel("float", json!(sdf.rotation_angle)),
                "inversionRadius": channel("float", json!(sdf.inversion_radius)),
                "similarityScale": channel("float", json!(sdf.similarity_scale)),
                "warps": channel(
                    "string",
                    json!(operandi_core::sdf::warps_to_token(&sdf.warps))
                ),
                "material": channel("string", json!(material_name)),
            },
        }));
        next_id += 1;
        link_receivers.push(LinkReceiver {
            name: sdf_name,
            set: sdf.light_set,
        });
    }

    let mut uses_light_linking = false;
    if let Some(lights) = &settings.lights {
        for (index, light) in lights.iter().enumerate() {
            if let Some((item, linked)) =
                light_item(next_id, index, light, &mut report, &link_receivers)
            {
                uses_light_linking |= linked;
                items.push(item);
                next_id += 1;
            }
        }
        if settings.dome.iter().any(|v| *v > 0.0) {
            report.note("dome lights are not represented by tetopath".to_string());
        }
    } else {
        // The studio sun: `Settings` carries it when no scene lights exist.
        items.push(sun_item(
            next_id,
            settings.sun_direction,
            settings.sun_strength,
        ));
        next_id += 1;
    }

    let sky = sky_items(
        next_id,
        &settings.world,
        settings.world_lights_diffuse,
        &mut report,
    );
    next_id += sky.len() as u64;
    items.extend(sky);
    // `next_id` is not used again; keep the counter honest for future items.
    let _ = next_id;

    let max_depth = settings.rays.max_bounces.clamp(1, 8);
    // The three budgets map to tetopath's per-lobe depths. A depth is capped
    // by the total, as Cycles would never take more bounces than that.
    let depth = |d: u32| d.min(max_depth) as i64;
    let [diffuse, glossy, specular] = settings.rays.depths;
    // Maximum Radiance is the same indirect clamp: 0 turns it off.
    let gi_clamp = settings.rays.max_radiance.max(0.0);
    let gi_clamp_on = gi_clamp > 0.0;
    // W2: Cycles' Noise Threshold and tetopath's adaptiveStrength are both a
    // relative standard error of the pixel mean, so the Preview's threshold
    // is sent 1:1. 0 turns the gate off, and tetopath still validates the
    // strength, so an off gate keeps its own 0.33 default.
    let adaptive = settings.adaptive_threshold > 0.0;
    let adaptive_strength = if adaptive {
        settings.adaptive_threshold.clamp(f32::MIN_POSITIVE, 1.0)
    } else {
        0.33
    };
    items.push(json!({
        "id": 1_000_000,
        "name": "kernelSettings",
        "type": "KernelSettings",
        "channels": {
            "mode": channel("string", json!("PathTracer")),
            "maxDepth": channel("int", json!(max_depth)),
            "maxDiffuseDepth": channel("int", json!(depth(diffuse))),
            "maxGlossyDepth": channel("int", json!(depth(glossy))),
            "maxSpecularDepth": channel("int", json!(depth(specular))),
            "giClamp": channel("bool", json!(gi_clamp_on)),
            "giClampValue": channel(
                "float",
                json!(if gi_clamp_on { gi_clamp } else { 1.0 }),
            ),
            // 0 keeps the supervisor's own sample budget (Config.spp).
            "spp": channel("int", json!(0)),
            "resolution": channel("string", json!(format!("{width}x{height}"))),
            "pathTerminationPower": channel(
                "float",
                json!(settings.rays.path_termination_power.max(0.0)),
            ),
            "adaptive": channel("bool", json!(adaptive)),
            "adaptiveStrength": channel("float", json!(adaptive_strength)),
            "adaptiveMinSamples": channel(
                "int",
                json!(settings.rays.adaptive_min_samples),
            ),
            "rayConeFiltering": channel("bool", json!(settings.rays.ray_cone_filtering)),
        },
    }));
    // Light votes (design/43 §4 S1) and the firefly clamp: written only
    // when they leave tetopath's defaults (uniform sampling, 0.25
    // strength, updates on, clamp off), so a plain scene's packet is
    // unchanged. The strength is clamped into tetopath's (0, 1] so a
    // hand-edited scene cannot make the reader refuse the render.
    if settings.light_sampling.is_ai() {
        let strength = if settings.light_ai_update_strength.is_finite() {
            settings.light_ai_update_strength.clamp(0.01, 1.0)
        } else {
            0.25
        };
        let channels = &mut items.last_mut().expect("kernel settings")["channels"];
        channels["light.sampling"] =
            channel("string", json!(settings.light_sampling.tetopath_name()));
        channels["light.ai_update"] = channel("bool", json!(settings.light_ai_update));
        channels["light.ai_update_strength"] = channel("float", json!(strength));
    }
    if settings.clamp_firefly.is_finite() && settings.clamp_firefly > 0.0 {
        let channels = &mut items.last_mut().expect("kernel settings")["channels"];
        channels["clampFirefly"] =
            channel("float", json!(settings.clamp_firefly.clamp(0.0, 1000.0)));
    }

    if settings.transparent {
        report.note("transparent film has no alpha in tetopath yet".to_string());
    }
    if settings.region.is_some() {
        report.note("region rendering is not supported in v1".to_string());
    }
    // The plan says the packet reports these; keep that promise rather than
    // let a switched-on setting quietly do nothing on this engine.
    if settings.denoise {
        // Every method tetopath's Denoise layer accepts is forwarded as named:
        // "auto"/"oidn" use OIDN when it is compiled in and the bilateral
        // floor otherwise, "atrous" is the CPU oracle, and "metalfx" is the
        // opt-in temporal filter. tetopath never falls back silently: its
        // status line (OtStatus.denoise) names what actually ran.
        let method = match settings.denoise_method.as_str() {
            "metalfx" | "oidn" | "atrous" => settings.denoise_method.as_str(),
            _ => "auto",
        };
        let mut channels = json!({
            "method": channel("string", json!(method)),
        });
        // PFX-2: only non-default knobs are written, so default scenes keep
        // the old packet and tetopath's own defaults apply. Clamp to the
        // reader's ranges so a hand-built Settings cannot fail the build.
        if settings.denoise_strength.is_finite() {
            let strength = settings.denoise_strength.clamp(0.0, 1.0);
            if strength != 0.5 {
                channels["strength"] = channel("float", json!(strength));
            }
        }
        let quality = settings.denoise_quality.as_str();
        if matches!(quality, "balanced" | "high") {
            channels["quality"] = channel("string", json!(quality));
        }
        let device = settings.denoise_device.as_str();
        if matches!(device, "cpu" | "metal") {
            channels["device"] = channel("string", json!(device));
        }
        let guides = settings.denoise_guides.as_str();
        if matches!(guides, "on" | "off") {
            channels["guides"] = channel("string", json!(guides));
        }
        items.push(json!({
            "id": 1_000_100,
            "name": "denoise",
            "type": "Denoise",
            "channels": channels,
        }));
    } else if matches!(
        settings.denoise_method.as_str(),
        "metalfx" | "oidn" | "atrous"
    ) {
        report.note(format!(
            "{} denoise is off because Denoise is off",
            settings.denoise_method
        ));
    }
    // Tetopath-native post layers (the Render item's chromatic aberration
    // and vignette): applied in tetopath's post chain on beauty only.
    if settings.chroma_amount > 0.0 {
        items.push(json!({
            "id": 1_000_101,
            "name": "chromaAberration",
            "type": "ChromaAberration",
            "channels": {
                "amount": channel("float", json!(settings.chroma_amount.clamp(0.0, 1.0))),
                "mask": channel("float", json!(1.0)),
            },
        }));
    }
    if settings.vignette_strength > 0.0 {
        items.push(json!({
            "id": 1_000_102,
            "name": "vignette",
            "type": "Vignette",
            "channels": {
                "strength": channel("float", json!(settings.vignette_strength.clamp(0.0, 1.0))),
            },
        }));
    }
    // Tetopath Bloom/Glare (PF2/PF3), translated from the Render item's
    // Bloom/Glare rows: intensity is tetopath's normalized power (the
    // reader's cap is 1, so authoring above 100 % saturates there),
    // threshold is the post-exposure minBrightness floor, and the host's
    // single radius/length becomes the spread pair at tetopath's default
    // 1024:1 start:end ratio. Tints have no tetopath channel (the
    // spectral knobs are a rainbow shift, not a tint) and are not sent.
    if settings.bloom_enabled && settings.bloom_intensity > 0.0 {
        // PFX-6: explicit spread overrides replace the old Radius mapping;
        // 0 keeps the mapping for older scenes. The remaining tetopath knobs
        // are written only when they leave the reader defaults.
        let spread_end = if settings.bloom_spread_end > 0.0 && settings.bloom_spread_end.is_finite()
        {
            settings.bloom_spread_end
        } else {
            settings.bloom_radius.clamp(0.001, 1.0)
        };
        let spread_start =
            if settings.bloom_spread_start > 0.0 && settings.bloom_spread_start.is_finite() {
                settings.bloom_spread_start
            } else {
                spread_end / 1024.0
            };
        let mut channels = json!({
            "power": channel("float", json!(settings.bloom_intensity.clamp(0.0, 1.0))),
            "minBrightness": channel("float", json!(settings.bloom_threshold.clamp(0.0, 1.0e6))),
            "spreadStart": channel("float", json!(spread_start)),
            "spreadEnd": channel("float", json!(spread_end)),
        });
        if settings.bloom_spectral_intensity.is_finite() && settings.bloom_spectral_intensity != 0.0
        {
            channels["spectralIntensity"] = channel(
                "float",
                json!(settings.bloom_spectral_intensity.clamp(0.0, 1.0)),
            );
        }
        if settings.bloom_spectral_shift.is_finite() && settings.bloom_spectral_shift != 0.0 {
            channels["spectralShift"] = channel(
                "float",
                json!(settings.bloom_spectral_shift.clamp(-1.0e6, 1.0e6)),
            );
        }
        if !settings.bloom_scale_with_film_size {
            channels["scaleWithFilmSize"] = channel("bool", json!(false));
        }
        if settings.bloom_tint != [1.0; 3] {
            channels["tint"] = color(settings.bloom_tint.map(|c| c.clamp(0.0, 1.0e6)));
        }
        items.push(json!({
            "id": 1_000_108,
            "name": "bloom",
            "type": "Bloom",
            "channels": channels,
        }));
    }
    if settings.glare_enabled && settings.glare_intensity > 0.0 {
        let spread_end = if settings.glare_spread_end > 0.0 && settings.glare_spread_end.is_finite()
        {
            settings.glare_spread_end
        } else {
            settings.glare_length.clamp(0.005, 2.0)
        };
        let spread_start =
            if settings.glare_spread_start > 0.0 && settings.glare_spread_start.is_finite() {
                settings.glare_spread_start
            } else {
                spread_end / 1024.0
            };
        let mut channels = json!({
            "power": channel("float", json!(settings.glare_intensity.clamp(0.0, 1.0))),
            "minBrightness": channel("float", json!(settings.glare_threshold.clamp(0.0, 1.0e6))),
            "rayAmount": channel("int", json!(settings.glare_streaks.clamp(1, 64))),
            "angle": channel("float", json!(settings.glare_angle.clamp(-1.0e6, 1.0e6))),
            "spreadStart": channel("float", json!(spread_start)),
            "spreadEnd": channel("float", json!(spread_end)),
        });
        if settings.glare_angle_blur.is_finite() && settings.glare_angle_blur != 4.0 {
            channels["angleBlur"] =
                channel("float", json!(settings.glare_angle_blur.clamp(0.0, 180.0)));
        }
        if settings.glare_spectral_intensity.is_finite() && settings.glare_spectral_intensity != 0.0
        {
            channels["spectralIntensity"] = channel(
                "float",
                json!(settings.glare_spectral_intensity.clamp(0.0, 1.0)),
            );
        }
        if settings.glare_spectral_shift.is_finite() && settings.glare_spectral_shift != 0.0 {
            channels["spectralShift"] = channel(
                "float",
                json!(settings.glare_spectral_shift.clamp(-1.0e6, 1.0e6)),
            );
        }
        if !settings.glare_scale_with_film_size {
            channels["scaleWithFilmSize"] = channel("bool", json!(false));
        }
        if settings.glare_tint != [1.0; 3] {
            channels["tint"] = color(settings.glare_tint.map(|c| c.clamp(0.0, 1.0e6)));
        }
        items.push(json!({
            "id": 1_000_109,
            "name": "glare",
            "type": "Glare",
            "channels": channels,
        }));
    }
    // PFX-6: HotPixels and Clamp are tetopath layers already; both are
    // written only when enabled so a plain scene's packet is unchanged.
    if settings.hot_pixels {
        items.push(json!({
            "id": 1_000_111,
            "name": "hotPixels",
            "type": "HotPixels",
            "channels": {
                "threshold": channel(
                    "float",
                    json!(settings.hot_pixel_threshold.clamp(1.0e-6, 1.0e6)),
                ),
            },
        }));
    }
    if settings.clamp {
        items.push(json!({
            "id": 1_000_112,
            "name": "clamp",
            "type": "Clamp",
            "channels": {
                "max": channel("float", json!(settings.clamp_max.clamp(1.0e-6, 1.0e6))),
            },
        }));
    }
    if let Some(warp) = warp_rgb_item(settings) {
        items.push(warp);
    }
    // PFX-5: `.cube` LUT layer; off or amount 0 is omitted. An enabled
    // layer with a path is sent even if the file is missing so tetopath's
    // reader fails with its named error instead of silently disabling it.
    if settings.lut && settings.lut_amount > 0.0 && !settings.lut_file.trim().is_empty() {
        items.push(json!({
            "id": 1_000_114,
            "name": "lut",
            "type": "Lut",
            "channels": {
                "amount": channel("float", json!(settings.lut_amount.clamp(0.0, 1.0))),
                "file": channel("string", json!(settings.lut_file)),
            },
        }));
    }
    if let Some(fog) = fog_post_item(settings) {
        items.push(fog);
    }
    // Tetopath Lens Flare (PF4): strength is the normalized 0..1 energy
    // share, threshold the post-exposure minBrightness floor, and extent
    // the single length/spacing scalar. Written only when it is on and
    // adds light; tint has no channel (the primary takes the camera
    // aperture's shape and the source's colour).
    if settings.flare_enabled && settings.flare_strength > 0.0 {
        items.push(json!({
            "id": 1_000_110,
            "name": "lensFlare",
            "type": "LensFlare",
            "channels": {
                "strength": channel("float", json!(settings.flare_strength.clamp(0.0, 1.0))),
                "extent": channel("float", json!(settings.flare_extent.clamp(0.25, 4.0))),
                "minBrightness": channel(
                    "float",
                    json!(settings.flare_threshold.clamp(0.0, 1.0e6)),
                ),
            },
        }));
    }
    // Tetopath grading post (PC1/PC2): blur, sharpen, white balance and
    // curve, each written only when it leaves tetopath's exact identity.
    // Ranges mirror the reader caps; the scene's values were validated.
    if settings.blur_sigma.is_finite() && settings.blur_sigma > 0.0 {
        items.push(json!({
            "id": 1_000_104,
            "name": "blur",
            "type": "Blur",
            "channels": {
                "sigma": channel("float", json!(settings.blur_sigma.clamp(0.0, 64.0))),
                "maxRadius": channel("int", json!(settings.blur_max_radius.min(128))),
            },
        }));
    }
    if settings.sharpen_amount.is_finite() && settings.sharpen_amount > 0.0 {
        items.push(json!({
            "id": 1_000_105,
            "name": "sharpen",
            "type": "Sharpen",
            "channels": {
                "amount": channel("float", json!(settings.sharpen_amount.clamp(0.0, 1.0))),
                "sigma": channel("float", json!(settings.sharpen_sigma.clamp(0.01, 64.0))),
                "threshold": channel("float", json!(settings.sharpen_threshold.clamp(0.0, 1.0e6))),
            },
        }));
    }
    let white_balance_identity = if settings.white_balance_auto {
        settings.white_balance_strength == 0.0
    } else {
        settings.white_balance_color == [1.0; 3]
    };
    if !white_balance_identity {
        let mut channels = json!({
            "mode": channel("string", json!(if settings.white_balance_auto { "auto" } else { "manual" })),
        });
        if settings.white_balance_auto {
            channels["strength"] = channel(
                "float",
                json!(settings.white_balance_strength.clamp(0.0, 1.0)),
            );
        } else {
            channels["color"] = color(settings.white_balance_color.map(|c| c.clamp(0.001, 1000.0)));
        }
        items.push(json!({
            "id": 1_000_106,
            "name": "whiteBalance",
            "type": "WhiteBalance",
            "channels": channels,
        }));
    }
    let curve_identity = settings.curve_exposure == 0.0
        && settings.curve_contrast == 0.0
        && settings.curve_saturation == 1.0
        && settings.curve_rgb == [1.0; 3]
        && settings.curve_points.is_empty()
        && settings.curve_red.is_empty()
        && settings.curve_green.is_empty()
        && settings.curve_blue.is_empty()
        && settings.curve_hue.is_empty();
    if !curve_identity {
        let mut channels = json!({
            "exposure": channel("float", json!(settings.curve_exposure.clamp(-8.0, 8.0))),
            "contrast": channel("float", json!(settings.curve_contrast.clamp(-1.0, 1.0))),
            "saturation": channel("float", json!(settings.curve_saturation.clamp(0.0, 2.0))),
            "rgbCurve": color(settings.curve_rgb.map(|c| c.clamp(0.1, 10.0))),
        });
        // PFX-4: non-empty control-point lists become tetopath's
        // `"x,y x,y ..."` string channels; empty lists are omitted.
        for (name, points) in [
            ("points", &settings.curve_points),
            ("redPoints", &settings.curve_red),
            ("greenPoints", &settings.curve_green),
            ("bluePoints", &settings.curve_blue),
            ("huePoints", &settings.curve_hue),
        ] {
            if !points.is_empty() {
                channels[name] = channel("string", json!(points.format_text()));
            }
        }
        items.push(json!({
            "id": 1_000_107,
            "name": "curve",
            "type": "Curve",
            "channels": channels,
        }));
    }
    let aov_mask = aov_mask(settings, &mut report);
    if !settings.light_groups.is_empty() {
        report.note(
            "light group render passes are not produced on the tetopath path; a light's \
             group name still reaches its `group` channel"
                .to_string(),
        );
    }

    let json = json!({
        "format": "tetopath-scene",
        "version": 1,
        "items": items,
        "links": links,
    })
    .to_string();

    Ok(ScenePacket {
        json,
        base_dir: dir.to_path_buf(),
        camera_id: CAMERA_ID,
        aov_mask,
        uses_light_linking,
        report,
    })
}

/// The camera item's id. `live::Packet` also uses this convention.
pub const CAMERA_ID: u64 = 2;

/// Writes `mesh` as an OBJ in world space: per-corner UVs and normals when
/// the mesh has them, and a smoothing group per triangle.
pub fn write_obj(mesh: &RenderMesh, path: &Path) -> Result<(), String> {
    let positions = mesh.world_positions();
    let mut text = String::with_capacity(positions.len() * 40 + mesh.triangles.len() * 48);
    for p in &positions {
        let _ = writeln!(text, "v {} {} {}", p[0], p[1], p[2]);
    }
    // OBJ indices are 1-based, and `vt`/`vn` are written per triangle
    // corner so seams and hard edges survive untouched.
    let corner = mesh.uvs.len() == mesh.triangles.len() * 3;
    if corner {
        for uv in &mesh.uvs {
            let _ = writeln!(text, "vt {} {}", uv[0], uv[1]);
        }
    }
    let normals = mesh.normals.len() == mesh.triangles.len() * 3;
    if normals {
        for n in &mesh.normals {
            let n = transform_normal(mesh.transform, *n);
            let _ = writeln!(text, "vn {} {} {}", n[0], n[1], n[2]);
        }
    }
    let mut smooth = None;
    for (triangle, tri) in mesh.triangles.iter().enumerate() {
        let want_smooth = mesh.smooth.get(triangle).is_none_or(|&s| s != 0);
        if smooth != Some(want_smooth) {
            let _ = writeln!(text, "s {}", if want_smooth { "1" } else { "off" });
            smooth = Some(want_smooth);
        }
        match (corner, normals) {
            (true, true) => {
                // OBJ face fields are `v`, `v/vt`, `v//vn` or `v/vt/vn`;
                // `v/vt//vn` is not one of them and tetopath's loader
                // rejects it.
                let a = triangle * 3 + 1;
                let _ = writeln!(
                    text,
                    "f {}/{}/{} {}/{}/{} {}/{}/{}",
                    tri[0] + 1,
                    a,
                    a,
                    tri[1] + 1,
                    a + 1,
                    a + 1,
                    tri[2] + 1,
                    a + 2,
                    a + 2
                );
            }
            (true, false) => {
                let a = triangle * 3 + 1;
                let _ = writeln!(
                    text,
                    "f {}/{} {}/{} {}/{}",
                    tri[0] + 1,
                    a,
                    tri[1] + 1,
                    a + 1,
                    tri[2] + 1,
                    a + 2
                );
            }
            (false, true) => {
                let a = triangle * 3 + 1;
                let _ = writeln!(
                    text,
                    "f {}//{} {}//{} {}//{}",
                    tri[0] + 1,
                    a,
                    tri[1] + 1,
                    a + 1,
                    tri[2] + 1,
                    a + 2
                );
            }
            (false, false) => {
                let _ = writeln!(text, "f {} {} {}", tri[0] + 1, tri[1] + 1, tri[2] + 1);
            }
        }
    }
    fs::write(path, text).map_err(|e| format!("tetopath: cannot write {}: {e}", path.display()))
}

/// A normal goes to world space by the inverse transpose of the mesh
/// transform (the shading normals are in the mesh's own space).
fn transform_normal(transform: Option<[f32; 12]>, n: [f32; 3]) -> [f32; 3] {
    let Some(m) = transform else {
        return n;
    };
    let [a, b, c, _, d, e, f, _, g, h, i, _] = m;
    // Cofactor matrix = det * inverse-transpose.
    let cof = [
        e * i - f * h,
        f * g - d * i,
        d * h - e * g,
        c * h - b * i,
        a * i - c * g,
        b * g - a * h,
        b * f - c * e,
        c * d - a * f,
        a * e - b * d,
    ];
    let v = [
        cof[0] * n[0] + cof[1] * n[1] + cof[2] * n[2],
        cof[3] * n[0] + cof[4] * n[1] + cof[5] * n[2],
        cof[6] * n[0] + cof[7] * n[1] + cof[8] * n[2],
    ];
    let len = (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]).sqrt();
    if len > 0.0 && len.is_finite() {
        [v[0] / len, v[1] / len, v[2] / len]
    } else {
        n
    }
}

/// A translated texture input: the item to emit and the Material channel it
/// links into.
struct MaterialTexture {
    /// The tetopath item type (`TexImage`, `TexChecker` or `TexNoise`).
    kind: &'static str,
    /// The Material channel (`albedo`, `roughness`, `specular`, `bump` or
    /// `normal`).
    channel: &'static str,
    /// The texture item's channels.
    channels: Value,
}

/// A resolved see-through layer (a Transparent or Glass BSDF mixed over the
/// surface). tetopath has one transmission path, so the kind only decides the
/// index of refraction.
struct PlanSeeThrough {
    amount: f64,
    color: [f64; 3],
    ior: f32,
}

/// A shader op's constant value, or `None` when the node is anything else (a
/// texture, a pattern, a layer expression).
fn constant_op(shader: &RenderShader, node: i32) -> Option<[f32; 3]> {
    let op = shader.ops.get(usize::try_from(node).ok()?)?;
    (op.op == ShaderOp::CONST).then_some(op.value)
}

/// Cycles' Principled constants (and a plain image or procedural texture on
/// the three channels tetopath accepts a texture on) → tetopath `Material`
/// channels.
///
/// The second return value is the texture items to emit; the caller links
/// each to the Material item.
fn material_channels(
    shader: Option<&RenderShader>,
    settings: &Settings,
    owner: &str,
    report: &mut Report,
) -> (Value, Vec<MaterialTexture>) {
    let mut ch = Map::new();
    let Some(shader) = shader else {
        ch.insert("model".into(), channel("string", json!("Specular")));
        ch.insert("albedo".into(), color(f64s(settings.base_color)));
        ch.insert(
            "roughness".into(),
            channel("float", json!(settings.roughness)),
        );
        // Operandi's default Specular Ior Level is 0.5; tetopath reads
        // `specular` as dielectric F0, so convert the amount (0.5 → 0.04).
        ch.insert(
            "specular".into(),
            channel("float", json!(specular_reflectance(0.5))),
        );
        return (Value::Object(ch), Vec::new());
    };

    let constant =
        |input: Input, default: [f32; 3]| -> [f32; 3] { shader.constant(input).unwrap_or(default) };
    // -1 means "keep Cycles' default", which is not a refusal. Only a node
    // that is present and not a plain constant is outside what tetopath can
    // read on that channel.
    let report_missing = |input: Input, report: &mut Report| {
        let node = shader.inputs[input as usize];
        if node >= 0 && shader.constant(input).is_none() {
            report.note(format!(
                "material {owner}: {} is driven by a texture or node; tetopath uses the channel's constant",
                input.socket()
            ));
        }
    };

    let mut textures = Vec::new();
    let mut see_through: Option<PlanSeeThrough> = None;
    // An OSL surface replaces the Principled tree on this tag. The tree's
    // node graph, images and relief nodes are not what tetopath will read,
    // so reporting them as unsupported would be noise.
    if shader.osl.is_none() {
        // tetopath links texture nodes into albedo, roughness and specular
        // (material.cpp's port table), but its specular value is dielectric
        // F0, not Operandi's 0..1 amount, and its links have no remap. A
        // Checker or Noise texture carries only two zone amounts, so the
        // packet folds each zone through `specular_reflectance` itself and
        // the linked texture already reads as F0. An image texture cannot
        // be remapped that way; it keeps the constant F0 and is reported
        // below rather than drawing a wrong reflection.
        for (input, material_channel) in [
            (Input::BaseColor, "albedo"),
            (Input::Roughness, "roughness"),
        ] {
            if let Some((kind, channels)) = channel_texture(shader, input, owner, report) {
                textures.push(MaterialTexture {
                    kind,
                    channel: material_channel,
                    channels,
                });
            }
        }
        let specular_node = shader.inputs[Input::SpecularIorLevel as usize];
        if specular_node >= 0 && shader.constant(Input::SpecularIorLevel).is_none() {
            match procedural_texture(
                shader,
                specular_node,
                "Specular Ior Level",
                owner,
                report,
            ) {
                Translated::Found(kind, mut channels) => {
                    if fold_specular_zones(&mut channels, kind, owner, report) {
                        textures.push(MaterialTexture {
                            kind,
                            channel: "specular",
                            channels,
                        });
                    }
                }
                // The refusal already states its reason (a mix, a bias, a
                // locator tetopath cannot follow); the constant stays.
                Translated::Refused => {}
                Translated::NotOurs => report.note(format!(
                    "material {owner}: Specular Ior Level is driven by an image or node; tetopath's specular is F0 and its texture links cannot remap an amount, so the channel's constant F0 is used"
                )),
            }
        }
        for input in [
            Input::Metallic,
            Input::Ior,
            Input::SpecularTint,
            Input::TransmissionWeight,
            Input::EmissionColor,
            Input::EmissionStrength,
            Input::Alpha,
            Input::CoatWeight,
            Input::CoatRoughness,
            Input::CoatIor,
            Input::CoatTint,
            Input::SheenWeight,
            Input::SheenTint,
            Input::SheenRoughness,
            Input::DiffuseRoughness,
            Input::DispersionScale,
            Input::DispersionAbbe,
        ] {
            report_missing(input, report);
        }
        if shader.node_graph.is_some() && shader.tetograph.is_none() {
            report.note(format!(
                "material {owner}: node graphs are not supported; the surface's constants and mapped textures are used"
            ));
        }
        // Surface relief (G-07): tetopath takes a UV-mapped image on `bump`
        // or `normal`, with one height/scale channel. The folded bump height
        // carries its amplitude, which becomes `bumpHeight`.
        let coat = constant(Input::CoatWeight, [0.0; 3])[0];
        // G-03: the clear coat follows the base relief by Clearcoat Bump
        // (0..1). tetopath's coating maps are separate, so the same texture
        // is linked again with the scaled strength; at 0 the coat keeps its
        // own (flat) normal.
        let coat_bump = f64::from(shader.coat_bump).clamp(0.0, 1.0);
        if shader.bump >= 0
            && let Some((kind, channels, height)) = bump_texture(shader, owner, report)
        {
            ch.insert("bumpHeight".into(), channel("float", json!(height)));
            if coat > 0.0 && coat_bump > 0.0 {
                textures.push(MaterialTexture {
                    kind,
                    channel: "coatingBump",
                    channels: channels.clone(),
                });
                ch.insert(
                    "coatingBumpHeight".into(),
                    channel("float", json!(height * coat_bump)),
                );
            }
            textures.push(MaterialTexture {
                kind,
                channel: "bump",
                channels,
            });
        }
        if shader.normal_map >= 0
            && let Some((kind, channels)) = normal_texture(shader, owner, report)
        {
            ch.insert("normalScale".into(), channel("float", json!(1.0)));
            if coat > 0.0 && coat_bump > 0.0 {
                textures.push(MaterialTexture {
                    kind,
                    channel: "coatingNormal",
                    channels: channels.clone(),
                });
                ch.insert(
                    "coatingNormalScale".into(),
                    channel("float", json!(coat_bump)),
                );
            }
            textures.push(MaterialTexture {
                kind,
                channel: "normal",
                channels,
            });
        }
        if shader.displacement != -1 {
            match displacement_height(shader) {
                Displacement::Texture { node, distance } => {
                    match texture_node(shader, node, "Displacement", owner, report) {
                        Some(("TexImage", _)) => report.note(format!(
                            "material {owner}: image displacement through a procedural layer mix is not supported; use a single image, Checker or Noise height layer"
                        )),
                        Some((kind, mut channels)) => {
                            if fold_displacement_zones(&mut channels, owner, report) {
                                // tetopath bakes `(height − zero) × amount`
                                // into the mesh at plan time; each zone
                                // carries its folded height, so a zero of 0
                                // and the Displacement Distance as the amount
                                // give the same picture.
                                ch.insert(
                                    "displacementAmount".into(),
                                    channel("float", json!(distance)),
                                );
                                ch.insert(
                                    "displacementZero".into(),
                                    channel("float", json!(0.0)),
                                );
                                textures.push(MaterialTexture {
                                    kind,
                                    channel: "displacement",
                                    channels,
                                });
                            }
                        }
                        // Refused with its reason: the surface keeps its
                        // flat geometry.
                        None => {}
                    }
                }
                Displacement::Image { node, distance } => {
                    // The tree folds a scalar image height through LUMA,
                    // then clamp(., −1, 1) × distance. tetopath loads the
                    // displacement image before its plan-time bake and
                    // reads the image's red channel as the height, so a
                    // plain image (a Low/High remap or a gamma between it
                    // and the clamp is refused by `image_texture` with its
                    // reason) bakes like a procedural height. Image values
                    // lie in 0..1, so the clamp itself is a no-op here.
                    let mut image_node = node;
                    if let Some(op) = usize::try_from(image_node)
                        .ok()
                        .and_then(|i| shader.ops.get(i))
                        .filter(|o| o.op == ShaderOp::LUMA)
                    {
                        image_node = op.a;
                    }
                    if let Some(channels) =
                        image_texture(shader, image_node, "Displacement", owner, report)
                    {
                        report.note(format!(
                            "material {owner}: image displacement reads the image's red channel in tetopath (the tree reads its brightness); a greyscale height map is exact"
                        ));
                        ch.insert(
                            "displacementAmount".into(),
                            channel("float", json!(distance)),
                        );
                        ch.insert("displacementZero".into(), channel("float", json!(0.0)));
                        textures.push(MaterialTexture {
                            kind: "TexImage",
                            channel: "displacement",
                            channels,
                        });
                    }
                    // Refused with its reason: the surface keeps its flat
                    // geometry.
                }
                Displacement::Other => report.note(format!(
                    "material {owner}: displacement is driven by a layer stack, a constant or a node; tetopath takes one Checker, Noise or image height at full opacity, so the surface stays flat"
                )),
            }
        }
        // A see-through layer (a Transparent or Glass BSDF mixed over the
        // principled surface) maps to tetopath's transmission, which already
        // has a straight-through case (IOR 1) and glass with Beer tint. Only
        // a constant amount/colour can be carried; a node is reported.
        if shader.transparency_mode != 0 {
            let amount = constant_op(shader, shader.transparency_amount);
            let tint = constant_op(shader, shader.transparency_color);
            match (amount, tint) {
                (Some(amount), Some(tint)) => {
                    let glass = shader.transparency_mode == 2;
                    let ior = constant_op(shader, shader.refraction_ior)
                        .map_or(1.5, |v| v[0]);
                    let roughness = constant_op(shader, shader.refraction_roughness)
                        .map_or(0.0, |v| v[0]);
                    if glass && roughness > 0.0 {
                        report.note(format!(
                            "material {owner}: frosted glass renders smooth; tetopath's transmission has no roughness"
                        ));
                    }
                    see_through = Some(PlanSeeThrough {
                        amount: f64::from(amount[0]).clamp(0.0, 1.0),
                        color: f64s(tint),
                        // A Transparent BSDF passes straight through (IOR 1);
                        // the Glass BSDF bends by its own index.
                        ior: if glass { ior } else { 1.0 },
                    });
                }
                _ => report.note(format!(
                    "material {owner}: the see-through layer is driven by a node; tetopath uses its constant transmission instead"
                )),
            }
        }
        if shader.volume.is_some() {
            report.note(format!("material {owner}: volume beams are not supported"));
        }
    }

    let albedo = constant(Input::BaseColor, [0.8, 0.8, 0.8]);
    let metallic = constant(Input::Metallic, [0.0; 3])[0];
    let roughness = constant(Input::Roughness, [0.5; 3])[0];
    // Specular Ior Level is an amount; tetopath's `specular` is F0.
    let specular = specular_reflectance(f64::from(constant(Input::SpecularIorLevel, [0.5; 3])[0]));
    // Specular Tint colours that F0 (tetopath's `specularColor`).
    let specular_tint = constant(Input::SpecularTint, [1.0; 3]);
    let ior = constant(Input::Ior, [1.5; 3])[0];
    let transmission = constant(Input::TransmissionWeight, [0.0; 3])[0];
    let emission = constant(Input::EmissionColor, [0.0; 3]);
    // Q6: lamps only. tetopath has no separate light-sampling control, so
    // the conservative plan filter switches an emissive surface off; leaving
    // it on would light the scene through NEE, which is what lamps-only
    // rules out (the helper render keeps only direct light). Reported, not
    // silently changed.
    let mut emission_strength = constant(Input::EmissionStrength, [1.0; 3])[0];
    if settings.lamps_only && emission_strength > 0.0 {
        report.note(format!(
            "material {owner}: Lamps Only switches this emissive surface off; tetopath has no separate light-sampling control"
        ));
        emission_strength = 0.0;
    }
    let opacity = constant(Input::Alpha, [1.0; 3])[0];
    let coat = constant(Input::CoatWeight, [0.0; 3])[0];
    let coat_roughness = constant(Input::CoatRoughness, [0.1; 3])[0];
    let coat_ior = constant(Input::CoatIor, [1.5; 3])[0];
    let coat_tint = constant(Input::CoatTint, [1.0; 3]);
    let sheen = constant(Input::SheenWeight, [0.0; 3])[0];
    let sheen_roughness = constant(Input::SheenRoughness, [0.5; 3])[0];
    let sheen_tint = constant(Input::SheenTint, [1.0; 3]);
    let diffuse_roughness = constant(Input::DiffuseRoughness, [0.0; 3])[0];
    let dispersion_scale = constant(Input::DispersionScale, [0.0; 3])[0];
    let dispersion_abbe = constant(Input::DispersionAbbe, [20.0; 3])[0];

    // tetopath's coat is an untilted clear dielectric: a tint has no channel,
    // and it clamps the IOR to 1..4 rather than failing.
    if coat > 0.0 && coat_tint != [1.0; 3] {
        report.note(format!(
            "material {owner}: Coat Tint has no channel in tetopath; the coat stays clear"
        ));
    }
    let coat_ior_raw = f64::from(coat_ior);
    let coat_ior = coat_ior_raw.clamp(1.0, 4.0);
    if coat_ior != coat_ior_raw {
        report.note(format!(
            "material {owner}: Coat IOR {coat_ior_raw} is outside tetopath's 1..4; {coat_ior} is used"
        ));
    }
    if diffuse_roughness > 0.0 {
        // Cycles' Diffuse Roughness is the Oren-Nayar lobe's own roughness.
        // tetopath has the matching pair of channels: `diffuseModel` selects
        // the lobe and `diffuseRoughness` carries its sigma, so the glossy
        // roughness stays untouched.
        ch.insert("diffuseModel".into(), channel("string", json!("OrenNayar")));
        ch.insert(
            "diffuseRoughness".into(),
            channel("float", json!(diffuse_roughness)),
        );
    }

    // tetopath's Specular model mixes a metal lobe into the dielectric one by
    // `metalness` (MaterialX's blend), so a half-metal surface keeps its
    // albedo tint and partial diffuse instead of snapping to one model.
    let model = "Specular";
    let mut metalness = metallic;
    // The see-through layer replaces the base transmission: tetopath mixes
    // its transmissive path over the surface by this weight (and scales the
    // diffuse lobe by the rest), which is what the Transparent/Glass BSDF
    // mix does in Cycles.
    let mut transmission = transmission;
    let mut transmission_color = None;
    let mut ior = ior;
    if let Some(see) = &see_through {
        if metallic > 0.0 {
            report.note(format!(
                "material {owner}: metallic and a see-through layer cannot both drive tetopath's surface; the metal stays opaque"
            ));
            metalness = metallic;
        } else if see.amount > 0.0 {
            transmission = see.amount as f32;
            transmission_color = Some(see.color);
            ior = see.ior;
        }
    }
    ch.insert("model".into(), channel("string", json!(model)));
    ch.insert("metalness".into(), channel("float", json!(metalness)));
    ch.insert("albedo".into(), color(f64s(albedo)));
    ch.insert("roughness".into(), channel("float", json!(roughness)));
    ch.insert("specular".into(), channel("float", json!(specular)));
    ch.insert("specularColor".into(), color(f64s(specular_tint)));
    ch.insert("ior".into(), channel("float", json!(ior)));
    ch.insert("transmission".into(), channel("float", json!(transmission)));
    if let Some(tint) = transmission_color {
        ch.insert("transmissionColor".into(), color(tint));
    }
    ch.insert("emissionColor".into(), color(f64s(emission)));
    ch.insert(
        "emissionWeight".into(),
        channel("float", json!(emission_strength)),
    );
    ch.insert("opacity".into(), channel("float", json!(opacity)));
    ch.insert("coat".into(), channel("float", json!(coat)));
    ch.insert(
        "coatRoughness".into(),
        channel("float", json!(coat_roughness)),
    );
    // The same quantity on both sides; tetopath clamps to 1..4 (reported
    // above when that changed the value).
    ch.insert("coatIor".into(), channel("float", json!(coat_ior)));
    ch.insert("sheen".into(), channel("float", json!(sheen)));
    ch.insert(
        "sheenRoughness".into(),
        channel("float", json!(sheen_roughness)),
    );
    // Both sides tint the sheen lobe with this colour (white by default).
    ch.insert("sheenColor".into(), color(f64s(sheen_tint)));
    // OpenPBR coat_darkening → tetopath's coatDarkening: both are the
    // linear fraction the coat attenuates the base, and both match Cycles
    // (which always darkens) at 1. Cycles has no "off", so anything below 1
    // renders darker in tetopath than in Cycles; the value is sent as-is.
    ch.insert(
        "coatDarkening".into(),
        channel("float", json!(f64::from(shader.coat_darkening))),
    );
    if dispersion_scale > 0.0 {
        // Cycles' two Principled dispersion sockets are OpenPBR's own inputs
        // (OPM-Q02); tetopath resolves the same Abbe number and scale to a
        // Cauchy pair at plan time.
        ch.insert("dispersionMode".into(), channel("string", json!("Abbe")));
        ch.insert(
            "dispersion".into(),
            channel(
                "float",
                json!(f64::from(dispersion_abbe).clamp(1.0, 1000.0)),
            ),
        );
        ch.insert(
            "dispersionScale".into(),
            channel("float", json!(f64::from(dispersion_scale).clamp(0.0, 10.0))),
        );
    }
    if shader.rounded_edge > 0.0 {
        // tetopath's round edges are the same metres Operandi stores for the
        // Cycles Bevel normal; the roundness row picks the profile (0 a
        // chamfer, 1 a full round), which Cycles cannot show.
        ch.insert(
            "roundEdges".into(),
            channel("float", json!(f64::from(shader.rounded_edge))),
        );
        ch.insert(
            "roundEdgesRoundness".into(),
            channel(
                "float",
                json!(f64::from(shader.rounded_edge_roundness).clamp(0.0, 1.0)),
            ),
        );
    }
    (Value::Object(ch), textures)
}

/// What a texture input translated to.
enum Translated {
    /// A tetopath item type and its channels.
    Found(&'static str, Value),
    /// Recognised, but outside what tetopath can draw; the reason is in the
    /// report and the channel keeps its constant.
    Refused,
    /// Not a texture this code knows; let the image path look at it.
    NotOurs,
}

/// One of the three texture channels a `Material` accepts → the item to emit.
///
/// A procedural is tried first because its shape is also a `MIX` (the
/// image path would otherwise report it as an unsupported mix node).
fn channel_texture(
    shader: &RenderShader,
    input: Input,
    owner: &str,
    report: &mut Report,
) -> Option<(&'static str, Value)> {
    texture_node(
        shader,
        shader.inputs[input as usize],
        input.socket(),
        owner,
        report,
    )
}

/// A texture item for the node at `node`, used by the three colour/scalar
/// channels and by the relief channels. `label` names the input in reports.
fn texture_node(
    shader: &RenderShader,
    node: i32,
    label: &str,
    owner: &str,
    report: &mut Report,
) -> Option<(&'static str, Value)> {
    match procedural_texture(shader, node, label, owner, report) {
        Translated::Found(kind, channels) => Some((kind, channels)),
        Translated::Refused => None,
        Translated::NotOurs => {
            image_texture(shader, node, label, owner, report).map(|channels| ("TexImage", channels))
        }
    }
}

/// A procedural texture layer → one `TexChecker` or `TexNoise` item.
///
/// The shader tree folds a procedural layer into
/// `MIX(Blend, t, zone1, zone2)` with `t` a `PATTERN` (possibly under one
/// Bias/Gain), and the pattern reads a Solid locator's coordinates. tetopath
/// has object-space Checker and value-noise textures, so the two shapes map;
/// everything else (any other pattern, Bias/Gain, zone colours driven by
/// nodes, a projection that is not the locator) is reported and the channel
/// keeps its constant.
fn procedural_texture(
    shader: &RenderShader,
    node: i32,
    label: &str,
    owner: &str,
    report: &mut Report,
) -> Translated {
    if node < 0 {
        return Translated::NotOurs;
    }
    let op_at = |index: i32| usize::try_from(index).ok().and_then(|i| shader.ops.get(i));
    let Some(mix) = op_at(node) else {
        return Translated::NotOurs;
    };
    if mix.op != ShaderOp::MIX || mix.mode != Mix::Blend.cycles_code() {
        return Translated::NotOurs;
    }
    let Some(fac) = op_at(mix.fac) else {
        return Translated::NotOurs;
    };
    let (pattern, bias_gain) = match fac.op {
        ShaderOp::PATTERN => (fac, false),
        ShaderOp::BIAS_GAIN => {
            let Some(pattern) = op_at(fac.a) else {
                return Translated::NotOurs;
            };
            if pattern.op != ShaderOp::PATTERN {
                return Translated::NotOurs;
            }
            (pattern, true)
        }
        _ => {
            // A procedural at less than full opacity (or behind a mask or
            // another blend) arrives as a `MIX` whose factor is that cover,
            // not the pattern. tetopath links a texture straight into the
            // channel, so say what to change instead of "a mix node".
            if has_pattern(mix, &shader.ops, 4) {
                report.note(format!(
                    "material {owner}: {} blends a procedural layer at less than full opacity (or through a mask); tetopath links a texture straight into the channel, so set the layer to 100 % and remove masks",
                    label
                ));
                return Translated::Refused;
            }
            return Translated::NotOurs;
        }
    };

    // From here the input is a procedural texture: anything that does not
    // map is stated, never approximated.
    let constant = |index: i32| -> Option<[f32; 3]> {
        let op = op_at(index)?;
        (op.op == ShaderOp::CONST).then_some(op.value)
    };
    let (Some(zone1), Some(zone2)) = (constant(mix.a), constant(mix.b)) else {
        report.note(format!(
            "material {owner}: {} mixes a procedural pattern with images or node-driven inputs; tetopath links one two-colour Checker/Noise texture straight into the channel, so give the layer two constant zone colours",
            label
        ));
        return Translated::Refused;
    };
    if bias_gain {
        report.note(format!(
            "material {owner}: {} has a Bias or Gain other than 50 %; tetopath's textures have neither, so set both to 50 %",
            label
        ));
        return Translated::Refused;
    }
    let Some(locator) = op_at(pattern.a) else {
        report.note(format!(
            "material {owner}: {} reads a missing texture locator",
            label
        ));
        return Translated::Refused;
    };
    if locator.op != ShaderOp::LOCATOR {
        report.note(format!(
            "material {owner}: {} projects through a node chain tetopath cannot follow; it draws Checker and Noise in a Solid locator's space",
            label
        ));
        return Translated::Refused;
    }
    let Some(transform) = texture_transform(locator.xform) else {
        report.note(format!(
            "material {owner}: {}'s locator transform cannot be written as tetopath's scale → rotate → offset (a non-uniform Size applied after rotation, a mirror, or a 90° rotation); tetopath's texture transforms cannot express it",
            label
        ));
        return Translated::Refused;
    };
    let params = pattern.xform;
    match pattern.mode {
        0 => checker_texture(transform, params, zone1, zone2, owner, label, report),
        3 => noise_texture(transform, params, zone1, zone2, owner, label, report),
        _ => {
            report.note(format!(
                "material {owner}: {} uses a procedural type tetopath has no texture for; it draws Checker and Noise only",
                label
            ));
            Translated::Refused
        }
    }
}

/// Whether a shader node's chain contains a procedural `PATTERN`, looking a
/// few `MIX`/`BIAS_GAIN` levels down so a masked or partly transparent layer
/// is recognised (and reported as such) instead of as a plain mix node.
fn has_pattern(op: &ShaderOp, ops: &[ShaderOp], depth: u32) -> bool {
    if depth == 0 {
        return false;
    }
    let child = |i: i32| {
        usize::try_from(i)
            .ok()
            .and_then(|i| ops.get(i))
            .is_some_and(|o| has_pattern(o, ops, depth - 1))
    };
    match op.op {
        ShaderOp::PATTERN => true,
        ShaderOp::BIAS_GAIN => child(op.a),
        ShaderOp::MIX => child(op.fac) || child(op.a) || child(op.b),
        _ => false,
    }
}

/// Whether a shader node's chain contains an image lookup, looking a few
/// `MIX` levels down so a masked or partly transparent image layer is
/// recognised (and reported as such) instead of as a plain mix node.
fn has_image(op: &ShaderOp, ops: &[ShaderOp], depth: u32) -> bool {
    if depth == 0 {
        return false;
    }
    let child = |i: i32| {
        usize::try_from(i)
            .ok()
            .and_then(|i| ops.get(i))
            .is_some_and(|o| has_image(o, ops, depth - 1))
    };
    match op.op {
        ShaderOp::IMAGE_COLOR | ShaderOp::IMAGE_ALPHA => true,
        ShaderOp::MIX => child(op.fac) || child(op.a) || child(op.b),
        _ => false,
    }
}

/// A two-zone Checker layer → `TexChecker`.
///
/// tetopath's checker is a hard-edged 3D parity of the scaled point, so a
/// Transition Width has no equivalent, and a Square checker (which ignores
/// its locator's Z axis) must have that axis pinned inside one cell and not
/// be rotated off Z. tetopath's even cells take `colorA`, which is Operandi's
/// zone 2 (its `t` is 1 there), hence the swap.
fn checker_texture(
    transform: TextureTransform,
    params: [f32; 12],
    zone1: [f32; 3],
    zone2: [f32; 3],
    owner: &str,
    label: &str,
    report: &mut Report,
) -> Translated {
    let (kind, axis, transition) = (
        params[0].round() as u32,
        params[1].round() as u32,
        params[2],
    );
    if transition > 0.0 {
        report.note(format!(
            "material {owner}: {} has a Checker Transition Width; tetopath's checker is hard-edged, so set it to 0",
            label
        ));
        return Translated::Refused;
    }
    let (mut scale, mut offset) = (transform.scale, transform.offset);
    // Operandi's checker halves each coordinate before taking the parity
    // (`soft_parity` uses `2x`), so its cells are 0.5 locator units; tetopath
    // takes the parity of the scaled point itself. Doubling the whole locator
    // coordinate (scale and offset) gives tetopath exactly `2·(locator point)`.
    for (s, o) in scale.iter_mut().zip(offset.iter_mut()) {
        *s *= 2.0;
        *o *= 2.0;
    }
    match kind {
        // Square reads the plane perpendicular to the locator's axis and
        // ignores the third coordinate.
        0 => {
            if axis != 2 {
                report.note(format!(
                    "material {owner}: {} is a Square checker off the locator's Z axis; tetopath's checker reads all three axes (use a Cube checker or the Z axis)",
                    label
                ));
                return Translated::Refused;
            }
            if transform.rotation[0].abs() > 1e-4 || transform.rotation[1].abs() > 1e-4 {
                report.note(format!(
                    "material {owner}: {} is a Square checker rotated off the Z axis; tetopath's checker is a 3D pattern (use a Cube checker or remove the X/Y rotation)",
                    label
                ));
                return Translated::Refused;
            }
            // Keep the ignored axis inside one cell so tetopath's 3D parity
            // only sees the two axes the square checker reads.
            scale[2] = 0.0;
            offset[2] = 0.5;
        }
        1 => {}
        _ => {
            report.note(format!(
                "material {owner}: {} uses a checker shape tetopath cannot draw",
                label
            ));
            return Translated::Refused;
        }
    }
    let channels = json!({
        "colorA": color(f64s(zone2)),
        "colorB": color(f64s(zone1)),
        "scale": vec3(glam::DVec3::from(scale)),
        "offset": vec3(glam::DVec3::from(offset)),
        "rotation": vec3(glam::DVec3::new(
            transform.rotation[0],
            transform.rotation[1],
            transform.rotation[2],
        )),
        "projection": channel("string", json!("Object")),
    });
    Translated::Found("TexChecker", channels)
}

/// A two-zone Noise layer → `TexNoise` (tetopath's Value family).
///
/// tetopath's Value noise is its own quintic value/fBm field with octaves,
/// Lacunarity and Gain, so scale and octaves carry over but the pattern is
/// not Cycles' noise value for value; that is stated in the report. Smooth
/// Tops, Flow and Turbulence have no equivalent.
fn noise_texture(
    transform: TextureTransform,
    params: [f32; 12],
    zone1: [f32; 3],
    zone2: [f32; 3],
    owner: &str,
    label: &str,
    report: &mut Report,
) -> Translated {
    let kind = params[0].round() as u32;
    if kind == 2 {
        report.note(format!(
            "material {owner}: {} is a Turbulence noise; tetopath has no turbulence texture (Fractal and Simple draw as its value noise)",
            label
        ));
        return Translated::Refused;
    }
    if kind > 2 {
        report.note(format!(
            "material {owner}: {} uses a noise type tetopath cannot draw",
            label
        ));
        return Translated::Refused;
    }
    if params[5] > 0.0 {
        report.note(format!(
            "material {owner}: {} has Smooth Tops; tetopath's value noise has no equivalent (set it to 0)",
            label
        ));
        return Translated::Refused;
    }
    if params[6] != 0.0 || params[7] != 0.0 {
        report.note(format!(
            "material {owner}: {} has Flow; tetopath's value noise has no equivalent (turn Flow off)",
            label
        ));
        return Translated::Refused;
    }
    let octaves = (params[2].round() as i64).clamp(1, 8);
    let lacunarity = f64::from(params[3]);
    let gain = f64::from(params[4]);
    if lacunarity <= 0.0 || !lacunarity.is_finite() || !(0.0..=1.0).contains(&gain) {
        report.note(format!(
            "material {owner}: {} has an octave ratio or gain outside tetopath's range",
            label
        ));
        return Translated::Refused;
    }
    report.note(format!(
        "material {owner}: {} noise draws with tetopath's value noise (same scale and octaves; not Cycles' pattern)",
        label
    ));
    let channels = json!({
        "noiseType": channel("string", json!("Value")),
        "octaves": channel("int", json!(octaves)),
        "lacunarity": channel("float", json!(lacunarity)),
        "gain": channel("float", json!(gain)),
        "seed": channel("int", json!(0)),
        "colorA": color(f64s(zone1)),
        "colorB": color(f64s(zone2)),
        "scale": vec3(glam::DVec3::from(transform.scale)),
        "offset": vec3(glam::DVec3::from(transform.offset)),
        "rotation": vec3(glam::DVec3::new(
            transform.rotation[0],
            transform.rotation[1],
            transform.rotation[2],
        )),
        "projection": channel("string", json!("Object")),
    });
    Translated::Found("TexNoise", channels)
}

/// A texture locator's world → locator matrix as tetopath's
/// scale → rotate (XYZ) → offset channels.
///
/// The matrix must be a rotation times a diagonal *in that order*; a locator
/// whose non-uniform Size is applied after its rotation arrives as a
/// diagonal times a rotation, which this form cannot express.
struct TextureTransform {
    scale: [f64; 3],
    offset: [f64; 3],
    /// Euler XYZ in degrees, as tetopath's `rotation` channel reads it.
    rotation: [f64; 3],
}

fn texture_transform(m: [f32; 12]) -> Option<TextureTransform> {
    let column = |j: usize| glam::DVec3::new(m[j] as f64, m[4 + j] as f64, m[8 + j] as f64);
    let mut scale = [0.0; 3];
    let mut axes = [glam::DVec3::ZERO; 3];
    for j in 0..3 {
        let column = column(j);
        let len = column.length();
        if len <= 1e-9 || !len.is_finite() {
            return None;
        }
        scale[j] = len;
        axes[j] = column / len;
    }
    // tetopath draws `Rz·Ry·Rx·(p·scale) + offset`; a right-handed,
    // orthogonal set of columns is a rotation times a scale.
    let orthogonal = axes[0].dot(axes[1]).abs() < 1e-4
        && axes[1].dot(axes[2]).abs() < 1e-4
        && axes[2].dot(axes[0]).abs() < 1e-4;
    let det = axes[0].dot(axes[1].cross(axes[2]));
    if !orthogonal || det <= 0.0 {
        return None;
    }
    // R's column j is axis j; its row 2 (the `beta` row) is the axes' third
    // components.
    let r = |row: usize, column: usize| axes[column][row];
    let beta = (-r(2, 0)).clamp(-1.0, 1.0).asin();
    if beta.cos().abs() < 1e-6 {
        return None;
    }
    let alpha = r(2, 1).atan2(r(2, 2));
    let gamma = r(1, 0).atan2(r(0, 0));
    Some(TextureTransform {
        scale,
        offset: [m[3] as f64, m[7] as f64, m[11] as f64],
        rotation: [alpha.to_degrees(), beta.to_degrees(), gamma.to_degrees()],
    })
}

/// A plain image lookup that tetopath can reproduce as one `TexImage`.
///
/// Supported chains are the common ones:
///
/// - the mesh UVs directly (`image_vectors == -1`), and
/// - a UV Map node (scale + rotation) with an optional Tiling node whose two
///   axes use the same mode.
///
/// tetopath flips V on OBJ intake and samples from the top-left, so the UV
/// transform is converted to that frame (negated turn plus an offset); see
/// the transform comment below.
///
/// Anything else (generated/object coordinates, mixes, ramps, channel picks)
/// is reported and left at the channel's constant: a wrong texture is worse
/// than a stated omission.
fn image_texture(
    shader: &RenderShader,
    node: i32,
    label: &str,
    owner: &str,
    report: &mut Report,
) -> Option<Value> {
    let mut node = node;
    if node < 0 {
        return None;
    }
    // A texture layer at full opacity over a plain constant compiles to
    // `MIX(fac: image alpha, a: const, b: image)`; with an opaque image the
    // result is the image alone. Look through that one shape and say that
    // the per-texel coverage is not blended.
    let mut alpha_coverage = false;
    if let Some(op) = shader.ops.get(node as usize)
        && op.op == ShaderOp::MIX
        && op.mode == Mix::Blend.cycles_code()
    {
        let (image_op, alpha_op, base_op) = (
            shader.ops.get(op.b as usize),
            shader.ops.get(op.fac as usize),
            shader.ops.get(op.a as usize),
        );
        if let (Some(image_op), Some(alpha_op), Some(base_op)) = (image_op, alpha_op, base_op)
            && image_op.op == ShaderOp::IMAGE_COLOR
            && alpha_op.op == ShaderOp::IMAGE_ALPHA
            && alpha_op.image == image_op.image
            && base_op.op == ShaderOp::CONST
        {
            node = op.b;
            alpha_coverage = true;
        }
    }
    if alpha_coverage {
        // tetopath has no per-texel coverage on a Material channel: it draws
        // the image's colour everywhere, including where Cycles would show
        // the constant below through a transparent pixel.
        report.note(format!(
            "material {owner}: {} blends an image over the channel's constant by its alpha; tetopath draws the image's colour across the surface",
            label
        ));
    }
    let Some(op) = shader.ops.get(node as usize) else {
        report.note(format!(
            "material {owner}: {} reads a missing shader node",
            label
        ));
        return None;
    };
    if op.op == ShaderOp::CONST {
        return None;
    }
    // An image layer below 100 % opacity (or behind a mask) arrives as a
    // `MIX` above the image; tetopath links one texture straight into the
    // channel, so name the opacity instead of the mix node.
    if op.op == ShaderOp::MIX && has_image(op, &shader.ops, 4) {
        report.note(format!(
            "material {owner}: {} blends an image layer at less than full opacity (or through a mask); tetopath links a texture straight into the channel, so set the layer to 100 % and remove masks",
            label
        ));
        return None;
    }
    let unsupported_node = |report: &mut Report| {
        let what = match op.op {
            ShaderOp::IMAGE_ALPHA => "an image's alpha",
            ShaderOp::MIX => "a mix node",
            ShaderOp::GAMMA => "a gamma node",
            ShaderOp::LUMA => "a luminance node",
            ShaderOp::CHANNEL => "a channel node",
            ShaderOp::TILE => "a tiling node",
            ShaderOp::UV => "a UV map",
            ShaderOp::PATTERN => "a procedural pattern",
            ShaderOp::LOCATOR => "a texture locator (object/world coordinates)",
            ShaderOp::PLANAR => "a planar projection",
            _ => "a node",
        };
        report.note(format!(
            "material {owner}: {} is driven by {what}; tetopath uses a plain image texture here",
            label
        ));
    };
    if op.op != ShaderOp::IMAGE_COLOR {
        unsupported_node(report);
        return None;
    }
    let Some(image) = usize::try_from(op.image)
        .ok()
        .filter(|&i| i < shader.images.len())
    else {
        report.note(format!("material {owner}: {} reads a missing image", label));
        return None;
    };
    let path = &shader.images[image];
    if !tetopath_reads(path) {
        report.note(format!(
            "material {owner}: {} uses {path}, an image format tetopath cannot load (PNG, JPEG, TGA, PPM, HDR)",
            label
        ));
        return None;
    }

    // The image's extension decides the wrap; tetopath has Repeat and Clamp.
    let mut wrap = match shader.image_extensions.get(image).copied().unwrap_or(0) {
        0 => "Repeat",
        1 => "Clamp",
        _ => {
            report.note(format!(
                "material {owner}: {} tiles its image with a mode tetopath cannot represent (Repeat and Edge only)",
                label
            ));
            return None;
        }
    };

    // tetopath flips V on OBJ intake (its sampler uses a top-left image
    // origin) while Cycles samples with V up. So Cycles' lookup
    // `p' = R(θ) · (p · s)` has to become `R(-θ) · (q · s) + o` in
    // tetopath's flipped `q = (u, 1 - v)` space, where
    // `o = (s_v·sin(-θ), 1 - s_v·cos(-θ), 0)`.
    // Without the offset a V scale ≠ 1 or a rotation mirrors/shifts the
    // picture against Cycles.
    let mut scale = glam::DVec3::new(1.0, 1.0, 1.0);
    let mut rotation_z = 0.0f64;
    let vector = shader.image_vectors.get(image).copied().unwrap_or(-1);
    if vector >= 0 {
        // The lookup chain is either the mesh UVs (no vector) or a UV Map,
        // possibly under one Tiling node. Anything else is stated: an
        // image on the wrong coordinates is worse than a constant.
        let refuse_vector = |report: &mut Report| {
            report.note(format!(
                "material {owner}: {} reads an image through a node chain tetopath cannot follow; it maps mesh UVs or a UV Map's scale/rotation only",
                label
            ));
        };
        let Some(vector_op) = shader.ops.get(vector as usize) else {
            refuse_vector(report);
            return None;
        };
        // A UV Map node may sit under one Tiling node; both axes then have
        // to use the same wrap, which is all tetopath stores.
        let (uv, tiling) = match vector_op.op {
            ShaderOp::UV => (vector_op, None),
            ShaderOp::TILE => {
                let Some(base) = shader.ops.get(vector_op.a as usize) else {
                    refuse_vector(report);
                    return None;
                };
                if base.op != ShaderOp::UV {
                    refuse_vector(report);
                    return None;
                }
                (base, Some(vector_op.mode))
            }
            _ => {
                refuse_vector(report);
                return None;
            }
        };
        scale = glam::DVec3::new(f64::from(uv.value[0]), f64::from(uv.value[1]), 1.0);
        // Cycles stores the UV rotation in radians; tetopath's is degrees,
        // and the V flip turns the lookup the other way.
        rotation_z = -f64::from(uv.value[2]);
        if let Some(mode) = tiling {
            let horizontal = mode & 3;
            let vertical = (mode >> 2) & 3;
            if horizontal != vertical {
                report.note(format!(
                    "material {owner}: {} tiles its image differently per axis; tetopath has one wrap mode",
                    label
                ));
                return None;
            }
            wrap = match horizontal {
                0 => "Repeat",
                1 => "Clamp",
                _ => {
                    report.note(format!(
                        "material {owner}: {} uses a tiling mode tetopath cannot represent (Repeat and Edge only)",
                        label
                    ));
                    return None;
                }
            };
        }
    }

    // Cycles stores a raw image (a roughness map, a height) as plain data;
    // colour inputs are sRGB. tetopath decodes at sample time, so the flag
    // travels with the node.
    let color_space = match shader.image_raw.get(image).copied().unwrap_or(0) {
        0 => "sRGB",
        _ => "Linear",
    };
    let offset = glam::DVec3::new(
        scale.y * rotation_z.sin(),
        1.0 - scale.y * rotation_z.cos(),
        0.0,
    );
    // tetopath's sampler is bilinear whatever the scene asked for; say so
    // when Cycles was set to nearest or bicubic rather than pretend.
    if shader.image_filters.get(image).copied().unwrap_or(1) != 1 {
        report.note(format!(
            "material {owner}: {} reads an image with a non-bilinear filter; tetopath always filters bilinearly",
            label
        ));
    }
    Some(json!({
        "file": channel("string", json!(path)),
        "wrap": channel("string", json!(wrap)),
        "colorSpace": channel("string", json!(color_space)),
        "scale": vec3(scale),
        "offset": vec3(offset),
        "rotation": vec3(glam::DVec3::new(0.0, 0.0, rotation_z.to_degrees())),
        "projection": channel("string", json!("UV")),
    }))
}

/// The Bump layer's height as one texture plus its height scale.
///
/// Operandi's folded bump is `height × Bump Amplitude` in scene units, with
/// the scalar channel wrapped in `LUMA`. tetopath's bump is
/// `bumpHeight × texture(uv)`, sampled through the texture's red channel, so
/// the amplitude becomes `bumpHeight` and the height map the texture.
fn bump_texture(
    shader: &RenderShader,
    owner: &str,
    report: &mut Report,
) -> Option<(&'static str, Value, f64)> {
    let op_at = |index: i32| usize::try_from(index).ok().and_then(|i| shader.ops.get(i));
    let mut node = shader.bump;
    let mut height = 1.0;
    // `Expr::times(height, amplitude)` is `MIX(Multiply, 1, height, const)`.
    if let Some(op) = op_at(node)
        && op.op == ShaderOp::MIX
        && op.mode == Mix::Multiply.cycles_code()
        && op_at(op.fac).is_some_and(|f| f.op == ShaderOp::CONST && f.value == [1.0; 3])
    {
        if let Some(c) = op_at(op.b).filter(|o| o.op == ShaderOp::CONST) {
            height = f64::from(c.value[0]);
            node = op.a;
        } else if let Some(c) = op_at(op.a).filter(|o| o.op == ShaderOp::CONST) {
            height = f64::from(c.value[0]);
            node = op.b;
        }
    }
    // The bump channel is a scalar, so the tree wraps the image in `LUMA`.
    if let Some(op) = op_at(node).filter(|o| o.op == ShaderOp::LUMA) {
        node = op.a;
    }
    let Some(op) = op_at(node) else {
        report.note(format!(
            "material {owner}: Bump reads a missing shader node; the surface keeps its flat normal"
        ));
        return None;
    };
    if op.op != ShaderOp::IMAGE_COLOR {
        report.note(format!(
            "material {owner}: Bump is driven by a procedural pattern, a layer stack or a node; tetopath needs one UV-mapped image height, so the surface keeps its flat normal"
        ));
        return None;
    }
    let channels = image_texture(shader, node, "Bump", owner, report)?;
    Some(("TexImage", channels, height))
}

/// The Normal layer's tangent-space colour as one `TexImage`.
fn normal_texture(
    shader: &RenderShader,
    owner: &str,
    report: &mut Report,
) -> Option<(&'static str, Value)> {
    let op_at = |index: i32| usize::try_from(index).ok().and_then(|i| shader.ops.get(i));
    let node = shader.normal_map;
    let Some(op) = op_at(node) else {
        report.note(format!(
            "material {owner}: Normal reads a missing shader node; the surface keeps its flat normal"
        ));
        return None;
    };
    if op.op == ShaderOp::CONST {
        report.note(format!(
            "material {owner}: Normal is a constant colour; tetopath takes a UV-mapped image, so the surface keeps its flat normal"
        ));
        return None;
    }
    if op.op != ShaderOp::IMAGE_COLOR {
        report.note(format!(
            "material {owner}: Normal is driven by a procedural pattern, a layer stack or a node; tetopath needs one UV-mapped image, so the surface keeps its flat normal"
        ));
        return None;
    }
    let channels = image_texture(shader, node, "Normal", owner, report)?;
    Some(("TexImage", channels))
}

/// What a surface's displacement expression is, for tetopath's material.
enum Displacement {
    /// One Checker or Noise height layer, and the metres one unit of folded
    /// height moves the surface.
    Texture { node: i32, distance: f64 },
    /// One image height (under the ±1 clamp), and its distance.
    Image { node: i32, distance: f64 },
    /// A constant, a layer stack or a node.
    Other,
}

/// Unwraps the displacement expression the shader tree folds for one layer:
///
/// ```text
/// clamp(folded, −1, 1) × Displacement Distance
/// = MIX(Multiply, 1, MIX(Darken, 1, MIX(Lighten, 1, folded, −1), 1), distance)
/// ```
///
/// `folded` is the layer's two-zone blend for a procedural (`MIX(Blend,
/// pattern, zone1, zone2)`); an image layer instead wraps `LUMA` and its
/// Low/High remap, which tetopath cannot take at all.
fn displacement_height(shader: &RenderShader) -> Displacement {
    let op_at = |index: i32| usize::try_from(index).ok().and_then(|i| shader.ops.get(i));
    let constant = |index: i32| -> Option<[f32; 3]> {
        op_at(index)
            .filter(|o| o.op == ShaderOp::CONST)
            .map(|o| o.value)
    };
    let is = |index: i32, v: f32| constant(index) == Some([v; 3]);
    let is_mix = |op: &ShaderOp, mode: Mix| op.op == ShaderOp::MIX && op.mode == mode.cycles_code();

    // `times(folded, distance)` folds distance 1 away, so the clamp may be
    // the whole expression.
    let mut node = shader.displacement;
    let mut distance = 1.0;
    if let Some(op) = op_at(node)
        && is_mix(op, Mix::Multiply)
        && is(op.fac, 1.0)
    {
        match (constant(op.a), constant(op.b)) {
            (None, Some(d)) => {
                distance = f64::from(d[0]);
                node = op.a;
            }
            (Some(d), None) => {
                distance = f64::from(d[0]);
                node = op.b;
            }
            _ => return Displacement::Other,
        }
    }
    let Some(op) = op_at(node) else {
        return Displacement::Other;
    };
    if !is_mix(op, Mix::Darken) || !is(op.fac, 1.0) || !is(op.b, 1.0) {
        return Displacement::Other;
    }
    let Some(low) = op_at(op.a) else {
        return Displacement::Other;
    };
    if !is_mix(low, Mix::Lighten) || !is(low.fac, 1.0) || !is(low.b, -1.0) {
        return Displacement::Other;
    }
    match op_at(low.a).and_then(|op| height_lookup(op, &shader.ops, 12)) {
        Some(HeightLookup::Pattern) => Displacement::Texture {
            node: low.a,
            distance,
        },
        Some(HeightLookup::Image) => Displacement::Image {
            node: low.a,
            distance,
        },
        None => Displacement::Other,
    }
}

/// The texture lookup a folded height reads.
#[derive(Clone, Copy)]
enum HeightLookup {
    Pattern,
    Image,
}

/// Finds the first texture lookup under `op`, through the nodes a folded
/// height may put between it and the clamp (`LUMA`, `GAMMA`, `CHANNEL`,
/// `MIX`, `BIAS_GAIN` and arithmetic). The op table is a DAG built child
/// first, so a depth bound is enough to stop.
fn height_lookup(op: &ShaderOp, ops: &[ShaderOp], depth: u32) -> Option<HeightLookup> {
    if depth == 0 {
        return None;
    }
    match op.op {
        ShaderOp::PATTERN => return Some(HeightLookup::Pattern),
        ShaderOp::IMAGE_COLOR | ShaderOp::IMAGE_ALPHA => return Some(HeightLookup::Image),
        _ => {}
    }
    let child = |i: i32| {
        usize::try_from(i)
            .ok()
            .and_then(|i| ops.get(i))
            .and_then(|o| height_lookup(o, ops, depth - 1))
    };
    // The factor first: a procedural zone mix keeps its pattern there, so a
    // layer whose zones read images is still recognised as a procedural.
    child(op.fac)
        .or_else(|| child(op.a))
        .or_else(|| child(op.b))
}

/// Rewrites a Checker/Noise item's zone colours from Specular Ior Level
/// amounts to the dielectric F0 values tetopath's specular texture reads
/// (its red channel), through `specular_reflectance` — the same curve the
/// constant path uses. A checker's two zones are exact. A noise blends its
/// zones, and folding first then blending differs from blending amounts
/// then folding wherever the curve bends (amounts over 50 %); that is
/// stated rather than hidden.
fn fold_specular_zones(channels: &mut Value, kind: &str, owner: &str, report: &mut Report) -> bool {
    let mut bends = false;
    for key in ["colorA", "colorB"] {
        let Some(zone) = channels
            .get_mut(key)
            .and_then(|c| c.get_mut("v"))
            .and_then(Value::as_array_mut)
        else {
            report.note(format!(
                "material {owner}: Specular Ior Level's texture has no {key} zone; the channel's constant F0 is used"
            ));
            return false;
        };
        let Some(colour) = zone
            .iter()
            .map(Value::as_f64)
            .collect::<Option<Vec<_>>>()
            .and_then(|c| <[f64; 3]>::try_from(c).ok())
        else {
            report.note(format!(
                "material {owner}: Specular Ior Level's {key} zone is not a colour; the channel's constant F0 is used"
            ));
            return false;
        };
        // The tree's luminance weights, as with displacement heights.
        let amount = 0.2126 * colour[0] + 0.7152 * colour[1] + 0.0722 * colour[2];
        bends |= amount > 0.5;
        let f0 = specular_reflectance(amount);
        for component in zone.iter_mut() {
            *component = json!(f0);
        }
    }
    if kind == "TexNoise" && bends {
        report.note(format!(
            "material {owner}: Specular Ior Level noise amounts over 50 % blend in F0 rather than in amount; the curve bends there, so mid-tones differ slightly from Cycles"
        ));
    }
    true
}

/// Rewrites a Checker/Noise item's zone colours to the heights tetopath's
/// displacement bake reads (the texture's red channel).
///
/// Operandi clamps the folded height to −1..1 *after* the layer folds and
/// then scales it by the Displacement Distance. tetopath bakes
/// `(height − zero) × amount` with no clamp, so a zone outside −1..1 would
/// need a clamp at every sample: that is reported instead of drawn wrongly.
fn fold_displacement_zones(channels: &mut Value, owner: &str, report: &mut Report) -> bool {
    for key in ["colorA", "colorB"] {
        let Some(zone) = channels
            .get_mut(key)
            .and_then(|c| c.get_mut("v"))
            .and_then(Value::as_array_mut)
        else {
            report.note(format!(
                "material {owner}: displacement's texture has no {key} zone; the surface stays flat"
            ));
            return false;
        };
        let Some(colour) = zone
            .iter()
            .map(Value::as_f64)
            .collect::<Option<Vec<_>>>()
            .and_then(|c| <[f64; 3]>::try_from(c).ok())
        else {
            report.note(format!(
                "material {owner}: displacement's {key} zone is not a colour; the surface stays flat"
            ));
            return false;
        };
        // The tree's luminance weights: a procedural's scalar zones are
        // grey already, and an image would be read by brightness.
        let height = 0.2126 * colour[0] + 0.7152 * colour[1] + 0.0722 * colour[2];
        if !(-1.0..=1.0).contains(&height) {
            report.note(format!(
                "material {owner}: displacement zone value {height:.3} is outside tetopath's ±1 height; keep the layer's two zone values within −1..1 (its bake has no clamp), so the surface stays flat"
            ));
            return false;
        }
        for component in zone.iter_mut() {
            *component = json!(height);
        }
    }
    true
}

/// Image formats tetopath's `load_image` reads.
fn tetopath_reads(path: &str) -> bool {
    let extension = Path::new(path)
        .extension()
        .and_then(|e| e.to_str())
        .unwrap_or("")
        .to_ascii_lowercase();
    matches!(
        extension.as_str(),
        "png" | "jpg" | "jpeg" | "tga" | "ppm" | "hdr" | "rgbe"
    )
}

/// An inline OSL surface → tetopath's `OslShader` item. The material's
/// `osl` link is added by the caller.
fn osl_item(id: u64, name: &str, shader: &OslShader) -> Value {
    let mut channels = Map::new();
    channels.insert(
        "role".into(),
        channel("string", json!(shader.role.channel_name())),
    );
    channels.insert(
        "sourceInline".into(),
        channel("string", json!(shader.source)),
    );
    for (name, value) in &shader.parameters {
        let value_channel = match value {
            OslParameter::Float(v) => channel("float", json!(v)),
            OslParameter::Int(v) => channel("int", json!(v)),
            OslParameter::Color(v) => channel("color", json!(v)),
            OslParameter::String(v) => channel("string", json!(v)),
        };
        channels.insert(format!("param.{name}"), value_channel);
    }
    json!({
        "id": id,
        "name": name,
        "type": "OslShader",
        "channels": channels,
    })
}

/// Pushes a `Material` item for `shader` under `name`, plus its texture
/// items and its `OslShader` link. Several items may share one tag; `osl`
/// keeps one program per tag. Returns the material item's id.
#[allow(clippy::too_many_arguments)]
fn push_material(
    items: &mut Vec<Value>,
    links: &mut Vec<Value>,
    next_id: &mut u64,
    osl_items: &mut std::collections::BTreeMap<String, u64>,
    shader: Option<&RenderShader>,
    settings: &Settings,
    owner: &str,
    name: &str,
    tag: &str,
    report: &mut Report,
) -> u64 {
    // A tetopath-native graph becomes its own items and links: the shape
    // names the graph's root Material, and every node the graph had comes
    // with it.
    if let Some(graph) = shader.and_then(|s| s.tetograph.as_deref()) {
        if shader.is_some_and(|s| s.node_graph.as_ref().is_some_and(|g| g.mix >= 0)) {
            report.note(format!(
                "material {owner}: a tetopath graph shades the whole surface; the layer's opacity and mask are not applied"
            ));
        }
        match push_tetograph(items, links, next_id, graph, name) {
            Ok(id) => return id,
            Err(e) => report.note(format!(
                "material {owner}: its tetopath graph was not used ({e}); the surface's constants and mapped textures are used"
            )),
        }
    }
    let material_id = *next_id;
    *next_id += 1;
    let (channels, textures) = material_channels(shader, settings, owner, report);
    items.push(json!({
        "id": material_id,
        "name": name,
        "type": "Material",
        "channels": channels,
    }));

    // One texture item per translated input: a `TexImage` for a picture,
    // a `TexChecker`/`TexNoise` for a procedural. tetopath dedupes the
    // loaded image payload by path, so two materials sharing a file read
    // it once even though each has its own node.
    for (slot, texture) in textures.into_iter().enumerate() {
        let texture_id = *next_id;
        *next_id += 1;
        items.push(json!({
            "id": texture_id,
            "name": format!("{name}Tex{slot}"),
            "type": texture.kind,
            "channels": texture.channels,
        }));
        links.push(json!({
            "from": {"node": texture_id, "channel": "output"},
            "to": {"item": material_id, "channel": texture.channel},
        }));
    }

    if let Some(osl) = shader.and_then(|s| s.osl.as_ref())
        && !osl.is_empty()
    {
        // The tag is the key: every surface using one tag shares the
        // program, and an empty tag is the scene's default material.
        let osl_id = match osl_items.get(tag) {
            Some(&id) => id,
            None => {
                let id = *next_id;
                items.push(osl_item(id, &format!("osl{}", osl_items.len()), osl));
                osl_items.insert(tag.to_owned(), id);
                *next_id += 1;
                id
            }
        };
        links.push(json!({
            "from": {"node": osl_id, "channel": "output"},
            "to": {"item": material_id, "channel": "osl"},
        }));
        if osl.role == operandi_core::osl::OslRole::Pattern {
            // A `pattern` program produces outputs, not a shading
            // description: tetopath's plan stage refuses it by name until
            // shader-group connections exist (render.cpp). `surface` and
            // `closure` both bind, so they need no note.
            let label = if tag.is_empty() { name } else { tag };
            report.note(format!(
                "material {label}: OSL pattern programs produce outputs but cannot shade \
                 a material; shader-group connections are not implemented yet"
            ));
        }
    }
    material_id
}

/// Writes a tetopath-native Node Material graph as packet items and links
/// (the `.mrx` scene shape), renumbering its item ids onto the packet's own
/// and naming the root Material after `name`, the name the shape's
/// `material` channel resolves.
fn push_tetograph(
    items: &mut Vec<Value>,
    links: &mut Vec<Value>,
    next_id: &mut u64,
    graph: &operandi_core::tetograph::Tetograph,
    name: &str,
) -> Result<u64, String> {
    graph.validate()?;
    let mut ids = std::collections::BTreeMap::new();
    for item in &graph.items {
        ids.insert(item.id, *next_id);
        *next_id += 1;
    }
    for item in &graph.items {
        // The root answers to the packet's own material name; the other
        // nodes keep theirs behind it, so two materials from one library
        // never share a name.
        let item_name = if item.id == graph.root {
            name.to_string()
        } else {
            format!("{name}/{}", item.name)
        };
        items.push(json!({
            "id": ids[&item.id],
            "name": item_name,
            "type": item.kind,
            "channels": item.channels,
        }));
    }
    for link in &graph.links {
        links.push(json!({
            "from": {
                "node": ids[&link.from.id()],
                "channel": link.from.channel,
            },
            "to": {
                "item": ids[&link.to.id()],
                "channel": link.to.channel,
            },
        }));
    }
    Ok(ids[&graph.root])
}

/// Splits a Cycles RGB strength into tetopath's colour × intensity pair so
/// the hue survives. Cycles' strength is total power for a point, spot or
/// area light; [`light_item`] divides that by the shape's power factor so
/// the intensity is the physical quantity tetopath samples.
fn split_strength(strength: [f32; 3]) -> ([f64; 3], f64) {
    let peak = strength.iter().copied().fold(0.0f32, f32::max).max(1e-6);
    if !peak.is_finite() {
        return ([1.0, 1.0, 1.0], 1.0);
    }
    (
        [
            strength[0] as f64 / peak as f64,
            strength[1] as f64 / peak as f64,
            strength[2] as f64 / peak as f64,
        ],
        peak as f64,
    )
}

fn sun_item(id: u64, direction: glam::DVec3, strength: f32) -> Value {
    let (rgb, intensity) = split_strength([strength; 3]);
    json!({
        "id": id,
        "name": "sun",
        "type": "SunLight",
        "channels": {
            "enabled": channel("bool", json!(true)),
            "direction": vec3(direction),
            "color": color(rgb),
            "intensity": channel("float", json!(intensity)),
        },
    })
}

/// One packet object a linked light can reach: the name its `.mrx` item has
/// and the receiver light set it belongs to (LP-30..32).
struct LinkReceiver {
    name: String,
    set: u32,
}

/// Translates a light's receiver-set mask into tetopath's comma lists of
/// object names. The list with fewer names is written (include or exclude),
/// so a mask that lights nothing excludes every object and one that lights
/// everything writes no list. `None` links (or an empty receiver list) leave
/// the light global.
fn light_links(
    light: &SceneLight,
    receivers: &[LinkReceiver],
    report: &mut Report,
) -> (String, String) {
    let Some(mask) = light.light_membership else {
        return (String::new(), String::new());
    };
    let mut lit = Vec::new();
    let mut unlit = Vec::new();
    for receiver in receivers {
        let picked = receiver.set < u64::BITS && mask & (1u64 << receiver.set) != 0;
        if picked {
            lit.push(receiver.name.as_str());
        } else {
            unlit.push(receiver.name.as_str());
        }
    }
    if unlit.is_empty() {
        return (String::new(), String::new());
    }
    report
        .note("light linking is CPU-only in tetopath; this preview renders on the CPU".to_string());
    if lit.is_empty() {
        // An empty include list means every object, so exclude all instead.
        return (String::new(), unlit.join(", "));
    }
    if lit.len() <= unlit.len() {
        (lit.join(", "), String::new())
    } else {
        (String::new(), unlit.join(", "))
    }
}

fn light_item(
    id: u64,
    index: usize,
    light: &SceneLight,
    report: &mut Report,
    receivers: &[LinkReceiver],
) -> Option<(Value, bool)> {
    if light.ies.is_some() {
        report.note("IES light profiles are not supported".to_string());
    }
    if !light.layers.is_empty() || light.gobo_tan_half > 0.0 {
        report.note("light gobo layers are not supported".to_string());
    }
    if light.shadow_membership == Some(0) && light.light_membership.is_some() {
        // Cycles' shader-level Receive Shadows off makes a light variant
        // shadow only no receiver; tetopath shadows follow the same
        // include/exclude lists the variant writes.
        report.note(
            "per-object Receive Shadows off is not represented; a linked light still casts \
             shadows on the objects it lights"
                .to_string(),
        );
    }
    if light.caustics_only {
        report.note("caustics-only lights are not supported".to_string());
    }
    let (include, exclude) = light_links(light, receivers, report);
    let linked = !include.is_empty() || !exclude.is_empty();
    let (rgb, peak) = split_strength(light.strength);
    // tetopath's `intensity` is the quantity its sampler uses: radiant
    // intensity (W/sr) for a point or spot, radiance (W/sr/m²) for an area
    // light and irradiance (W/m²) for the sun. Cycles receives total power
    // for a point, spot or area light (`operandi_render::light_power`), so
    // undo that conversion here. A sun's strength is already irradiance.
    let mut intensity = peak;
    let (type_name, mut channels) = match light.shape {
        LightShape::Sun { angle } => {
            if angle > 0.0 {
                report.note(
                    "the sun's angular size renders sharp (tetopath's sun is directional)"
                        .to_string(),
                );
            }
            ("SunLight", Map::new())
        }
        LightShape::Point { radius } => {
            // P = 4πI for an isotropic point light.
            intensity = peak / (4.0 * std::f64::consts::PI);
            let mut ch = Map::new();
            ch.insert("position".into(), vec3(light.position));
            ch.insert("radius".into(), channel("float", json!(radius)));
            ("PointLight", ch)
        }
        LightShape::Spot {
            radius,
            size,
            blend,
        } => {
            // A spot keeps the same radiant-intensity unit as a point.
            intensity = peak / (4.0 * std::f64::consts::PI);
            let mut ch = Map::new();
            ch.insert("position".into(), vec3(light.position));
            ch.insert("direction".into(), vec3(light.direction));
            ch.insert("radius".into(), channel("float", json!(radius)));
            // Cycles' Spot size is the full cone angle; tetopath's
            // coneAngle is the outer half-angle.
            ch.insert("coneAngle".into(), channel("float", json!(size * 0.5)));
            ch.insert("penumbra".into(), channel("float", json!(blend)));
            ("SpotLight", ch)
        }
        LightShape::Area { size, ellipse } => {
            if ellipse {
                report
                    .note("elliptical area lights are not supported (rectangle used)".to_string());
            }
            // tetopath's sizeX/sizeY are half-widths; Cycles' size is the
            // full width and height. P = L·area·π, so the packet's radiance
            // is the power divided by the rectangle it actually draws.
            let half = [f64::from(size[0]) * 0.5, f64::from(size[1]) * 0.5];
            let area = 4.0 * half[0] * half[1];
            if area > 0.0 {
                intensity = peak / (area * std::f64::consts::PI);
            } else {
                // Cycles gives a zero-size area light no power; don't turn
                // that into an infinite radiance here.
                report.note("an area light has zero size and gives no light".to_string());
                intensity = 0.0;
            }
            let mut ch = Map::new();
            ch.insert("position".into(), vec3(light.position));
            ch.insert("direction".into(), vec3(light.direction));
            ch.insert("sizeX".into(), channel("float", json!(half[0])));
            ch.insert("sizeY".into(), channel("float", json!(half[1])));
            ("AreaLight", ch)
        }
        LightShape::Portal { .. } => {
            report.note("portals are not supported in v1".to_string());
            return None;
        }
    };
    channels.insert("shadows".into(), channel("bool", json!(light.cast_shadow)));
    channels.insert(
        "visible".into(),
        channel("bool", json!(light.visible_to_camera)),
    );
    channels.insert(
        "diffuse".into(),
        channel(
            "float",
            json!(if light.affects_diffuse { 1.0 } else { 0.0 }),
        ),
    );
    channels.insert(
        "specular".into(),
        channel(
            "float",
            json!(if light.affects_specular { 1.0 } else { 0.0 }),
        ),
    );
    channels.insert("color".into(), color(rgb));
    channels.insert("intensity".into(), channel("float", json!(intensity)));
    // Shadow quality and rig role: tetopath-only rows. Cycles derives soft
    // shadows from the light's size and has no bias or sample count.
    channels.insert(
        "shadowSamples".into(),
        channel("int", json!(light.shadow_samples)),
    );
    channels.insert(
        "shadowSoftness".into(),
        channel("float", json!(light.shadow_softness)),
    );
    channels.insert(
        "shadowBias".into(),
        channel("float", json!(light.shadow_bias)),
    );
    if matches!(light.shape, LightShape::Area { .. }) {
        channels.insert("twoSided".into(), channel("bool", json!(light.two_sided)));
    }
    // tetopath gives a sun its own "Sun" role (its lights are roles as well
    // as kinds); the rig role row describes a lamp in the set, not a sun.
    let role = match light.shape {
        LightShape::Sun { .. } => "Sun",
        _ => light.role.label(),
    };
    channels.insert("role".into(), channel("string", json!(role)));
    // A bounce card is a tetopath-only light flag; Cycles has no equivalent,
    // so the light otherwise renders as the ordinary emitter it is.
    channels.insert(
        "bounceCard".into(),
        channel("bool", json!(light.bounce_card)),
    );
    if let Some(group) = &light.lightgroup {
        // LP-22: tetopath's Light Group items match this name to scale or
        // switch a group of lights. Per-group AOVs are not produced.
        channels.insert("group".into(), channel("string", json!(group)));
    }
    if !include.is_empty() {
        channels.insert("include".into(), channel("string", json!(include)));
    }
    if !exclude.is_empty() {
        channels.insert("exclude".into(), channel("string", json!(exclude)));
    }
    channels.insert("enabled".into(), channel("bool", json!(true)));
    // Suns (and the other shapes' soft sources) read it; point lights ignore
    // an unused direction.
    channels.insert("direction".into(), vec3(light.direction));
    Some((
        json!({
            "id": id,
            "name": format!("light{index}"),
            "type": type_name,
            "channels": channels,
        }),
        linked,
    ))
}

/// One SkyLight per environment layer, newest first, so tetopath's
/// per-aspect stack flattening picks the same layer Cycles' `world_radiance`
/// does: the first layer visible to a ray kind wins.
///
/// An empty world still gets one black item. Without a SkyLight, tetopath
/// falls back to its engine sky, which is not black.
///
/// `lights_diffuse` is World Lights Diffuse: off clears the indirect bit
/// from every layer, which is exactly Cycles hiding the world from diffuse
/// rays (`world_hidden_from_diffuse`). An aspect no layer claims is black.
fn sky_items(
    first_id: u64,
    world: &[EnvironmentLayer],
    lights_diffuse: bool,
    report: &mut Report,
) -> Vec<Value> {
    if world.is_empty() {
        return vec![sky_item(first_id, 0, None, 0xF, report)];
    }
    let mut items = Vec::new();
    let mut claimed = 0u32;
    for (index, layer) in world.iter().enumerate() {
        let aspects = aspects_of(layer, lights_diffuse);
        if aspects == 0 {
            continue;
        }
        claimed |= aspects;
        let id = first_id + items.len() as u64;
        items.push(sky_item(id, index, Some(layer), aspects, report));
    }
    if claimed == 0 {
        // Every layer is hidden from every ray; Cycles sees black.
        items.push(sky_item(first_id, 0, None, 0xF, report));
    }
    items
}

/// The `aspects` mask: bit 0 camera, then indirect, reflection and
/// refraction (Cycles' `RayKind::ALL` order). Indirect (bit 1) is dropped
/// when World Lights Diffuse is off.
fn aspects_of(layer: &EnvironmentLayer, lights_diffuse: bool) -> u32 {
    let all = layer
        .visible
        .iter()
        .enumerate()
        .fold(0, |mask, (i, seen)| mask | (u32::from(*seen) << i));
    if lights_diffuse { all } else { all & !(1 << 1) }
}

fn sky_item(
    id: u64,
    index: usize,
    layer: Option<&EnvironmentLayer>,
    aspects: u32,
    report: &mut Report,
) -> Value {
    let Some(layer) = layer else {
        return json!({
            "id": id,
            "name": format!("sky{index}"),
            "type": "SkyLight",
            "channels": {
                "skyColor": color([0.0; 3]),
                "groundColor": color([0.0; 3]),
                "intensity": channel("float", json!(1.0)),
                "aspects": channel("int", json!(aspects)),
            },
        });
    };
    use operandi_core::environment::EnvironmentType;
    // Four Color Gradient, Overcast and Physically-based Daylight all share
    // `EnvironmentMaterial::color_at_height`'s two-hemisphere curve. Overcast
    // is exactly that curve with exponent 1, `sky = zenith / 3` above the
    // horizon and the nadir below it; Physical without a Sun Light uses its
    // four colours and exponents exactly. A Physical sky with a Sun Light is
    // still sent as this gradient and reported as missing the scattering sky.
    let gradient = matches!(
        layer.material.kind,
        EnvironmentType::FourColor | EnvironmentType::Overcast | EnvironmentType::Physical
    );
    let hdri = hdri_image(layer, report);
    if hdri.is_none() {
        note_approximated_sky(layer, report);
    }
    let mut channels = Map::new();
    if gradient {
        // ENV §4: the four colours are exact. Material Invert/Opacity,
        // linear Constant-layer blends and Intensity commute with the
        // gradient's interpolation, so transforming the four corner colours
        // keeps the whole curve exact.
        let (bases, sky_exponent, ground_exponent) = gradient_corners(layer);
        let mut corners = [[0.0; 3]; 4];
        let mut nonlinear_layer = false;
        for (slot, base) in corners.iter_mut().zip(bases) {
            let (color, nonlinear) = transformed_gradient_color(layer, base);
            *slot = color;
            nonlinear_layer |= nonlinear;
        }
        if nonlinear_layer && hdri.is_none() {
            report.note(
                "a Constant environment layer blends non-linearly; the gradient is exact at its corner colours and approximated between them"
                    .to_string(),
            );
        }
        channels.insert("zenithColor".into(), color(corners[0]));
        channels.insert("skyColor".into(), color(corners[1]));
        channels.insert("groundColor".into(), color(corners[2]));
        channels.insert("nadirColor".into(), color(corners[3]));
        channels.insert("skyExponent".into(), channel("float", json!(sky_exponent)));
        channels.insert(
            "groundExponent".into(),
            channel("float", json!(ground_exponent)),
        );
    } else {
        // tetopath's legacy two-lobe sky is `sky * up + ground * (1 - up)`,
        // which is exactly Cycles' 2 Color Gradient (and a Constant sky).
        let sky = f64s(layer.radiance(glam::DVec3::Y));
        let ground = f64s(layer.radiance(glam::DVec3::NEG_Y));
        if hdri.is_none()
            && layer.material.kind == EnvironmentType::TwoColor
            && has_nonlinear_constant_layer(layer)
        {
            report.note(
                "a Constant environment layer blends non-linearly; the gradient is exact at its corner colours and approximated between them"
                    .to_string(),
            );
        }
        channels.insert("skyColor".into(), color(sky));
        channels.insert("groundColor".into(), color(ground));
    }
    // The gradient samples already carry the layer's Intensity; an HDRI
    // does not, so its intensity travels in the channel.
    channels.insert(
        "intensity".into(),
        channel(
            "float",
            json!(if hdri.is_some() {
                f64::from(layer.intensity)
            } else {
                1.0
            }),
        ),
    );
    channels.insert("aspects".into(), channel("int", json!(aspects)));
    if let Some((path, rotation)) = hdri {
        channels.insert("environment".into(), channel("string", json!(path)));
        channels.insert("rotation".into(), channel("float", json!(rotation)));
    }
    json!({
        "id": id,
        "name": format!("sky{index}"),
        "type": "SkyLight",
        "channels": channels,
    })
}

/// The one image tetopath's HDRI slot can take: a single equirectangular
/// image layer at full opacity, Normal blend, not inverted and not a light
/// probe. Anything else is reported and left to the gradient, because a
/// wrong picture is worse than a stated omission.
fn hdri_image(layer: &EnvironmentLayer, report: &mut Report) -> Option<(String, f64)> {
    let images = layer
        .layers
        .iter()
        .filter(|t| matches!(t.source, EnvironmentTextureSource::Image(_)))
        .count();
    if images == 0 {
        return None;
    }
    if layer.layers.len() > 1 {
        report.note(format!(
            "an environment has {} texture layers; tetopath takes one image, so the layer stack is left out and the gradient used",
            layer.layers.len()
        ));
        return None;
    }
    let texture = &layer.layers[0];
    let EnvironmentTextureSource::Image(path) = &texture.source else {
        return None;
    };
    if texture.light_probe {
        report.note(
            "an environment light probe is not supported; tetopath reads equirectangular images only"
                .to_string(),
        );
        return None;
    }
    if (texture.opacity - 1.0).abs() > f32::EPSILON
        || texture.mix != Mix::Blend.cycles_code()
        || texture.invert
    {
        report.note(
            "an environment image layer is blended or inverted; tetopath draws one opaque image, so its gradient is used instead"
                .to_string(),
        );
        return None;
    }
    if !tetopath_reads(path) {
        report.note(format!(
            "an environment image uses {path}, a format tetopath cannot load (PNG, JPEG, TGA, PPM, HDR)"
        ));
        return None;
    }
    if !is_yaw_only(&texture.to_image) {
        report.note(
            "an environment image is tilted; tetopath turns it about the vertical axis only"
                .to_string(),
        );
    }
    Some((path.clone(), yaw_to_rotation(image_yaw(&texture.to_image))))
}

/// Where an image frame sends +Z: its yaw about +Y.
fn image_yaw(to_image: &glam::DMat3) -> f64 {
    let forward = *to_image * glam::DVec3::Z;
    forward.x.atan2(forward.z)
}

/// tetopath turns the lookup by `-rotation`; Operandi's image frame starts
/// 90° round from tetopath's equirectangular u = 0.5.
fn yaw_to_rotation(yaw: f64) -> f64 {
    let mut degrees = -(90.0 + yaw.to_degrees()).rem_euclid(360.0);
    if degrees > 180.0 {
        degrees -= 360.0;
    }
    degrees
}

/// Whether an image frame is a pure turn about +Y (no tilt or flip).
fn is_yaw_only(m: &glam::DMat3) -> bool {
    let x = *m * glam::DVec3::X;
    let y = *m * glam::DVec3::Y;
    let z = *m * glam::DVec3::Z;
    y.x.abs() < 1e-9 && y.z.abs() < 1e-9 && y.y > 0.0 && x.y.abs() < 1e-9 && z.y.abs() < 1e-9
}

/// The Cycles environment-layer Mix mode for a texture layer's stored code,
/// matching `mix_of_code` in operandi-render.
fn environment_texture_mix(code: u32) -> Mix {
    [
        Mix::Blend,
        Mix::Add,
        Mix::Multiply,
        Mix::Screen,
        Mix::Difference,
        Mix::Darken,
        Mix::Lighten,
        Mix::Overlay,
    ]
    .into_iter()
    .find(|m| m.cycles_code() == code)
    .unwrap_or(Mix::Blend)
}

/// Applies the Environment Material's Invert/Opacity, the enabled Constant
/// layers and Intensity to one gradient colour, exactly like
/// `EnvironmentLayer::radiance`. The flag is true when a Constant layer uses
/// a non-linear blend (Difference, Darken, Lighten, Overlay): those are exact
/// at the gradient's corner colours but not between them.
fn transformed_gradient_color(layer: &EnvironmentLayer, base: [f64; 3]) -> ([f64; 3], bool) {
    let mut c = base.map(|v| {
        let v = if layer.material_invert { 1.0 - v } else { v };
        v * f64::from(layer.material_opacity)
    });
    let mut nonlinear = false;
    for texture in &layer.layers {
        let EnvironmentTextureSource::Constant(source) = &texture.source else {
            continue;
        };
        let mix = environment_texture_mix(texture.mix);
        if texture.opacity > 0.0
            && !matches!(mix, Mix::Blend | Mix::Add | Mix::Multiply | Mix::Screen)
        {
            nonlinear = true;
        }
        for i in 0..3 {
            let value = if texture.invert {
                1.0 - f64::from(source[i])
            } else {
                f64::from(source[i])
            };
            c[i] = mix.apply(c[i], value, f64::from(texture.opacity));
        }
    }
    let out = c.map(|v| f64::from(v as f32 * layer.intensity));
    (out, nonlinear)
}

/// The four corner colours and the two exponents that encode a layered
/// environment gradient (`color_at_height`). Overcast's formula is the same
/// curve with exponent 1, horizon sky `zenith / 3` and a flat nadir below.
fn gradient_corners(layer: &EnvironmentLayer) -> ([[f64; 3]; 4], f64, f64) {
    use operandi_core::environment::EnvironmentType;
    let m = &layer.material;
    if m.kind == EnvironmentType::Overcast {
        (
            [
                m.color_at_height(1.0),
                m.color_at_height(0.0),
                m.color_at_height(-1.0),
                m.color_at_height(-1.0),
            ],
            1.0,
            1.0,
        )
    } else {
        (
            [
                m.color_at_height(1.0),
                m.color_at_height(0.0),
                m.ground,
                m.color_at_height(-1.0),
            ],
            m.sky_exponent,
            m.ground_exponent,
        )
    }
}

// Whether an enabled Constant layer mixes non-linearly (Difference, Darken,
// Lighten, Overlay). Those blends are exact at the gradient corners and
// approximated between them, so the packet names the omission.
fn has_nonlinear_constant_layer(layer: &EnvironmentLayer) -> bool {
    layer.layers.iter().any(|texture| {
        matches!(texture.source, EnvironmentTextureSource::Constant(_))
            && texture.opacity > 0.0
            && !matches!(
                environment_texture_mix(texture.mix),
                Mix::Blend | Mix::Add | Mix::Multiply | Mix::Screen
            )
    })
}

fn note_approximated_sky(layer: &EnvironmentLayer, report: &mut Report) {
    use operandi_core::environment::EnvironmentType;
    if layer.material.kind == EnvironmentType::Physical && layer.sky.is_some() {
        report.note(
            "Physically-based Daylight with a Sun Light is drawn as its 4 Color Gradient; tetopath has no scattering sky or sun disc"
                .to_string(),
        );
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use operandi_core::sdf::{SdfWarp, WarpKind};
    use operandi_render::{LightPaths, Rays, View};
    use std::sync::atomic::{AtomicU64, Ordering};

    fn view() -> View {
        View::perspective(
            glam::DVec3::new(0.0, 0.0, 4.0),
            glam::DVec3::X,
            glam::DVec3::Y,
            glam::DVec3::NEG_Z,
            0.35,
        )
    }

    fn settings() -> Settings {
        Settings {
            width: 64,
            height: 48,
            samples: 8,
            view: view(),
            film_width_m: 0.036,
            lens_distortion: 0.0,
            lens: operandi_render::LensShape::default(),
            chroma_amount: 0.0,
            vignette_strength: 0.0,
            bloom_enabled: false,
            bloom_threshold: 1.0,
            bloom_intensity: 0.5,
            bloom_radius: 0.05,
            bloom_spread_start: 0.0,
            bloom_spread_end: 0.0,
            bloom_spectral_intensity: 0.0,
            bloom_spectral_shift: 0.0,
            bloom_scale_with_film_size: true,
            bloom_tint: [1.0; 3],
            glare_enabled: false,
            glare_threshold: 2.0,
            glare_intensity: 0.3,
            glare_streaks: 4,
            glare_angle: 45.0,
            glare_length: 0.2,
            glare_spread_start: 0.0,
            glare_spread_end: 0.0,
            glare_spectral_intensity: 0.0,
            glare_spectral_shift: 0.0,
            glare_scale_with_film_size: true,
            glare_angle_blur: 4.0,
            glare_tint: [1.0; 3],
            hot_pixels: false,
            hot_pixel_threshold: 4.0,
            clamp: false,
            clamp_max: 8.0,
            warp_rgb: false,
            warp_amount: 0.25,
            warp_weights: [0.5, 1.0, 1.5],
            warp_direction: 0.0,
            warp_smoothing: 1.0,
            warp_wrap: "clamp".into(),
            warp_channel_spread: 0.0,
            warp_channel_phase: 0.0,
            warp_ripple: 0.0,
            warp_ripple_period: 0.08,
            warp_ripple_phase: 0.0,
            warp_ripple_falloff: 0.0,
            lut: false,
            lut_amount: 1.0,
            lut_file: String::new(),
            flare_enabled: false,
            flare_strength: 0.2,
            flare_threshold: 1.0,
            flare_extent: 1.0,
            fog_density: 0.0,
            fog_start: 0.0,
            fog_color: [0.5, 0.5, 0.5],
            fog_height: 0.0,
            fog_height_falloff: 0.0,
            blur_sigma: 0.0,
            blur_max_radius: 0,
            sharpen_amount: 0.0,
            sharpen_sigma: 1.0,
            sharpen_threshold: 0.0,
            white_balance_auto: false,
            white_balance_color: [1.0; 3],
            white_balance_strength: 1.0,
            curve_exposure: 0.0,
            curve_contrast: 0.0,
            curve_saturation: 1.0,
            curve_rgb: [1.0; 3],
            curve_points: Default::default(),
            curve_red: Default::default(),
            curve_green: Default::default(),
            curve_blue: Default::default(),
            curve_hue: Default::default(),
            sun_direction: glam::DVec3::NEG_Y,
            sun_strength: 2.0,
            world: Vec::new(),
            base_color: [0.6, 0.3, 0.2],
            roughness: 0.4,
            gpu: false,
            denoise: false,
            denoise_method: "auto".into(),
            denoise_strength: 0.5,
            denoise_quality: "fast".into(),
            denoise_device: "auto".into(),
            denoise_guides: "auto".into(),
            lights: Some(Vec::new()),
            sdfs: Vec::new(),
            dome: [0.0; 3],
            light_groups: Vec::new(),
            passes: Vec::new(),
            values: Vec::new(),
            ao_distance: 1e10,
            region: None,
            light_paths: LightPaths::default(),
            adaptive_threshold: 0.0,
            rays: Rays::default(),
            time_limit: 0.0,
            threads: 0,
            transparent: false,
            dicing_rate: 1.0,
            world_lights_diffuse: true,
            world_lightgroup: None,
            lamps_only: false,
            film_scale: 1,
            light_sampling: operandi_core::render_settings::LightSampling::Uniform,
            light_ai_update: true,
            light_ai_update_strength: 0.25,
            clamp_firefly: 0.0,
        }
    }

    fn temp_dir(name: &str) -> PathBuf {
        static COUNTER: AtomicU64 = AtomicU64::new(0);
        std::env::temp_dir().join(format!(
            "operandi-tetopath-packet-{name}-{}-{}",
            std::process::id(),
            COUNTER.fetch_add(1, Ordering::Relaxed)
        ))
    }

    fn cube() -> RenderMesh {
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

    /// A `SceneLight` with the fields these tests do not vary.
    fn light(shape: LightShape, strength: [f32; 3]) -> SceneLight {
        SceneLight {
            shape,
            position: glam::DVec3::ZERO,
            right: glam::DVec3::X,
            up: glam::DVec3::Y,
            direction: glam::DVec3::NEG_Z,
            strength,
            cast_shadow: true,
            visible_to_camera: true,
            affects_diffuse: true,
            affects_specular: true,
            visible_to_reflection: true,
            visible_to_refraction: true,
            shadow_samples: 1,
            shadow_softness: 0.0,
            shadow_bias: 0.0,
            two_sided: false,
            bounce_card: false,
            role: operandi_core::camera_light::LightRole::Other,
            ies: None,
            lightgroup: None,
            layers: Vec::new(),
            gobo_tan_half: 0.0,
            light_membership: None,
            shadow_membership: None,
            caustics_only: false,
        }
    }

    #[test]
    fn builds_camera_mesh_material_and_kernel() {
        let dir = temp_dir("basic");
        let packet = build_packet(&[cube()], &settings(), &dir).expect("build");
        assert_eq!(packet.camera_id, CAMERA_ID);
        let scene: Value = serde_json::from_str(&packet.json).expect("json");
        let items = scene["items"].as_array().expect("items");
        assert!(items.iter().any(|i| i["type"] == "Camera"));
        assert!(items.iter().any(|i| i["type"] == "MeshRef"));
        assert!(items.iter().any(|i| i["type"] == "Material"));
        assert!(items.iter().any(|i| i["type"] == "KernelSettings"));
        let mesh = items.iter().find(|i| i["type"] == "MeshRef").expect("mesh");
        assert_eq!(mesh["channels"]["meshFile"]["v"], "mesh0.obj");
        let obj = fs::read_to_string(dir.join("mesh0.obj")).expect("obj");
        assert!(obj.starts_with("v "));
        assert!(obj.contains("\nf 1 3 2\n"), "faces in OBJ order:\n{obj}");
        assert!(obj.contains("s off"));
        fs::remove_dir_all(dir).ok();
    }

    /// P1: the shading normal goes to world space by the inverse transpose
    /// of the item's transform, so a non-uniform scale does not tilt it. The
    /// point itself is placed by the same transform.
    #[test]
    fn normals_and_points_follow_a_non_uniform_transform() {
        let dir = temp_dir("normal-transform");
        let mut mesh = cube();
        // Scale x by 2. The local [1, 1, 0] normal becomes [1, 2, 0] / √5.
        mesh.transform = Some([2., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0.]);
        mesh.normals = vec![[1., 1., 0.]; 36];
        build_packet(&[mesh], &settings(), &dir).expect("build");
        let obj = fs::read_to_string(dir.join("mesh0.obj")).expect("obj");
        // The cube's first point (-0.5, -0.5, -0.5) is placed in world space.
        assert!(obj.starts_with("v -1 -0.5 -0.5\n"), "{obj}");
        let first = obj.lines().find(|l| l.starts_with("vn ")).expect("vn");
        let got: Vec<f32> = first[3..]
            .split_whitespace()
            .map(|s| s.parse().expect("a number"))
            .collect();
        let len = 5f32.sqrt();
        assert!((got[0] - 1.0 / len).abs() < 1e-5, "{got:?}");
        assert!((got[1] - 2.0 / len).abs() < 1e-5, "{got:?}");
        assert!(got[2].abs() < 1e-6, "{got:?}");
        fs::remove_dir_all(dir).ok();
    }

    /// P1: a UV seam is not welded. The two triangles sharing vertices carry
    /// their own `vt` per corner, so each side samples its own part of a map.
    #[test]
    fn a_uv_seam_keeps_one_uv_per_triangle_corner() {
        let dir = temp_dir("uv-seam");
        let mesh = RenderMesh {
            positions: vec![[0., 0., 0.], [1., 0., 0.], [1., 1., 0.], [0., 1., 0.]],
            triangles: vec![[0, 1, 2], [0, 2, 3]],
            uvs: vec![
                [0.0, 0.0],
                [1.0, 0.0],
                [1.0, 1.0],
                [0.5, 0.5],
                [0.5, 1.0],
                [0.0, 1.0],
            ],
            ..RenderMesh::default()
        };
        build_packet(&[mesh], &settings(), &dir).expect("build");
        let obj = fs::read_to_string(dir.join("mesh0.obj")).expect("obj");
        assert_eq!(obj.lines().filter(|l| l.starts_with("vt ")).count(), 6);
        // The shared edge's vertices (1 and 3) take different `vt` indices
        // in each face; nothing was welded.
        assert!(obj.contains("f 1/1 2/2 3/3"), "{obj}");
        assert!(obj.contains("f 1/4 3/5 4/6"), "{obj}");
        fs::remove_dir_all(dir).ok();
    }

    /// P1: Operandi evaluates subdivision before building `RenderMesh`, so
    /// tetopath receives the render-level surface as final triangles. The
    /// packet asks for no further subdivision (`subdivisionLevel` 0) and
    /// writes exactly the triangles it was given (no double dicing).
    #[test]
    fn a_subdivided_surface_is_sent_final_and_not_diced_again() {
        use operandi_core::scene::Scene;
        use operandi_core::subdivision::{Toggle, toggle};

        let dir = temp_dir("subdiv-final");
        let mut scene = Scene::default();
        scene.new_mesh().expect("mesh");
        let item = scene.items.last_mut().expect("item");
        item.mesh = operandi_core::cube_geometry(glam::DVec3::ZERO, glam::DVec3::ONE)
            .expect("cube")
            .into();
        let faces: Vec<u32> = (0..item.mesh.faces.len() as u32).collect();
        item.mesh = toggle(&item.mesh, &faces, Toggle::CatmullClark)
            .expect("toggle")
            .into();
        let meshes = operandi_render::scene_meshes_at(&scene, true).expect("meshes");
        let triangles: usize = meshes.iter().map(|m| m.triangles.len()).sum();
        assert!(
            triangles > 12,
            "the render-level surface is not subdivided: {triangles} triangles"
        );

        let packet = build_packet(&meshes, &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        for mesh in scene["items"]
            .as_array()
            .expect("items")
            .iter()
            .filter(|i| i["type"] == "MeshRef")
        {
            assert_eq!(mesh["channels"]["subdivisionLevel"]["v"], 0);
        }
        let written: usize = fs::read_dir(&dir)
            .expect("folder")
            .filter_map(|e| e.ok())
            .filter(|e| e.path().extension().is_some_and(|x| x == "obj"))
            .map(|e| {
                fs::read_to_string(e.path())
                    .expect("obj")
                    .lines()
                    .filter(|l| l.starts_with("f "))
                    .count()
            })
            .sum();
        assert_eq!(written, triangles, "the packet diced the surface again");
        fs::remove_dir_all(dir).ok();
    }

    /// A per-corner UV and normal write the standard `v/vt/vn` face field.
    /// `v/vt//vn` is not valid OBJ and tetopath's mesh loader refuses it.
    #[test]
    fn writes_faces_with_uvs_and_normals() {
        let dir = temp_dir("uv-faces");
        let mut mesh = cube();
        mesh.uvs = (0..36).map(|i| [(i % 4) as f32 * 0.25, 0.5]).collect();
        mesh.normals = vec![[0.0, 1.0, 0.0]; 36];
        build_packet(&[mesh], &settings(), &dir).expect("build");
        let obj = fs::read_to_string(dir.join("mesh0.obj")).expect("obj");
        // The cube's first triangle is 1→3→2; each corner takes the next
        // UV/normal index, so uvs read 1, 2, 3 in face order.
        assert!(obj.contains("f 1/1/1 3/2/2 2/3/3"), "{obj}");
        assert!(!obj.contains("//"), "OBJ has no empty face field:\n{obj}");
        fs::remove_dir_all(dir).ok();
    }

    /// The Render item's ray budgets and Maximum Radiance reach tetopath's
    /// per-lobe depths and GI clamp, and 0 turns the clamp off.
    #[test]
    fn kernel_carries_the_render_items_rays_and_clamp() {
        let dir = temp_dir("kernel");
        let mut settings = settings();
        settings.rays.depths = [5, 2, 7];
        settings.rays.max_bounces = 9;
        settings.rays.max_radiance = 4.5;
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene: Value = serde_json::from_str(&packet.json).expect("json");
        let kernel = scene["items"]
            .as_array()
            .expect("items")
            .iter()
            .find(|i| i["type"] == "KernelSettings")
            .expect("kernel");
        assert_eq!(kernel["channels"]["maxDepth"]["v"], 8, "tetopath's cap");
        assert_eq!(kernel["channels"]["maxDiffuseDepth"]["v"], 5);
        assert_eq!(kernel["channels"]["maxGlossyDepth"]["v"], 2);
        assert_eq!(kernel["channels"]["maxSpecularDepth"]["v"], 7);
        assert_eq!(kernel["channels"]["giClamp"]["v"], true);
        assert_eq!(kernel["channels"]["giClampValue"]["v"], 4.5);

        settings.rays.max_radiance = 0.0;
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene: Value = serde_json::from_str(&packet.json).expect("json");
        let kernel = scene["items"]
            .as_array()
            .expect("items")
            .iter()
            .find(|i| i["type"] == "KernelSettings")
            .expect("kernel");
        assert_eq!(kernel["channels"]["giClamp"]["v"], false);
        assert_eq!(kernel["channels"]["giClampValue"]["v"], 1.0);
        fs::remove_dir_all(dir).ok();
    }

    /// W2/W6: the Preview's Noise Threshold becomes the adaptive gate, and
    /// the Render item's path termination, adaptive minimum and ray-cone rows
    /// reach tetopath. A zero threshold leaves the gate off.
    #[test]
    fn kernel_carries_the_adaptive_gate_and_kernel_extras() {
        let dir = temp_dir("kernel-extras");
        let mut on = settings();
        on.adaptive_threshold = 0.05;
        on.rays.path_termination_power = 2.0;
        on.rays.adaptive_min_samples = 32;
        on.rays.ray_cone_filtering = true;
        let packet = build_packet(&[cube()], &on, &dir).expect("build");
        let scene: Value = serde_json::from_str(&packet.json).expect("json");
        let kernel = scene["items"]
            .as_array()
            .expect("items")
            .iter()
            .find(|i| i["type"] == "KernelSettings")
            .expect("kernel");
        assert_eq!(kernel["channels"]["adaptive"]["v"], true);
        let strength = kernel["channels"]["adaptiveStrength"]["v"]
            .as_f64()
            .expect("a number");
        assert!((strength - 0.05).abs() < 1e-6, "strength {strength}");
        assert_eq!(kernel["channels"]["adaptiveMinSamples"]["v"], 32);
        assert_eq!(kernel["channels"]["pathTerminationPower"]["v"], 2.0);
        assert_eq!(kernel["channels"]["rayConeFiltering"]["v"], true);

        // Noise Threshold 0 turns the gate off; tetopath still validates the
        // strength, so its own default is kept rather than a zero.
        let off = build_packet(&[cube()], &settings(), &dir).expect("build");
        let scene: Value = serde_json::from_str(&off.json).expect("json");
        let kernel = scene["items"]
            .as_array()
            .expect("items")
            .iter()
            .find(|i| i["type"] == "KernelSettings")
            .expect("kernel");
        assert_eq!(kernel["channels"]["adaptive"]["v"], false);
        let strength = kernel["channels"]["adaptiveStrength"]["v"]
            .as_f64()
            .expect("a number");
        assert!((strength - 0.33).abs() < 1e-6, "strength {strength}");
        assert_eq!(kernel["channels"]["adaptiveMinSamples"]["v"], 16);
        assert_eq!(kernel["channels"]["pathTerminationPower"]["v"], 0.0);
        assert_eq!(kernel["channels"]["rayConeFiltering"]["v"], false);
        fs::remove_dir_all(dir).ok();
    }

    /// S1 light votes and the firefly clamp reach KernelSettings only
    /// when they leave tetopath's defaults; an out-of-range strength is
    /// clamped into tetopath's (0, 1] instead of failing the render.
    #[test]
    fn kernel_carries_light_votes_and_the_firefly_clamp() {
        use operandi_core::render_settings::LightSampling;
        let dir = temp_dir("kernel-lights");
        let kernel_of = |cfg: &Settings| {
            let packet = build_packet(&[cube()], cfg, &dir).expect("build");
            let scene: Value = serde_json::from_str(&packet.json).expect("json");
            scene["items"]
                .as_array()
                .expect("items")
                .iter()
                .find(|i| i["type"] == "KernelSettings")
                .expect("kernel")
                .clone()
        };

        // Defaults: no light channels at all (tetopath's own defaults).
        let kernel = kernel_of(&settings());
        for key in [
            "light.sampling",
            "light.ai_update",
            "light.ai_update_strength",
            "clampFirefly",
        ] {
            assert!(kernel["channels"].get(key).is_none(), "{key}");
        }

        let mut on = settings();
        on.light_sampling = LightSampling::Ai;
        on.light_ai_update = false;
        on.light_ai_update_strength = 0.5;
        on.clamp_firefly = 25.0;
        let kernel = kernel_of(&on);
        assert_eq!(kernel["channels"]["light.sampling"]["v"], "ai");
        assert_eq!(kernel["channels"]["light.ai_update"]["v"], false);
        assert_eq!(kernel["channels"]["light.ai_update_strength"]["v"], 0.5);
        assert_eq!(kernel["channels"]["clampFirefly"]["v"], 25.0);

        // A hand-edited strength outside (0, 1] is clamped, never sent
        // raw for tetopath to refuse.
        on.light_ai_update_strength = 0.0;
        let kernel = kernel_of(&on);
        assert_eq!(kernel["channels"]["light.ai_update_strength"]["v"], 0.01);
        on.light_ai_update_strength = f64::NAN;
        let kernel = kernel_of(&on);
        assert_eq!(kernel["channels"]["light.ai_update_strength"]["v"], 0.25);
        fs::remove_dir_all(&dir).ok();
    }

    /// Q2: the Render Outputs' passes become tetopath's AOV mask; passes it
    /// has no channel for are reported by name, and material values are
    /// reported once.
    #[test]
    fn render_output_passes_become_the_aov_mask_and_report_the_rest() {
        let dir = temp_dir("aov-mask");
        let mut request = settings();
        request.passes = vec![
            Pass::Depth,
            Pass::Normal,
            Pass::DiffuseColor,
            Pass::DiffuseDirect,
            Pass::GlossyIndirect,
        ];
        request.values = vec![operandi_render::MaterialValue::Roughness];
        let packet = build_packet(&[cube()], &request, &dir).expect("build");
        let expected = crate::AovChannel::Depth.bit()
            | crate::AovChannel::Normal.bit()
            | crate::AovChannel::Albedo.bit();
        assert_eq!(packet.aov_mask, expected);
        let notes = packet.report.unsupported.join(" | ");
        assert!(notes.contains("Diffuse Direct"), "{notes}");
        assert!(notes.contains("Glossy Indirect"), "{notes}");
        assert!(notes.contains("material values"), "{notes}");

        let packet = build_packet(&[cube()], &settings(), &dir).expect("build");
        assert_eq!(packet.aov_mask, 0, "no outputs, no data passes");
        assert!(
            packet.report.unsupported.is_empty(),
            "{:?}",
            packet.report.unsupported
        );
        fs::remove_dir_all(dir).ok();
    }

    /// The camera item's film back and Lens Distortion reach the tetopath
    /// camera; an out-of-range distortion is clamped and reported.
    #[test]
    fn the_camera_item_carries_its_film_back_and_lens() {
        let dir = temp_dir("camera-lens");
        let mut settings = settings();
        settings.film_width_m = 0.05;
        settings.lens_distortion = 0.35;
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene: Value = serde_json::from_str(&packet.json).expect("json");
        let camera = scene["items"]
            .as_array()
            .expect("items")
            .iter()
            .find(|i| i["type"] == "Camera")
            .expect("camera");
        assert_eq!(camera["channels"]["filmWidth"]["v"], 50.0);
        assert_eq!(camera["channels"]["lensDistortion"]["v"], 0.35);
        assert!(packet.report.unsupported.is_empty());

        settings.lens_distortion = 3.0;
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene: Value = serde_json::from_str(&packet.json).expect("json");
        let camera = scene["items"]
            .as_array()
            .expect("items")
            .iter()
            .find(|i| i["type"] == "Camera")
            .expect("camera");
        assert_eq!(camera["channels"]["lensDistortion"]["v"], 1.0);
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|r| r.contains("Lens Distortion")),
            "{:?}",
            packet.report.unsupported
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn the_camera_carries_its_lens_shape_and_reports_the_parts_it_cannot_use() {
        let dir = temp_dir("camera-shape");
        let mut settings = settings();
        settings.lens = operandi_render::LensShape {
            aperture_aspect: 1.6,
            aperture_roundedness: 0.3,
            aperture_edge: 0.2,
            central_obstruction: 0.4,
            pixel_aspect: 1.5,
            perspective_correction: true,
            optical_vignette_distance: 0.1,
            optical_vignette_scale: 0.8,
            seidel_aberrations: true,
            spherical_aberration: 0.25,
            coma: -0.3,
            astigmatism: 0.4,
            field_curvature: -0.5,
            realistic_lens: false,
            lens_preset: operandi_core::camera_light::LensPreset::Petzval100mm,
        };
        let camera_channels = |settings: &Settings| {
            let packet = build_packet(&[cube()], settings, &dir).expect("build");
            let scene: Value = serde_json::from_str(&packet.json).expect("json");
            let camera = scene["items"]
                .as_array()
                .expect("items")
                .iter()
                .find(|i| i["type"] == "Camera")
                .expect("camera");
            (camera["channels"].clone(), packet.report)
        };

        // No Depth of Field: the aperture, pixel and perspective rows still
        // reach tetopath, but the optical vignette and Seidel terms are off
        // and reported (tetopath refuses them without a thin lens).
        let (channels, report) = camera_channels(&settings);
        assert_eq!(channels["apertureAspect"]["v"], 1.6);
        assert_eq!(channels["apertureRoundedness"]["v"], 0.3);
        assert_eq!(channels["apertureEdge"]["v"], 0.2);
        assert_eq!(channels["pixelAspectRatio"]["v"], 1.5);
        assert_eq!(channels["perspectiveCorrection"]["v"], true);
        assert!(channels.get("opticalVignetteDistance").is_none());
        assert!(channels.get("seidelAberrations").is_none());
        assert!(
            report
                .unsupported
                .iter()
                .any(|r| r.contains("Optical Vignette")),
            "{:?}",
            report.unsupported
        );
        assert!(
            report
                .unsupported
                .iter()
                .any(|r| r.contains("Seidel Aberrations")),
            "{:?}",
            report.unsupported
        );

        // Depth of Field on: the vignette, Seidel terms and a circular
        // aperture's obstruction are sent.
        settings.view.dof = Some(operandi_render::Dof {
            aperture_radius: 0.01,
            focus_distance: 4.0,
            blades: 0,
            blades_rotation: 0.0,
        });
        let (channels, report) = camera_channels(&settings);
        assert_eq!(channels["centralObstruction"]["v"], 0.4);
        assert_eq!(channels["opticalVignetteDistance"]["v"], 0.1);
        assert_eq!(channels["opticalVignetteScale"]["v"], 0.8);
        assert_eq!(channels["seidelAberrations"]["v"], true);
        assert_eq!(channels["sphericalAberration"]["v"], 0.25);
        assert_eq!(channels["coma"]["v"], -0.3);
        assert_eq!(channels["astigmatism"]["v"], 0.4);
        assert_eq!(channels["fieldCurvature"]["v"], -0.5);
        assert!(report.unsupported.is_empty(), "{:?}", report.unsupported);

        // A bladed aperture cannot take a central obstruction.
        settings.view.dof = Some(operandi_render::Dof {
            aperture_radius: 0.01,
            focus_distance: 4.0,
            blades: 5,
            blades_rotation: 0.0,
        });
        let (channels, report) = camera_channels(&settings);
        assert!(channels.get("centralObstruction").is_none());
        assert!(
            report
                .unsupported
                .iter()
                .any(|r| r.contains("Central Obstruction")),
            "{:?}",
            report.unsupported
        );

        // A hand-edited out-of-range value is clamped, not refused.
        settings.view.dof = None;
        settings.lens.pixel_aspect = 1000.0;
        let (channels, report) = camera_channels(&settings);
        assert_eq!(channels["pixelAspectRatio"]["v"], 100.0);
        assert!(
            report
                .unsupported
                .iter()
                .any(|r| r.contains("Pixel Aspect")),
            "{:?}",
            report.unsupported
        );
        fs::remove_dir_all(dir).ok();
    }

    /// World Lights Diffuse off clears the indirect aspect of every sky item,
    /// which is how Cycles hides the world from diffuse rays.
    #[test]
    fn world_lights_diffuse_clears_the_worlds_indirect_aspect() {
        let dir = temp_dir("world-diffuse");
        let mut settings = settings();
        settings.world = vec![EnvironmentLayer::flat([0.5; 3], 1.0)];
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let sky = item_of(&scene, "SkyLight");
        assert_eq!(sky["channels"]["aspects"]["v"], 0xF);

        settings.world_lights_diffuse = false;
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let sky = item_of(&scene, "SkyLight");
        // Camera (1), reflection (4) and refraction (8): indirect (2) gone.
        assert_eq!(sky["channels"]["aspects"]["v"], 0xD);

        // A layer that only claimed indirect has nothing left; the fallback
        // item is black, as the world is for Cycles' diffuse rays.
        let mut indirect_only = EnvironmentLayer::flat([0.5; 3], 1.0);
        indirect_only.visible = [false, true, false, false];
        settings.world = vec![indirect_only];
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let sky = item_of(&scene, "SkyLight");
        assert_eq!(sky["channels"]["skyColor"]["v"], json!([0.0, 0.0, 0.0]));
        assert_eq!(sky["channels"]["groundColor"]["v"], json!([0.0, 0.0, 0.0]));
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn bakes_the_transform_into_positions() {
        let dir = temp_dir("transform");
        let mut mesh = cube();
        // Translate +2 on X.
        mesh.transform = Some([1.0, 0.0, 0.0, 2.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0]);
        build_packet(&[mesh], &settings(), &dir).expect("build");
        let obj = fs::read_to_string(dir.join("mesh0.obj")).expect("obj");
        assert!(obj.contains("v 1.5 -0.5 -0.5"), "{obj}");
        fs::remove_dir_all(dir).ok();
    }

    fn shader_op(op: u32, value: [f32; 3]) -> operandi_render::ShaderOp {
        operandi_render::ShaderOp {
            op,
            mode: 0,
            a: -1,
            b: -1,
            fac: -1,
            value,
            image: -1,
            xform: [0.0; 12],
        }
    }

    /// A surface with every Principled input left at its Cycles default
    /// (no node): the tests then add the constants they care about.
    fn plain_shader() -> RenderShader {
        use operandi_core::shader_eval::Context;
        let ctx = Context {
            item: 1,
            ancestors: &[],
            material: "Default",
            part: None,
            sets: &[],
            locators: &[],
        };
        let principled = operandi_core::shader_tree::ShaderTree::default()
            .evaluate(&ctx)
            .principled();
        let mut shader =
            RenderShader::compile(&principled, &operandi_core::scene::Scene::default());
        shader.ops.clear();
        shader.inputs.fill(-1);
        shader
    }

    #[test]
    fn reports_non_constant_material_inputs() {
        let dir = temp_dir("material");
        let mut mesh = cube();
        let mut shader = plain_shader();
        // A node that is not a plain constant drives Base Color.
        shader.inputs[Input::BaseColor as usize] = 0;
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::NORMAL, [0.0; 3]));
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("Base Color")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    /// Specular Ior Level is an amount (0.5 default); tetopath's `specular`
    /// is dielectric F0 (0.04 at 0.5). Writing the amount straight across
    /// makes the surface far too reflective.
    #[test]
    fn specular_is_written_as_f0() {
        let dir = temp_dir("specular-f0");
        let mut mesh = cube();
        let mut shader = plain_shader();
        let level = shader.ops.len() as i32;
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [0.5; 3]));
        shader.inputs[Input::SpecularIorLevel as usize] = level;
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh.clone()], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let material = item_of(&scene, "Material");
        let specular = material["channels"]["specular"]["v"]
            .as_f64()
            .expect("a number");
        assert!(
            (specular - operandi_core::material::specular_reflectance(0.5)).abs() < 1e-9,
            "{specular}"
        );

        // The settings' default material (no shader) takes the same path.
        mesh.shader = None;
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let material = item_of(&scene, "Material");
        let specular = material["channels"]["specular"]["v"]
            .as_f64()
            .expect("a number");
        assert!(
            (specular - operandi_core::material::specular_reflectance(0.5)).abs() < 1e-9,
            "{specular}"
        );
        fs::remove_dir_all(dir).ok();
    }

    /// Metallic is a blend, not a model switch: a half-metal surface keeps
    /// its albedo and diffuse lobe instead of snapping to Metal.
    #[test]
    fn metallic_is_a_blend_not_a_model_switch() {
        let dir = temp_dir("metallic-blend");
        let mut mesh = cube();
        let mut shader = plain_shader();
        let node = shader.ops.len() as i32;
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [0.4; 3]));
        shader.inputs[Input::Metallic as usize] = node;
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let material = item_of(&scene, "Material");
        assert_eq!(material["channels"]["model"]["v"], "Specular");
        let metalness = material["channels"]["metalness"]["v"].as_f64().unwrap();
        assert!((metalness - 0.4).abs() < 1e-6, "{metalness}");
        assert!(packet.report.unsupported.is_empty(), "{:?}", packet.report);
        fs::remove_dir_all(dir).ok();
    }

    /// Specular Tint colours the dielectric F0; white is neutral.
    #[test]
    fn specular_tint_colours_the_dielectric_f0() {
        let dir = temp_dir("specular-tint");
        let mut mesh = cube();
        let mut shader = plain_shader();
        let node = shader.ops.len() as i32;
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [0.2, 0.5, 0.8]));
        shader.inputs[Input::SpecularTint as usize] = node;
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let material = item_of(&scene, "Material");
        let tint = colour_of(material, "specularColor");
        for (got, want) in tint.iter().zip([0.2, 0.5, 0.8]) {
            assert!((got - want).abs() < 1e-6, "{tint:?}");
        }
        fs::remove_dir_all(dir).ok();
    }

    /// A see-through layer maps to tetopath's transmission: a Transparent
    /// layer passes straight through (IOR 1), Glass bends by its own index,
    /// and the tint travels as transmissionColor.
    #[test]
    fn a_see_through_layer_becomes_transmission() {
        let dir = temp_dir("see-through");
        let mut mesh = cube();
        let mut shader = plain_shader();
        let set = |shader: &mut RenderShader, input: Input, value: [f32; 3]| {
            let node = shader.ops.len() as i32;
            shader
                .ops
                .push(shader_op(operandi_render::ShaderOp::CONST, value));
            shader.inputs[input as usize] = node;
        };
        shader.transparency_mode = 1;
        let amount = shader.ops.len() as i32;
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [0.5; 3]));
        shader.transparency_amount = amount;
        let tint = shader.ops.len() as i32;
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [0.9, 1.0, 1.0]));
        shader.transparency_color = tint;
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let material = item_of(&scene, "Material");
        let transmission = material["channels"]["transmission"]["v"].as_f64().unwrap();
        assert!((transmission - 0.5).abs() < 1e-6, "{transmission}");
        assert_eq!(material["channels"]["ior"]["v"], 1.0);
        let colour = colour_of(material, "transmissionColor");
        for (got, want) in colour.iter().zip([0.9, 1.0, 1.0]) {
            assert!((got - want).abs() < 1e-6, "{colour:?}");
        }

        // Glass keeps its own index and bends the ray.
        let mut shader = plain_shader();
        shader.transparency_mode = 2;
        let amount = shader.ops.len() as i32;
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [0.75; 3]));
        shader.transparency_amount = amount;
        let tint = shader.ops.len() as i32;
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [1.0; 3]));
        shader.transparency_color = tint;
        let ior = shader.ops.len() as i32;
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [1.45; 3]));
        shader.refraction_ior = ior;
        set(&mut shader, Input::Ior, [1.45; 3]);
        let mut mesh = cube();
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let material = item_of(&scene, "Material");
        let ior = material["channels"]["ior"]["v"].as_f64().unwrap();
        assert!((ior - 1.45).abs() < 1e-6, "{ior}");
        fs::remove_dir_all(dir).ok();
    }

    /// OpenPBR's coat IOR, sheen tint and dispersion are the same quantities
    /// on both sides: the packet writes them straight across.
    #[test]
    fn coat_ior_sheen_tint_and_dispersion_reach_their_channels() {
        let dir = temp_dir("openpbr-channels");
        let mut mesh = cube();
        let mut shader = plain_shader();
        // A plain constant on an input is what Cycles renders for it too.
        let set = |shader: &mut RenderShader, input: Input, value: [f32; 3]| {
            let node = shader.ops.len() as i32;
            shader
                .ops
                .push(shader_op(operandi_render::ShaderOp::CONST, value));
            shader.inputs[input as usize] = node;
        };
        set(&mut shader, Input::CoatWeight, [1.0; 3]);
        set(&mut shader, Input::CoatIor, [2.5; 3]);
        set(&mut shader, Input::SheenWeight, [1.0; 3]);
        set(&mut shader, Input::SheenTint, [0.2, 0.4, 0.6]);
        set(&mut shader, Input::TransmissionWeight, [1.0; 3]);
        set(&mut shader, Input::DispersionScale, [0.5; 3]);
        set(&mut shader, Input::DispersionAbbe, [55.0; 3]);
        mesh.shader = Some(shader);

        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let material = item_of(&scene, "Material");
        assert_eq!(material["channels"]["coatIor"]["v"], 2.5);
        let tint = colour_of(material, "sheenColor");
        for (got, want) in tint.iter().zip([0.2, 0.4, 0.6]) {
            assert!((got - want).abs() < 1e-6, "{tint:?}");
        }
        assert_eq!(material["channels"]["dispersionMode"]["v"], "Abbe");
        assert_eq!(material["channels"]["dispersion"]["v"], 55.0);
        assert_eq!(material["channels"]["dispersionScale"]["v"], 0.5);
        assert!(packet.report.unsupported.is_empty(), "{:?}", packet.report);
        fs::remove_dir_all(dir).ok();
    }

    /// tetopath's round edges are the same metres Operandi stores for the
    /// Cycles Bevel normal, and the roundness row picks the profile; a zero
    /// width writes no channel.
    #[test]
    fn rounded_edges_reach_their_channels() {
        let dir = temp_dir("round-edges");
        let mut mesh = cube();
        let mut shader = plain_shader();
        shader.rounded_edge = 0.05;
        shader.rounded_edge_roundness = 0.35;
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let material = item_of(&scene, "Material");
        let round = material["channels"]["roundEdges"]["v"].as_f64().unwrap();
        assert!((round - 0.05).abs() < 1e-6, "{round}");
        let profile = material["channels"]["roundEdgesRoundness"]["v"]
            .as_f64()
            .unwrap();
        assert!((profile - 0.35).abs() < 1e-6, "{profile}");

        let mut mesh = cube();
        let mut shader = plain_shader();
        shader.rounded_edge = 0.0;
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let material = item_of(&scene, "Material");
        assert!(
            material["channels"].get("roundEdges").is_none(),
            "a zero width must not write the channel"
        );
        fs::remove_dir_all(dir).ok();
    }

    /// OpenPBR's coat darkening reaches tetopath's channel as stored: 1
    /// (the default, matching Cycles' always-darken) stays 1, and a
    /// fraction survives.
    #[test]
    fn coat_darkening_reaches_its_channel() {
        use operandi_core::shader_tree::ShaderTree;

        let build = |darkening: Option<f64>| {
            let mut mesh = cube();
            let ctx = operandi_core::shader_eval::Context {
                item: 1,
                ancestors: &[],
                material: "Default",
                part: None,
                sets: &[],
                locators: &[],
            };
            let mut tree = ShaderTree::default();
            if let Some(value) = darkening {
                for node in &mut tree.nodes {
                    if let operandi_core::shader_tree::NodeKind::Material(m) = &mut node.kind {
                        m.openpbr.coat_darkening = value;
                    }
                }
            }
            let shader = RenderShader::compile(
                &tree.evaluate(&ctx).principled(),
                &operandi_core::scene::Scene::default(),
            );
            mesh.shader = Some(shader);
            mesh
        };
        for (want, deep) in [(1.0f64, None), (0.3, Some(0.3))] {
            let dir = temp_dir(if deep.is_some() {
                "coat-darkening"
            } else {
                "coat-darkening-default"
            });
            let mesh = build(deep);
            let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
            let scene = scene_json(&packet);
            let material = item_of(&scene, "Material");
            let got = material["channels"]["coatDarkening"]["v"]
                .as_f64()
                .expect("a number");
            // The channel is a float, so 0.3 comes back at f32 precision.
            assert!((got - want).abs() < 1e-6, "{got} != {want}");
            fs::remove_dir_all(dir).ok();
        }
    }

    /// A non-white Coat Tint has no channel in tetopath and is reported;
    /// Diffuse Roughness reaches its own channels, so the diffuse lobe becomes
    /// Oren-Nayar and the glossy roughness is untouched.
    #[test]
    fn a_coat_tint_is_reported_and_diffuse_roughness_selects_oren_nayar() {
        let dir = temp_dir("openpbr-reports");
        let mut mesh = cube();
        let mut shader = plain_shader();
        let set = |shader: &mut RenderShader, input: Input, value: [f32; 3]| {
            let node = shader.ops.len() as i32;
            shader
                .ops
                .push(shader_op(operandi_render::ShaderOp::CONST, value));
            shader.inputs[input as usize] = node;
        };
        set(&mut shader, Input::CoatWeight, [1.0; 3]);
        set(&mut shader, Input::CoatTint, [0.5, 1.0, 1.0]);
        set(&mut shader, Input::DiffuseRoughness, [0.4; 3]);
        mesh.shader = Some(shader);

        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let notes = &packet.report.unsupported;
        assert!(notes.iter().any(|n| n.contains("Coat Tint")), "{notes:?}");
        assert!(
            !notes.iter().any(|n| n.contains("Diffuse Roughness")),
            "diffuse roughness is applied now: {notes:?}"
        );
        let scene = scene_json(&packet);
        let material = item_of(&scene, "Material");
        assert_eq!(
            material["channels"]["diffuseModel"]["v"],
            serde_json::json!("OrenNayar")
        );
        let got = material["channels"]["diffuseRoughness"]["v"]
            .as_f64()
            .expect("a number");
        assert!((got - 0.4).abs() < 1e-6, "{got} != 0.4");
        fs::remove_dir_all(dir).ok();
    }

    /// tetopath's `diffuseRoughness` is inline-only, so a texture or node on
    /// Diffuse Roughness is reported and the lobe stays Lambert rather than
    /// drawing the wrong sigma.
    #[test]
    fn a_textured_diffuse_roughness_is_reported_and_stays_lambert() {
        let dir = temp_dir("diffuse-roughness-texture");
        let mut mesh = cube();
        let mut shader = plain_shader();
        let image = push_image(&mut shader, "/textures/diffuse.png", false, 0, -1);
        shader.inputs[Input::DiffuseRoughness as usize] = image;
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|n| n.contains("Diffuse Roughness")),
            "{:?}",
            packet.report
        );
        let scene = scene_json(&packet);
        let material = item_of(&scene, "Material");
        assert!(
            material["channels"].get("diffuseModel").is_none(),
            "the lobe stays Lambert"
        );
        fs::remove_dir_all(dir).ok();
    }

    /// tetopath's specular texture is sampled as F0; it has no remap from an
    /// amount, so an image on Specular Ior Level is reported and the
    /// constant F0 stays. (A Checker/Noise amount folds zone by zone; see
    /// `a_checker_specular_amount_folds_to_f0`.)
    #[test]
    fn a_specular_texture_is_reported_and_not_linked() {
        let dir = temp_dir("specular-texture");
        let mut mesh = cube();
        let mut shader = plain_shader();
        let image = push_image(&mut shader, "/textures/specular.png", false, 0, -1);
        shader.inputs[Input::SpecularIorLevel as usize] = image;
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("Specular Ior Level")),
            "{:?}",
            packet.report
        );
        let scene = scene_json(&packet);
        assert!(
            scene["links"]
                .as_array()
                .unwrap()
                .iter()
                .all(|l| l["to"]["channel"] != "specular"),
            "{scene}"
        );
        assert!(
            scene["items"]
                .as_array()
                .unwrap()
                .iter()
                .all(|i| i["type"] != "TexImage"),
            "{scene}"
        );
        fs::remove_dir_all(dir).ok();
    }

    /// A Checker on Specular Ior Level: each zone amount folds through
    /// `specular_reflectance` (the constant path's curve) and the texture
    /// links into tetopath's `specular` channel as F0.
    #[test]
    fn a_checker_specular_amount_folds_to_f0() {
        let dir = temp_dir("specular-checker");
        // Square, axis Z, no transition; zones 0.25 and 0.5 as amounts.
        let params = [0., 2., 0., 0., 0., 0., 0., 0., 0., 0., 0., 0.];
        let mut mesh = procedural_mesh(pattern_op(0, params, -1), [0.25; 3], [0.5; 3]);
        let shader = mesh.shader.as_mut().expect("shader");
        shader.inputs[Input::BaseColor as usize] = -1;
        shader.inputs[Input::SpecularIorLevel as usize] = 4;
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let checker = item_of(&scene, "TexChecker");
        let near = |a: [f64; 3], b: [f64; 3]| a.iter().zip(b).all(|(x, y)| (x - y).abs() < 1e-9);
        // tetopath's even cells take colorA, which is Operandi's zone 2
        // (amount 0.5 → F0 0.04); colorB is zone 1 (0.25 → 0.02).
        assert!(near(colour_of(checker, "colorA"), [0.04; 3]), "{checker}");
        assert!(near(colour_of(checker, "colorB"), [0.02; 3]), "{checker}");
        let link = scene["links"]
            .as_array()
            .unwrap()
            .iter()
            .find(|l| l["to"]["channel"] == "specular")
            .expect("specular link");
        assert_eq!(link["from"]["node"], checker["id"]);
        assert!(
            !packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("constant F0 is used")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    /// A Noise on Specular Ior Level folds its zones the same way; amounts
    /// over 50 % blend in F0 in tetopath (the curve bends), which the report
    /// states.
    #[test]
    fn a_noise_specular_amount_folds_to_f0_with_the_bend_noted() {
        let dir = temp_dir("specular-noise");
        let params = [0., 0., 4., 2., 0.5, 0., 0., 0., 0., 0., 0., 0.];
        let mut mesh = procedural_mesh(pattern_op(3, params, -1), [0.1; 3], [0.9; 3]);
        let shader = mesh.shader.as_mut().expect("shader");
        shader.inputs[Input::BaseColor as usize] = -1;
        shader.inputs[Input::SpecularIorLevel as usize] = 4;
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let noise = item_of(&scene, "TexNoise");
        let near = |a: [f64; 3], b: [f64; 3]| a.iter().zip(b).all(|(x, y)| (x - y).abs() < 1e-6);
        assert!(near(
            colour_of(noise, "colorA"),
            [specular_reflectance(0.1); 3]
        ));
        assert!(
            near(colour_of(noise, "colorB"), [specular_reflectance(0.9); 3]),
            "colorB {:?} want {}",
            colour_of(noise, "colorB"),
            specular_reflectance(0.9)
        );
        let link = scene["links"]
            .as_array()
            .unwrap()
            .iter()
            .find(|l| l["to"]["channel"] == "specular")
            .expect("specular link");
        assert_eq!(link["from"]["node"], noise["id"]);
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("blend in F0")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    /// Adds an `IMAGE_COLOR` op reading `path` to `shader` and returns its
    /// node index.
    fn push_image(
        shader: &mut RenderShader,
        path: &str,
        raw: bool,
        extension: u32,
        vector: i32,
    ) -> i32 {
        let image = shader.images.len();
        shader.images.push(path.into());
        shader.image_filters.push(1);
        shader.image_raw.push(u32::from(raw));
        shader.image_vectors.push(vector);
        shader.image_extensions.push(extension);
        let mut op = shader_op(operandi_render::ShaderOp::IMAGE_COLOR, [0.0; 3]);
        op.image = image as i32;
        shader.ops.push(op);
        (shader.ops.len() - 1) as i32
    }

    fn scene_json(packet: &ScenePacket) -> Value {
        serde_json::from_str(&packet.json).expect("json")
    }

    fn item_of<'a>(scene: &'a Value, kind: &str) -> &'a Value {
        scene["items"]
            .as_array()
            .expect("items")
            .iter()
            .find(|i| i["type"] == kind)
            .unwrap_or_else(|| panic!("no {kind} item: {scene}"))
    }

    /// An item's colour channel, as numbers (the packet writes f32 values).
    fn colour_of(item: &Value, channel: &str) -> [f64; 3] {
        item["channels"][channel]["v"]
            .as_array()
            .unwrap_or_else(|| panic!("no {channel} colour: {item}"))
            .iter()
            .map(|v| v.as_f64().expect("a number"))
            .collect::<Vec<_>>()
            .try_into()
            .expect("three components")
    }

    #[test]
    fn base_colour_image_becomes_a_tex_image_and_link() {
        let dir = temp_dir("albedo-image");
        let mut mesh = cube();
        let mut shader = plain_shader();
        let node = push_image(&mut shader, "/textures/stone.png", false, 0, -1);
        shader.inputs[Input::BaseColor as usize] = node;
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let texture = item_of(&scene, "TexImage");
        assert_eq!(texture["channels"]["file"]["v"], "/textures/stone.png");
        assert_eq!(texture["channels"]["wrap"]["v"], "Repeat");
        assert_eq!(texture["channels"]["colorSpace"]["v"], "sRGB");
        assert_eq!(texture["channels"]["projection"]["v"], "UV");
        assert_eq!(texture["channels"]["scale"]["v"], json!([1.0, 1.0, 1.0]));
        assert_eq!(
            texture["channels"]["offset"]["v"],
            json!([0.0, 0.0, 0.0]),
            "a plain UV lookup needs no offset"
        );
        let material = item_of(&scene, "Material");
        let link = scene["links"]
            .as_array()
            .unwrap()
            .iter()
            .find(|l| l["to"]["channel"] == "albedo")
            .expect("albedo link");
        assert_eq!(link["from"]["node"], texture["id"]);
        assert_eq!(link["to"]["item"], material["id"]);
        assert!(packet.report.unsupported.is_empty(), "{:?}", packet.report);
        fs::remove_dir_all(dir).ok();
    }

    /// A Node Material kept as a tetopath graph writes its items and links
    /// into the packet as they are; the root Material takes the packet's
    /// material name so the shape's `material` channel finds it.
    #[test]
    fn a_tetopath_graph_becomes_packet_items_and_links() {
        let dir = temp_dir("tetograph");
        let graph: operandi_core::tetograph::Tetograph = serde_json::from_value(json!({
            "root": 7,
            "items": [
                {"id": 7, "name": "Steel", "type": "Material", "channels": {
                    "model": {"type": "string", "v": "Metal"},
                    "roughness": {"type": "float", "v": 0.2}
                }},
                {"id": 3, "name": "steelImage", "type": "TexImage", "channels": {
                    "file": {"type": "string", "v": "/textures/steel.png"}
                }}
            ],
            "links": [
                {"from": {"node": 3, "channel": "output"},
                 "to": {"item": 7, "channel": "albedo"}}
            ]
        }))
        .unwrap();
        graph.validate().unwrap();
        let mut mesh = cube();
        let mut shader = plain_shader();
        shader.tetograph = Some(std::sync::Arc::new(graph));
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        assert!(packet.report.unsupported.is_empty(), "{:?}", packet.report);
        let scene = scene_json(&packet);
        let material = item_of(&scene, "Material");
        assert_eq!(material["name"], "mat0");
        assert_eq!(material["channels"]["model"]["v"], "Metal");
        assert_eq!(material["channels"]["roughness"]["v"], 0.2);
        let texture = item_of(&scene, "TexImage");
        assert_eq!(texture["name"], "mat0/steelImage");
        assert_eq!(texture["channels"]["file"]["v"], "/textures/steel.png");
        let link = scene["links"]
            .as_array()
            .unwrap()
            .iter()
            .find(|l| l["to"]["channel"] == "albedo")
            .expect("albedo link");
        assert_eq!(link["from"]["node"], texture["id"]);
        assert_eq!(link["to"]["item"], material["id"]);
        // The graph's ids are local; the packet renumbers them.
        assert_ne!(material["id"].as_u64(), Some(7));
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn roughness_image_is_linear_and_carries_the_uv_transform() {
        let dir = temp_dir("roughness-image");
        let mut mesh = cube();
        let mut shader = plain_shader();
        // A UV Map node scales 2 x 3 and rotates a quarter turn.
        shader.ops.push(shader_op(
            operandi_render::ShaderOp::UV,
            [2.0, 3.0, std::f32::consts::FRAC_PI_2],
        ));
        let node = push_image(&mut shader, "/textures/rough.jpg", true, 1, 0);
        shader.inputs[Input::Roughness as usize] = node;
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let texture = item_of(&scene, "TexImage");
        assert_eq!(texture["channels"]["colorSpace"]["v"], "Linear");
        assert_eq!(texture["channels"]["wrap"]["v"], "Clamp");
        assert_eq!(texture["channels"]["scale"]["v"], json!([2.0, 3.0, 1.0]));
        // tetopath's V flip negates the turn and moves it to the flipped
        // origin, so the two lookups must agree on every UV point.
        let scale = [2.0f64, 3.0];
        let turn = std::f64::consts::FRAC_PI_2;
        let given_scale = texture["channels"]["scale"]["v"].as_array().unwrap();
        let given_offset = texture["channels"]["offset"]["v"].as_array().unwrap();
        let given_turn = texture["channels"]["rotation"]["v"][2]
            .as_f64()
            .unwrap()
            .to_radians();
        for (u, v) in [(0.0, 0.0), (0.25, 0.5), (1.0, 1.0), (0.8, 0.1)] {
            // Cycles: p' = R(turn) · (p · scale), sampled V-up.
            let x = u * scale[0];
            let y = v * scale[1];
            let cycles = [
                x * turn.cos() - y * turn.sin(),
                x * turn.sin() + y * turn.cos(),
            ];
            // tetopath: q' = R(given_turn) · (q · given_scale) + offset,
            // sampled V-down (top-left origin).
            let q = [
                u * given_scale[0].as_f64().unwrap(),
                (1.0 - v) * given_scale[1].as_f64().unwrap(),
            ];
            let here = [
                q[0] * given_turn.cos() - q[1] * given_turn.sin()
                    + given_offset[0].as_f64().unwrap(),
                q[0] * given_turn.sin()
                    + q[1] * given_turn.cos()
                    + given_offset[1].as_f64().unwrap(),
            ];
            assert!(
                (here[0] - cycles[0]).abs() < 1e-5,
                "u {u} v {v}: {here:?} vs {cycles:?}"
            );
            assert!(
                (here[1] - (1.0 - cycles[1])).abs() < 1e-5,
                "u {u} v {v}: {here:?} vs {cycles:?}"
            );
        }
        let link = scene["links"]
            .as_array()
            .unwrap()
            .iter()
            .find(|l| l["to"]["channel"] == "roughness")
            .expect("roughness link");
        assert_eq!(link["from"]["node"], texture["id"]);
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_tiling_node_sets_the_wrap_when_both_axes_agree() {
        use operandi_core::texture_locator::Tiling;
        let dir = temp_dir("tiling");
        let mut mesh = cube();
        let mut shader = plain_shader();
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::UV, [1.0, 1.0, 0.0]));
        let mut tile = shader_op(operandi_render::ShaderOp::TILE, [0.0; 3]);
        tile.a = 0;
        tile.mode = operandi_render::tile_code(Tiling::Edge)
            | operandi_render::tile_code(Tiling::Edge) << 2;
        shader.ops.push(tile);
        let node = push_image(&mut shader, "/textures/tile.tga", false, 0, 1);
        shader.inputs[Input::BaseColor as usize] = node;
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        assert_eq!(
            item_of(&scene, "TexImage")["channels"]["wrap"]["v"],
            "Clamp"
        );
        fs::remove_dir_all(dir).ok();
    }

    /// Adds the `LUMA` wrapper the shader tree puts around a scalar
    /// channel's image, and returns its node index.
    fn push_luma(shader: &mut RenderShader, node: i32) -> i32 {
        let mut op = shader_op(operandi_render::ShaderOp::LUMA, [0.0; 3]);
        op.a = node;
        shader.ops.push(op);
        (shader.ops.len() - 1) as i32
    }

    #[test]
    fn a_bump_map_becomes_a_bump_texture_with_its_amplitude() {
        let dir = temp_dir("bump-map");
        let mut mesh = cube();
        let mut shader = plain_shader();
        let image = push_image(&mut shader, "/textures/height.png", true, 0, -1);
        let height = push_luma(&mut shader, image);
        // The folded bump is `height × Bump Amplitude`:
        // MIX(Multiply, 1, height, 0.005).
        let one = shader.ops.len() as i32;
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [1.0; 3]));
        let amplitude = shader.ops.len() as i32;
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [0.005; 3]));
        let mut multiply = shader_op(operandi_render::ShaderOp::MIX, [0.0; 3]);
        multiply.mode = Mix::Multiply.cycles_code();
        multiply.fac = one;
        multiply.a = height;
        multiply.b = amplitude;
        shader.ops.push(multiply);
        shader.bump = (shader.ops.len() - 1) as i32;
        mesh.shader = Some(shader);

        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let material = item_of(&scene, "Material");
        let bump_height = material["channels"]["bumpHeight"]["v"]
            .as_f64()
            .expect("a number");
        assert!((bump_height - 0.005).abs() < 1e-9, "{bump_height}");
        let texture = item_of(&scene, "TexImage");
        assert_eq!(texture["channels"]["file"]["v"], "/textures/height.png");
        // Relief images are raw: a height map must not be sRGB-decoded.
        assert_eq!(texture["channels"]["colorSpace"]["v"], "Linear");
        assert_eq!(texture["channels"]["projection"]["v"], "UV");
        let link = scene["links"]
            .as_array()
            .unwrap()
            .iter()
            .find(|l| l["to"]["channel"] == "bump")
            .expect("bump link");
        assert_eq!(link["from"]["node"], texture["id"]);
        assert!(packet.report.unsupported.is_empty(), "{:?}", packet.report);
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_normal_map_becomes_a_normal_texture_and_scale() {
        let dir = temp_dir("normal-map");
        let mut mesh = cube();
        let mut shader = plain_shader();
        let image = push_image(&mut shader, "/textures/normal.png", true, 0, -1);
        shader.normal_map = image;
        mesh.shader = Some(shader);

        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let material = item_of(&scene, "Material");
        assert_eq!(material["channels"]["normalScale"]["v"], 1.0);
        let texture = item_of(&scene, "TexImage");
        assert_eq!(texture["channels"]["file"]["v"], "/textures/normal.png");
        assert_eq!(texture["channels"]["colorSpace"]["v"], "Linear");
        let link = scene["links"]
            .as_array()
            .unwrap()
            .iter()
            .find(|l| l["to"]["channel"] == "normal")
            .expect("normal link");
        assert_eq!(link["from"]["node"], texture["id"]);
        assert!(packet.report.unsupported.is_empty(), "{:?}", packet.report);
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_clear_coat_follows_the_relief_by_clearcoat_bump() {
        let dir = temp_dir("coat-relief");
        let mut mesh = cube();
        let mut shader = plain_shader();
        let image = push_image(&mut shader, "/textures/height.png", true, 0, -1);
        let height = push_luma(&mut shader, image);
        let one = shader.ops.len() as i32;
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [1.0; 3]));
        let amplitude = shader.ops.len() as i32;
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [0.005; 3]));
        let mut multiply = shader_op(operandi_render::ShaderOp::MIX, [0.0; 3]);
        multiply.mode = Mix::Multiply.cycles_code();
        multiply.fac = one;
        multiply.a = height;
        multiply.b = amplitude;
        shader.ops.push(multiply);
        shader.bump = (shader.ops.len() - 1) as i32;
        // A full coat that follows the base relief by half.
        let coat = shader.ops.len() as i32;
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [1.0; 3]));
        shader.inputs[Input::CoatWeight as usize] = coat;
        shader.coat_bump = 0.5;
        mesh.shader = Some(shader);

        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let material = item_of(&scene, "Material");
        let coat_height = material["channels"]["coatingBumpHeight"]["v"]
            .as_f64()
            .expect("a number");
        assert!((coat_height - 0.0025).abs() < 1e-9, "{coat_height}");
        let texture = item_of(&scene, "TexImage");
        let link = scene["links"]
            .as_array()
            .unwrap()
            .iter()
            .find(|l| l["to"]["channel"] == "coatingBump")
            .expect("coatingBump link");
        assert_eq!(link["from"]["node"], texture["id"]);
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn relief_tetopath_cannot_take_is_reported_and_left_flat() {
        let dir = temp_dir("relief-refused");
        let mut mesh = cube();
        let mut shader = plain_shader();
        // A procedural bump (object coordinates) and a constant normal:
        // tetopath needs one UV-mapped image for either.
        shader.bump = {
            shader
                .ops
                .push(shader_op(operandi_render::ShaderOp::PATTERN, [0.0; 3]));
            (shader.ops.len() - 1) as i32
        };
        shader.normal_map = {
            shader
                .ops
                .push(shader_op(operandi_render::ShaderOp::CONST, [0.5, 0.5, 1.0]));
            (shader.ops.len() - 1) as i32
        };
        shader.displacement = {
            shader
                .ops
                .push(shader_op(operandi_render::ShaderOp::CONST, [0.1; 3]));
            (shader.ops.len() - 1) as i32
        };
        mesh.shader = Some(shader);

        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let notes = &packet.report.unsupported;
        assert!(
            notes.iter().any(|n| n.contains("Bump is driven by")),
            "{notes:?}"
        );
        assert!(
            notes.iter().any(|n| n.contains("Normal is a constant")),
            "{notes:?}"
        );
        assert!(
            notes
                .iter()
                .any(|n| n.contains("displacement is driven by")),
            "{notes:?}"
        );
        let scene = scene_json(&packet);
        let material = item_of(&scene, "Material");
        assert!(material["channels"].get("bumpHeight").is_none());
        assert!(material["channels"].get("normalScale").is_none());
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn mixed_axis_tiling_is_reported_and_the_constant_stays() {
        use operandi_core::texture_locator::Tiling;
        let dir = temp_dir("mixed-tiling");
        let mut mesh = cube();
        let mut shader = plain_shader();
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::UV, [1.0, 1.0, 0.0]));
        let mut tile = shader_op(operandi_render::ShaderOp::TILE, [0.0; 3]);
        tile.a = 0;
        tile.mode = operandi_render::tile_code(Tiling::Repeat)
            | operandi_render::tile_code(Tiling::Mirror) << 2;
        shader.ops.push(tile);
        let node = push_image(&mut shader, "/textures/tile.png", false, 0, 1);
        shader.inputs[Input::BaseColor as usize] = node;
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        assert!(
            scene["items"]
                .as_array()
                .unwrap()
                .iter()
                .all(|i| i["type"] != "TexImage")
        );
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("per axis")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn an_image_on_a_channel_tetopath_cannot_link_is_reported() {
        let dir = temp_dir("metallic-image");
        let mut mesh = cube();
        let mut shader = plain_shader();
        let node = push_image(&mut shader, "/textures/metal.png", true, 0, -1);
        shader.inputs[Input::Metallic as usize] = node;
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        assert!(
            scene["items"]
                .as_array()
                .unwrap()
                .iter()
                .all(|i| i["type"] != "TexImage")
        );
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("Metallic")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn an_image_alpha_lookup_is_reported_and_the_constant_stays() {
        let dir = temp_dir("alpha-image");
        let mut mesh = cube();
        let mut shader = plain_shader();
        let node = push_image(&mut shader, "/textures/mask.png", true, 0, -1);
        // The op reads the image's alpha rather than its colour.
        shader.ops[node as usize].op = operandi_render::ShaderOp::IMAGE_ALPHA;
        shader.inputs[Input::BaseColor as usize] = node;
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        assert!(
            scene["items"]
                .as_array()
                .unwrap()
                .iter()
                .all(|i| i["type"] != "TexImage")
        );
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("alpha")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn an_image_blended_at_less_than_full_opacity_is_reported() {
        let dir = temp_dir("half-image");
        let mut mesh = cube();
        let mut shader = plain_shader();
        let image = push_image(&mut shader, "/textures/half.png", false, 0, -1);
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [0.2; 3]));
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [0.5; 3]));
        // 50 % of the image over the channel's constant.
        shader.ops.push(mix_op(2, 1, image));
        shader.inputs[Input::BaseColor as usize] = 3;
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        assert!(
            scene["items"]
                .as_array()
                .unwrap()
                .iter()
                .all(|i| i["type"] != "TexImage")
        );
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("less than full opacity")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_non_bilinear_image_filter_is_stated() {
        let dir = temp_dir("filter");
        let mut mesh = cube();
        let mut shader = plain_shader();
        let node = push_image(&mut shader, "/textures/nearest.png", false, 0, -1);
        shader.image_filters[0] = 0;
        shader.inputs[Input::BaseColor as usize] = node;
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("non-bilinear")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_real_image_layer_compiles_to_a_tex_image() {
        use operandi_core::scene::Scene;
        use operandi_core::shader_eval::Context;
        use operandi_core::shader_tree::{NewLayer, NodeKind, ShaderTree, TextureSource};

        let dir = temp_dir("real-layer");
        let mut scene = Scene::default();
        let image = scene.image_for_path("/textures/real.png", 4, 4).unwrap();
        let mut tree = ShaderTree::default();
        let layer = tree.add(NewLayer::ImageMap, None).unwrap();
        let node = tree.nodes.iter_mut().find(|n| n.id == layer).unwrap();
        if let NodeKind::Texture(t) = &mut node.kind
            && let TextureSource::ImageMap { image: slot, .. } = &mut t.source
        {
            *slot = Some(image);
        }
        let principled = tree
            .evaluate(&Context {
                item: 1,
                ancestors: &[],
                material: "Default",
                part: None,
                sets: &[],
                locators: &[],
            })
            .principled();
        let shader = RenderShader::compile(&principled, &scene);
        // The panel's usual layer (100 % opacity over the base) compiles to a
        // `MIX(alpha, constant, image)`; the packet looks through that shape,
        // so the slice works on the real layer chain, not only hand-built ops.
        let base = shader.inputs[Input::BaseColor as usize];
        assert!(base >= 0, "Base Color should be the image layer");
        assert_eq!(shader.ops[base as usize].op, ShaderOp::MIX);

        let mut mesh = cube();
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let document = scene_json(&packet);
        let texture = item_of(&document, "TexImage");
        assert_eq!(texture["channels"]["file"]["v"], "/textures/real.png");

        // The same layer at 50 % opacity is a blend tetopath cannot link, so
        // the packet names the opacity rather than a bare mix node.
        let node = tree.nodes.iter_mut().find(|n| n.id == layer).unwrap();
        node.layer.opacity = 0.5;
        let principled = tree
            .evaluate(&Context {
                item: 1,
                ancestors: &[],
                material: "Default",
                part: None,
                sets: &[],
                locators: &[],
            })
            .principled();
        let mut mesh = cube();
        mesh.shader = Some(RenderShader::compile(&principled, &scene));
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("less than full opacity")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    fn locator_op(m: [f32; 12]) -> operandi_render::ShaderOp {
        let mut op = shader_op(operandi_render::ShaderOp::LOCATOR, [0.0; 3]);
        op.xform = m;
        op
    }

    fn pattern_op(mode: u32, params: [f32; 12], vector: i32) -> operandi_render::ShaderOp {
        let mut op = shader_op(operandi_render::ShaderOp::PATTERN, [0.0; 3]);
        op.mode = mode;
        op.a = vector;
        op.xform = params;
        op
    }

    fn mix_op(fac: i32, a: i32, b: i32) -> operandi_render::ShaderOp {
        let mut op = shader_op(operandi_render::ShaderOp::MIX, [0.0; 3]);
        op.mode = Mix::Blend.cycles_code();
        op.fac = fac;
        op.a = a;
        op.b = b;
        op
    }

    /// The identity world → locator matrix.
    const IDENTITY_XFORM: [f32; 12] = [1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0.];

    /// A mesh whose Base Color is `MIX(t, zone1, zone2)`, as a procedural
    /// layer over the base surface compiles; `t` reads the identity locator.
    fn procedural_mesh(
        pattern: operandi_render::ShaderOp,
        zone1: [f32; 3],
        zone2: [f32; 3],
    ) -> RenderMesh {
        let mut shader = plain_shader();
        shader.ops.push(locator_op(IDENTITY_XFORM));
        let mut pattern = pattern;
        pattern.a = 0;
        shader.ops.push(pattern);
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, zone1));
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, zone2));
        shader.ops.push(mix_op(1, 2, 3));
        shader.inputs[Input::BaseColor as usize] = 4;
        let mut mesh = cube();
        mesh.shader = Some(shader);
        mesh
    }

    #[test]
    fn a_checker_layer_becomes_a_tex_checker() {
        let dir = temp_dir("checker");
        // Square, axis Z, no transition.
        let params = [0., 2., 0., 0., 0., 0., 0., 0., 0., 0., 0., 0.];
        let mesh = procedural_mesh(
            pattern_op(0, params, -1),
            [0.2, 0.25, 0.3],
            [0.7, 0.75, 0.8],
        );
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let checker = item_of(&scene, "TexChecker");
        // A square checker ignores the locator's Z axis; it is pinned inside
        // one cell so tetopath's 3D parity only sees the other two.
        assert_eq!(checker["channels"]["scale"]["v"], json!([2.0, 2.0, 0.0]));
        assert_eq!(checker["channels"]["offset"]["v"], json!([0.0, 0.0, 0.5]));
        assert_eq!(checker["channels"]["rotation"]["v"], json!([0.0, 0.0, 0.0]));
        assert_eq!(checker["channels"]["projection"]["v"], "Object");
        // tetopath's even cells take colorA, which is Operandi's zone 2.
        let near = |a: [f64; 3], b: [f64; 3]| a.iter().zip(b).all(|(x, y)| (x - y).abs() < 1e-6);
        assert!(near(colour_of(checker, "colorA"), [0.7, 0.75, 0.8]));
        assert!(near(colour_of(checker, "colorB"), [0.2, 0.25, 0.3]));
        let link = scene["links"]
            .as_array()
            .unwrap()
            .iter()
            .find(|l| l["to"]["channel"] == "albedo")
            .expect("albedo link");
        assert_eq!(link["from"]["node"], checker["id"]);
        assert!(packet.report.unsupported.is_empty(), "{:?}", packet.report);
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_translated_checker_locator_doubles_its_offset() {
        let dir = temp_dir("checker-offset");
        let mut shader = plain_shader();
        // Translation (0.5, -1, 2), as the locator matrix's fourth column.
        shader.ops.push(locator_op([
            1., 0., 0., 0.5, 0., 1., 0., -1., 0., 0., 1., 2.,
        ]));
        let params = [0., 2., 0., 0., 0., 0., 0., 0., 0., 0., 0., 0.];
        shader.ops.push(pattern_op(0, params, 0));
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [0.0; 3]));
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [1.0; 3]));
        shader.ops.push(mix_op(1, 2, 3));
        shader.inputs[Input::BaseColor as usize] = 4;
        let mut mesh = cube();
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let checker = item_of(&scene, "TexChecker");
        // The whole doubled locator coordinate reaches tetopath, including its
        // translation; a Square checker's ignored Z axis is then pinned.
        assert_eq!(checker["channels"]["offset"]["v"], json!([1.0, -2.0, 0.5]));
        assert!(packet.report.unsupported.is_empty(), "{:?}", packet.report);
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_noise_layer_becomes_a_value_tex_noise() {
        let dir = temp_dir("noise");
        // Fractal, 4 octaves, ratio 2, gain 0.5.
        let params = [0., 0., 4., 2., 0.5, 0., 0., 0., 0., 0., 0., 0.];
        let mesh = procedural_mesh(pattern_op(3, params, -1), [0.1, 0.1, 0.1], [0.9, 0.9, 0.9]);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let noise = item_of(&scene, "TexNoise");
        assert_eq!(noise["channels"]["noiseType"]["v"], "Value");
        assert_eq!(noise["channels"]["octaves"]["v"], 4);
        assert_eq!(noise["channels"]["lacunarity"]["v"].as_f64(), Some(2.0));
        assert_eq!(noise["channels"]["gain"]["v"].as_f64(), Some(0.5));
        // A noise's t runs zone 1 → zone 2, like tetopath's colorA → colorB.
        let near = |a: [f64; 3], b: [f64; 3]| a.iter().zip(b).all(|(x, y)| (x - y).abs() < 1e-6);
        assert!(near(colour_of(noise, "colorA"), [0.1, 0.1, 0.1]));
        assert!(near(colour_of(noise, "colorB"), [0.9, 0.9, 0.9]));
        assert_eq!(noise["channels"]["projection"]["v"], "Object");
        // The pattern differs from Cycles' noise; the report says so rather
        // than claim parity.
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("value noise")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_soft_checker_is_reported_and_the_constant_stays() {
        let dir = temp_dir("soft-checker");
        let params = [0., 2., 0.1, 0., 0., 0., 0., 0., 0., 0., 0., 0.];
        let mesh = procedural_mesh(pattern_op(0, params, -1), [0.0; 3], [1.0; 3]);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        assert!(
            scene["items"]
                .as_array()
                .unwrap()
                .iter()
                .all(|i| i["type"] != "TexChecker")
        );
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("Transition Width")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn turbulence_and_bias_gain_are_reported() {
        let dir = temp_dir("turbulence");
        // Turbulence noise.
        let params = [2., 0., 4., 2., 0.5, 0., 0., 0., 0., 0., 0., 0.];
        let mesh = procedural_mesh(pattern_op(3, params, -1), [0.0; 3], [1.0; 3]);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("Turbulence")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();

        // A non-default Bias/Gain above the pattern.
        let dir = temp_dir("bias-gain");
        let mut shader = plain_shader();
        shader.ops.push(locator_op(IDENTITY_XFORM));
        let params = [0., 0., 4., 2., 0.5, 0., 0., 0., 0., 0., 0., 0.];
        shader.ops.push(pattern_op(3, params, 0));
        let mut bias = shader_op(operandi_render::ShaderOp::BIAS_GAIN, [0.0; 3]);
        bias.a = 1;
        bias.value = [0.3, 0.7, 0.0];
        shader.ops.push(bias);
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [0.0; 3]));
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [1.0; 3]));
        shader.ops.push(mix_op(2, 3, 4));
        shader.inputs[Input::BaseColor as usize] = 5;
        let mut mesh = cube();
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("Bias or Gain")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_partly_transparent_procedural_is_reported() {
        let dir = temp_dir("half-procedural");
        let mut shader = plain_shader();
        shader.ops.push(locator_op(IDENTITY_XFORM));
        let params = [0., 0., 4., 2., 0.5, 0., 0., 0., 0., 0., 0., 0.];
        shader.ops.push(pattern_op(3, params, 0));
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [0.0; 3]));
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [1.0; 3]));
        // The layer's own pattern, then a 50 % blend of it over the surface.
        shader.ops.push(mix_op(1, 2, 3));
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [0.3; 3]));
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [0.5; 3]));
        shader.ops.push(mix_op(6, 5, 4));
        shader.inputs[Input::BaseColor as usize] = 7;
        let mut mesh = cube();
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        assert!(
            scene["items"]
                .as_array()
                .unwrap()
                .iter()
                .all(|i| i["type"] != "TexNoise")
        );
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("less than full opacity")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_texture_locator_decomposes_into_tetopath_channels() {
        // Scale 2,1,1, a 30° turn about Z, offset (1, 2, 3), as columns.
        let turn = std::f32::consts::FRAC_PI_6;
        let (sin, cos) = turn.sin_cos();
        let m = [
            2.0 * cos,
            -sin,
            0.0,
            1.0,
            2.0 * sin,
            cos,
            0.0,
            2.0,
            0.0,
            0.0,
            1.0,
            3.0,
        ];
        let t = texture_transform(m).expect("a rotation times a scale");
        assert!((t.scale[0] - 2.0).abs() < 1e-5, "{:?}", t.scale);
        assert!((t.scale[1] - 1.0).abs() < 1e-5, "{:?}", t.scale);
        assert!((t.rotation[2] - 30.0).abs() < 1e-4, "{:?}", t.rotation);
        assert_eq!(t.offset, [1.0, 2.0, 3.0]);

        // A full XYZ rotation: tetopath applies Rz·Ry·Rx, so the extracted
        // Euler angles must be in that order (x first).
        let (rx, ry, rz) = (20f64.to_radians(), -30f64.to_radians(), 45f64.to_radians());
        let r = glam::DMat3::from_rotation_z(rz)
            * glam::DMat3::from_rotation_y(ry)
            * glam::DMat3::from_rotation_x(rx);
        let s = [1.5, 2.5, 0.75];
        let mut m = [0f32; 12];
        for row in 0..3 {
            for col in 0..3 {
                m[row * 4 + col] = (r.col(col)[row] * s[col]) as f32;
            }
        }
        let t = texture_transform(m).expect("a rotation times a scale");
        for (got, want) in t.scale.iter().zip(s) {
            assert!((got - want).abs() < 1e-5, "{:?}", t.scale);
        }
        for (got, want) in t.rotation.iter().zip([20.0, -30.0, 45.0]) {
            assert!((got - want).abs() < 1e-3, "{:?}", t.rotation);
        }

        // The locator's own inverse: a non-uniform Size applied after a
        // rotation is a diagonal times a rotation, outside this form.
        let m = [
            0.433_012_7,
            0.25,
            0.0,
            0.0,
            -0.5,
            0.866_025_4,
            0.0,
            0.0,
            0.0,
            0.0,
            1.0,
            0.0,
        ];
        assert!(
            texture_transform(m).is_none(),
            "non-uniform scale + rotation"
        );
    }

    #[test]
    fn a_real_procedural_layer_compiles_to_a_tex_item() {
        use operandi_core::procedural::ProceduralKind;
        use operandi_core::scene::Scene;
        use operandi_core::shader_tree::{NewLayer, NodeKind, Projection, ShaderTree};
        use operandi_core::texture_locator::{LocatorFrame, TextureLocator};

        let dir = temp_dir("real-procedural");
        let mut tree = ShaderTree::default();
        tree.add(NewLayer::Shader, None).unwrap();
        let layer = tree
            .add(NewLayer::Procedural(ProceduralKind::Noise), None)
            .unwrap();
        for node in &mut tree.nodes {
            if node.id == layer
                && let NodeKind::Texture(t) = &mut node.kind
            {
                t.locator = Some(42);
            }
        }
        let frames = [LocatorFrame::unplaced(
            42,
            TextureLocator::new(Projection::Solid),
        )];
        let principled = tree
            .evaluate(&operandi_core::shader_eval::Context {
                item: 1,
                ancestors: &[],
                material: "Default",
                part: None,
                sets: &[],
                locators: &frames,
            })
            .principled();
        let shader = RenderShader::compile(&principled, &Scene::default());
        let mut mesh = cube();
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let noise = item_of(&scene, "TexNoise");
        assert_eq!(noise["channels"]["noiseType"]["v"], "Value");
        fs::remove_dir_all(dir).ok();
    }

    /// `shader`'s next node: a constant.
    fn push_const(shader: &mut RenderShader, value: [f32; 3]) -> i32 {
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, value));
        (shader.ops.len() - 1) as i32
    }

    /// `shader`'s next node: a Mix Color in `mode`.
    fn push_mix(shader: &mut RenderShader, mode: Mix, fac: i32, a: i32, b: i32) -> i32 {
        let mut op = shader_op(operandi_render::ShaderOp::MIX, [0.0; 3]);
        op.mode = mode.cycles_code();
        op.fac = fac;
        op.a = a;
        op.b = b;
        shader.ops.push(op);
        (shader.ops.len() - 1) as i32
    }

    /// A real shader tree with one Noise layer driving Displacement, so the
    /// expression matches what `Surface::displacement` folds. The locator is
    /// the identity Solid projection and the Base Material's distance is
    /// `distance`.
    fn displacement_shader(zone1: f64, zone2: f64, distance: f64) -> RenderShader {
        use operandi_core::procedural::ProceduralKind;
        use operandi_core::scene::Scene;
        use operandi_core::shader_eval::Context;
        use operandi_core::shader_tree::{
            NewLayer, NodeKind, Projection, ShaderTree, TextureEffect, TextureSource,
        };
        use operandi_core::texture_locator::{LocatorFrame, TextureLocator};

        let mut tree = ShaderTree::default();
        tree.add(NewLayer::Shader, None).unwrap();
        let layer = tree
            .add(NewLayer::Procedural(ProceduralKind::Noise), None)
            .unwrap();
        for node in &mut tree.nodes {
            match &mut node.kind {
                NodeKind::Texture(t) if node.id == layer => {
                    t.effect = TextureEffect::Displacement;
                    t.locator = Some(42);
                    if let TextureSource::Procedural(p) = &mut t.source {
                        p.zones.zone1_value = zone1;
                        p.zones.zone2_value = zone2;
                    }
                }
                NodeKind::Material(m) => m.displacement_distance = distance,
                _ => {}
            }
        }
        let frames = [LocatorFrame::unplaced(
            42,
            TextureLocator::new(Projection::Solid),
        )];
        let principled = tree
            .evaluate(&Context {
                item: 1,
                ancestors: &[],
                material: "Default",
                part: None,
                sets: &[],
                locators: &frames,
            })
            .principled();
        RenderShader::compile(&principled, &Scene::default())
    }

    fn near(a: [f64; 3], b: [f64; 3]) -> bool {
        a.iter().zip(b).all(|(x, y)| (x - y).abs() < 1e-6)
    }

    /// D1: a two-zone procedural height becomes a `TexNoise` linked into
    /// `displacement`, its zones carrying the folded heights, and the
    /// material gets tetopath's `(height − zero) × amount`.
    #[test]
    fn a_noise_displacement_layer_becomes_a_tex_noise() {
        let dir = temp_dir("displacement-noise");
        let mut mesh = cube();
        mesh.shader = Some(displacement_shader(0.25, 0.75, 0.05));
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let material = item_of(&scene, "Material");
        let amount = material["channels"]["displacementAmount"]["v"]
            .as_f64()
            .expect("a number");
        assert!((amount - 0.05).abs() < 1e-6, "{amount}");
        assert_eq!(
            material["channels"]["displacementZero"]["v"].as_f64(),
            Some(0.0)
        );
        let noise = item_of(&scene, "TexNoise");
        assert!(near(colour_of(noise, "colorA"), [0.25; 3]));
        assert!(near(colour_of(noise, "colorB"), [0.75; 3]));
        let link = scene["links"]
            .as_array()
            .unwrap()
            .iter()
            .find(|l| l["to"]["channel"] == "displacement")
            .expect("displacement link");
        assert_eq!(link["from"]["node"], noise["id"]);
        fs::remove_dir_all(dir).ok();
    }

    /// D1: a zone outside the ±1 clamp has no tetopath equivalent, so the
    /// surface stays flat and the reason is reported.
    #[test]
    fn a_displacement_zone_outside_the_clamp_is_reported_not_drawn() {
        let dir = temp_dir("displacement-clamped");
        let mut mesh = cube();
        mesh.shader = Some(displacement_shader(0.0, 2.0, 0.05));
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("outside tetopath's ±1 height")),
            "{:?}",
            packet.report
        );
        let scene = scene_json(&packet);
        let material = item_of(&scene, "Material");
        assert!(material["channels"].get("displacementAmount").is_none());
        assert!(
            scene["links"]
                .as_array()
                .unwrap()
                .iter()
                .all(|l| l["to"]["channel"] != "displacement")
        );
        fs::remove_dir_all(dir).ok();
    }

    /// D1: an image height reaches tetopath's plan-time bake as a `TexImage`
    /// on `displacement` (the plan loads displacement images before the
    /// bake); the red-channel reading is stated in the report.
    #[test]
    fn an_image_displacement_height_becomes_a_tex_image() {
        let dir = temp_dir("displacement-image");
        let mut mesh = cube();
        let mut shader = plain_shader();
        let image = push_image(&mut shader, "/textures/height.png", true, 0, -1);
        // The tree folds a scalar image height through LUMA (Low 0, High 1
        // leave no remap), then clamp(folded, −1, 1) × 0.02.
        let mut luma = shader_op(operandi_render::ShaderOp::LUMA, [0.0; 3]);
        luma.a = image;
        shader.ops.push(luma);
        let luma = (shader.ops.len() - 1) as i32;
        let one = push_const(&mut shader, [1.0; 3]);
        let minus = push_const(&mut shader, [-1.0; 3]);
        let lighten = push_mix(&mut shader, Mix::Lighten, one, luma, minus);
        let darken = push_mix(&mut shader, Mix::Darken, one, lighten, one);
        let distance = push_const(&mut shader, [0.02; 3]);
        shader.displacement = push_mix(&mut shader, Mix::Multiply, one, darken, distance);
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let material = item_of(&scene, "Material");
        let amount = material["channels"]["displacementAmount"]["v"]
            .as_f64()
            .expect("displacementAmount");
        assert!((amount - 0.02).abs() < 1e-9, "{amount}");
        assert_eq!(
            material["channels"]["displacementZero"]["v"].as_f64(),
            Some(0.0)
        );
        let texture = item_of(&scene, "TexImage");
        assert_eq!(texture["channels"]["file"]["v"], "/textures/height.png");
        // A height map is raw data, so it stays linear.
        assert_eq!(texture["channels"]["colorSpace"]["v"], "Linear");
        let link = scene["links"]
            .as_array()
            .unwrap()
            .iter()
            .find(|l| l["to"]["channel"] == "displacement")
            .expect("displacement link");
        assert_eq!(link["from"]["node"], texture["id"]);
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("red channel")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    /// D1: a surface without a displacement layer gets no displacement
    /// channels or link.
    #[test]
    fn a_material_without_displacement_gets_no_displacement_channels() {
        let dir = temp_dir("displacement-none");
        let mut mesh = cube();
        mesh.shader = Some(plain_shader());
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let material = item_of(&scene, "Material");
        assert!(material["channels"].get("displacementAmount").is_none());
        assert!(material["channels"].get("displacementZero").is_none());
        assert!(
            scene["links"]
                .as_array()
                .unwrap()
                .iter()
                .all(|l| l["to"]["channel"] != "displacement")
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn light_groups_are_stated_not_dropped() {
        let dir = temp_dir("lightgroups");
        let mut settings = settings();
        settings.light_groups = vec!["key".into()];
        let mut lamp = light(LightShape::Point { radius: 0.05 }, [1.0; 3]);
        lamp.lightgroup = Some("key".into());
        settings.lights = Some(vec![lamp]);
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("light group render passes")),
            "{:?}",
            packet.report
        );
        // The group name still reaches the light, where a tetopath Light
        // Group item can match it.
        let scene = scene_json(&packet);
        let point = item_of(&scene, "PointLight");
        assert_eq!(point["channels"]["group"]["v"], "key");
        fs::remove_dir_all(dir).ok();
    }

    /// Q5: a linked light's receiver-set mask becomes tetopath's comma list
    /// of object names. List the smaller side, and exclude every object when
    /// the mask lights none (an empty include would mean everything).
    #[test]
    fn light_linking_becomes_include_and_exclude_names() {
        let dir = temp_dir("light-linking");
        let mut left = cube();
        left.light_set = 0;
        let mut right = cube();
        right.light_set = 1;

        let mut only_left = light(LightShape::Point { radius: 0.05 }, [1.0; 3]);
        only_left.light_membership = Some(1 << 0);
        let mut left_settings = settings();
        left_settings.lights = Some(vec![only_left]);
        let packet =
            build_packet(&[left.clone(), right.clone()], &left_settings, &dir).expect("build");
        assert!(packet.uses_light_linking);
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("CPU-only")),
            "{:?}",
            packet.report
        );
        let scene = scene_json(&packet);
        let point = item_of(&scene, "PointLight");
        assert_eq!(point["channels"]["include"]["v"], "mesh0");
        assert!(point["channels"].get("exclude").is_none());

        let mut nothing = light(LightShape::Point { radius: 0.05 }, [1.0; 3]);
        nothing.light_membership = Some(0);
        let mut nothing_settings = settings();
        nothing_settings.lights = Some(vec![nothing]);
        let packet = build_packet(&[left, right], &nothing_settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let point = item_of(&scene, "PointLight");
        assert_eq!(point["channels"]["exclude"]["v"], "mesh0, mesh1");
        assert!(point["channels"].get("include").is_none());

        fs::remove_dir_all(dir).ok();
    }

    /// An SDF is a receiver too: its set is what lets a linked light name it
    /// instead of silently lighting it with everything else.
    #[test]
    fn an_sdf_can_be_named_by_a_linked_light() {
        let dir = temp_dir("sdf-linking");
        let mut lamp = light(LightShape::Point { radius: 0.05 }, [1.0; 3]);
        lamp.light_membership = Some(1 << 1);
        let mut settings = settings();
        settings.lights = Some(vec![lamp]);
        let mut field = bulb();
        field.light_set = 1;
        settings.sdfs = vec![field];
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let point = item_of(&scene, "PointLight");
        assert_eq!(point["channels"]["include"]["v"], "sdf0");
        fs::remove_dir_all(dir).ok();
    }

    /// The Render item's chromatic aberration and vignette become
    /// tetopath post layers; at zero they are absent (identity).
    #[test]
    fn chroma_and_vignette_become_post_layers() {
        let dir = temp_dir("post-layers");
        let mut cfg = settings();
        cfg.chroma_amount = 0.4;
        cfg.vignette_strength = 0.6;
        let packet = build_packet(&[cube()], &cfg, &dir).expect("build");
        let scene = scene_json(&packet);
        let ca = item_of(&scene, "ChromaAberration");
        assert_eq!(ca["channels"]["amount"]["v"], 0.4);
        assert_eq!(ca["channels"]["mask"]["v"], 1.0);
        let vig = item_of(&scene, "Vignette");
        assert_eq!(vig["channels"]["strength"]["v"], 0.6);
        fs::remove_dir_all(&dir).ok();

        let dir = temp_dir("post-layers-off");
        let packet = build_packet(&[cube()], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let types: Vec<&str> = scene["items"]
            .as_array()
            .unwrap()
            .iter()
            .filter_map(|i| i["type"].as_str())
            .collect();
        assert!(!types.contains(&"ChromaAberration"), "{types:?}");
        assert!(!types.contains(&"Vignette"), "{types:?}");
        fs::remove_dir_all(&dir).ok();
    }

    /// The Render item's depth-aware fog becomes tetopath's Fog post
    /// layer (PC4/PC7 channels verbatim); at density 0 it is absent,
    /// which is tetopath's exact identity.
    #[test]
    fn fog_becomes_a_post_layer() {
        let dir = temp_dir("fog-layer");
        let mut cfg = settings();
        cfg.fog_density = 0.02;
        cfg.fog_start = 5.0;
        cfg.fog_color = [0.4, 0.5, 0.9];
        cfg.fog_height = 1.0;
        cfg.fog_height_falloff = 2.5;
        let packet = build_packet(&[cube()], &cfg, &dir).expect("build");
        let scene = scene_json(&packet);
        let fog = item_of(&scene, "Fog");
        assert_eq!(fog["channels"]["color"]["v"], json!([0.4, 0.5, 0.9]));
        assert_eq!(fog["channels"]["density"]["v"], 0.02);
        assert_eq!(fog["channels"]["start"]["v"], 5.0);
        assert_eq!(fog["channels"]["height"]["v"], 1.0);
        assert_eq!(fog["channels"]["heightFalloff"]["v"], 2.5);
        fs::remove_dir_all(&dir).ok();

        let dir = temp_dir("fog-layer-off");
        let packet = build_packet(&[cube()], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let types: Vec<&str> = scene["items"]
            .as_array()
            .unwrap()
            .iter()
            .filter_map(|i| i["type"].as_str())
            .collect();
        assert!(!types.contains(&"Fog"), "{types:?}");
        fs::remove_dir_all(&dir).ok();
    }

    /// The grading rows (blur, sharpen, white balance, curve) become
    /// tetopath post items with their channel names and values; at
    /// their identity defaults none of them is written.
    #[test]
    fn grading_rows_become_post_layers() {
        let dir = temp_dir("grading-layers");
        let mut cfg = settings();
        cfg.blur_sigma = 2.5;
        cfg.blur_max_radius = 8;
        cfg.sharpen_amount = 0.5;
        cfg.sharpen_sigma = 2.0;
        cfg.sharpen_threshold = 0.1;
        cfg.white_balance_color = [1.2, 1.0, 0.8];
        cfg.curve_exposure = 1.0;
        cfg.curve_contrast = 0.25;
        cfg.curve_saturation = 1.5;
        cfg.curve_rgb = [1.1, 1.0, 0.9];
        let packet = build_packet(&[cube()], &cfg, &dir).expect("build");
        let scene = scene_json(&packet);
        let blur = item_of(&scene, "Blur");
        assert_eq!(blur["channels"]["sigma"]["v"], 2.5);
        assert_eq!(blur["channels"]["maxRadius"]["v"], 8);
        let sharpen = item_of(&scene, "Sharpen");
        assert_eq!(sharpen["channels"]["amount"]["v"], 0.5);
        assert_eq!(sharpen["channels"]["sigma"]["v"], 2.0);
        assert_eq!(sharpen["channels"]["threshold"]["v"], 0.1);
        let wb = item_of(&scene, "WhiteBalance");
        assert_eq!(wb["channels"]["mode"]["v"], "manual");
        assert_eq!(wb["channels"]["color"]["v"], json!([1.2, 1.0, 0.8]));
        assert!(
            wb["channels"].get("strength").is_none(),
            "manual sends no strength"
        );
        let curve = item_of(&scene, "Curve");
        assert_eq!(curve["channels"]["exposure"]["v"], 1.0);
        assert_eq!(curve["channels"]["contrast"]["v"], 0.25);
        assert_eq!(curve["channels"]["saturation"]["v"], 1.5);
        assert_eq!(curve["channels"]["rgbCurve"]["v"], json!([1.1, 1.0, 0.9]));
        fs::remove_dir_all(&dir).ok();

        // Auto white balance sends mode+strength and no colour; off
        // (strength 0) sends nothing.
        let dir = temp_dir("grading-layers-auto");
        let mut cfg = settings();
        cfg.white_balance_auto = true;
        cfg.white_balance_strength = 0.75;
        let packet = build_packet(&[cube()], &cfg, &dir).expect("build");
        let scene = scene_json(&packet);
        let wb = item_of(&scene, "WhiteBalance");
        assert_eq!(wb["channels"]["mode"]["v"], "auto");
        assert_eq!(wb["channels"]["strength"]["v"], 0.75);
        assert!(
            wb["channels"].get("color").is_none(),
            "auto sends no colour"
        );
        fs::remove_dir_all(&dir).ok();

        let dir = temp_dir("grading-layers-off");
        let packet = build_packet(&[cube()], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        let types: Vec<&str> = scene["items"]
            .as_array()
            .unwrap()
            .iter()
            .filter_map(|i| i["type"].as_str())
            .collect();
        for t in ["Blur", "Sharpen", "WhiteBalance", "Curve"] {
            assert!(!types.contains(&t), "{t} in {types:?}");
        }
        fs::remove_dir_all(&dir).ok();
    }

    /// PFX-3..6: HotPixels, Clamp, WarpRgb, LUT, Curve control points and
    /// the extra Bloom/Glare knobs (including tint) reach tetopath with
    /// their exact channel names; every identity form omits the layer.
    #[test]
    fn pfx_post_layers_reach_tetopath_and_omit_at_identity() {
        use operandi_core::post_effects::CurvePoints;
        let dir = temp_dir("pfx-layers");
        let mut cfg = settings();
        cfg.hot_pixels = true;
        cfg.hot_pixel_threshold = 12.0;
        cfg.clamp = true;
        cfg.clamp_max = 16.0;
        cfg.warp_rgb = true;
        cfg.warp_amount = 0.4;
        cfg.warp_weights = [1.0, 0.5, 2.0];
        cfg.warp_direction = 30.0;
        cfg.warp_smoothing = 4.0;
        cfg.warp_wrap = "repeat".into();
        cfg.warp_channel_spread = 120.0;
        cfg.warp_channel_phase = 0.25;
        cfg.warp_ripple = 0.8;
        cfg.warp_ripple_period = 0.12;
        cfg.warp_ripple_phase = 45.0;
        cfg.warp_ripple_falloff = 1.5;
        cfg.lut = true;
        cfg.lut_amount = 0.5;
        cfg.lut_file = "looks/film.cube".into();
        cfg.curve_points = CurvePoints::parse("0,0 0.5,0.8 1,1").unwrap();
        cfg.curve_hue = CurvePoints::parse("0,10 180,-20").unwrap();
        cfg.bloom_enabled = true;
        cfg.bloom_intensity = 0.5;
        cfg.bloom_radius = 0.2;
        cfg.bloom_spread_start = 0.001;
        cfg.bloom_spread_end = 0.5;
        cfg.bloom_spectral_intensity = 0.25;
        cfg.bloom_spectral_shift = 2.0;
        cfg.bloom_scale_with_film_size = false;
        cfg.bloom_tint = [0.8, 0.9, 1.0];
        cfg.glare_enabled = true;
        cfg.glare_intensity = 0.3;
        cfg.glare_length = 0.4;
        cfg.glare_spread_start = 0.002;
        cfg.glare_spread_end = 0.6;
        cfg.glare_spectral_intensity = 0.5;
        cfg.glare_spectral_shift = -1.0;
        cfg.glare_scale_with_film_size = false;
        cfg.glare_angle_blur = 12.0;
        cfg.glare_tint = [1.0, 0.7, 0.6];
        let packet = build_packet(&[cube()], &cfg, &dir).expect("build");
        let scene = scene_json(&packet);
        let hot = item_of(&scene, "HotPixels");
        assert_eq!(hot["channels"]["threshold"]["v"], 12.0);
        let clamp = item_of(&scene, "Clamp");
        assert_eq!(clamp["channels"]["max"]["v"], 16.0);
        let warp = item_of(&scene, "WarpRgb");
        assert_eq!(warp["channels"]["amount"]["v"], 0.4);
        assert_eq!(warp["channels"]["warpRed"]["v"], 1.0);
        assert_eq!(warp["channels"]["warpGreen"]["v"], 0.5);
        assert_eq!(warp["channels"]["warpBlue"]["v"], 2.0);
        assert_eq!(warp["channels"]["direction"]["v"], 30.0);
        assert_eq!(warp["channels"]["smoothing"]["v"], 4.0);
        assert_eq!(warp["channels"]["wrap"]["v"], "repeat");
        assert_eq!(warp["channels"]["channelSpread"]["v"], 120.0);
        assert_eq!(warp["channels"]["channelPhase"]["v"], 0.25);
        assert_eq!(warp["channels"]["ripple"]["v"], 0.8);
        assert_eq!(warp["channels"]["ripplePeriod"]["v"], 0.12);
        assert_eq!(warp["channels"]["ripplePhase"]["v"], 45.0);
        assert_eq!(warp["channels"]["rippleFalloff"]["v"], 1.5);
        let lut = item_of(&scene, "Lut");
        assert_eq!(lut["channels"]["amount"]["v"], 0.5);
        assert_eq!(lut["channels"]["file"]["v"], "looks/film.cube");
        let curve = item_of(&scene, "Curve");
        assert_eq!(curve["channels"]["points"]["v"], "0,0 0.5,0.8 1,1");
        assert_eq!(curve["channels"]["huePoints"]["v"], "0,10 180,-20");
        assert!(curve["channels"].get("redPoints").is_none());
        let bloom = item_of(&scene, "Bloom");
        assert_eq!(bloom["channels"]["spreadStart"]["v"], 0.001);
        assert_eq!(bloom["channels"]["spreadEnd"]["v"], 0.5);
        assert_eq!(bloom["channels"]["spectralIntensity"]["v"], 0.25);
        assert_eq!(bloom["channels"]["spectralShift"]["v"], 2.0);
        assert_eq!(bloom["channels"]["scaleWithFilmSize"]["v"], false);
        assert_eq!(bloom["channels"]["tint"]["v"], json!([0.8, 0.9, 1.0]));
        let glare = item_of(&scene, "Glare");
        assert_eq!(glare["channels"]["spreadStart"]["v"], 0.002);
        assert_eq!(glare["channels"]["spreadEnd"]["v"], 0.6);
        assert_eq!(glare["channels"]["angleBlur"]["v"], 12.0);
        assert_eq!(glare["channels"]["spectralIntensity"]["v"], 0.5);
        assert_eq!(glare["channels"]["spectralShift"]["v"], -1.0);
        assert_eq!(glare["channels"]["scaleWithFilmSize"]["v"], false);
        assert_eq!(glare["channels"]["tint"]["v"], json!([1.0, 0.7, 0.6]));
        fs::remove_dir_all(&dir).ok();

        // Identity forms write no item: off layers, Warp amount 0 or all
        // weights 0, LUT amount 0 or empty path, default tint and knobs.
        let mut off = settings();
        off.hot_pixels = false;
        off.clamp = false;
        off.warp_rgb = true;
        off.warp_amount = 0.0;
        off.lut = true;
        off.lut_amount = 0.0;
        off.lut_file = "looks/film.cube".into();
        let dir = temp_dir("pfx-layers-off");
        let packet = build_packet(&[cube()], &off, &dir).expect("build");
        let scene = scene_json(&packet);
        let types: Vec<&str> = scene["items"]
            .as_array()
            .unwrap()
            .iter()
            .filter_map(|i| i["type"].as_str())
            .collect();
        for t in ["HotPixels", "Clamp", "WarpRgb", "Lut"] {
            assert!(!types.contains(&t), "{t} in {types:?}");
        }
        fs::remove_dir_all(&dir).ok();

        let mut zero = settings();
        zero.warp_rgb = true;
        zero.warp_amount = 0.5;
        zero.warp_weights = [0.0; 3];
        let dir = temp_dir("pfx-warp-zero");
        let packet = build_packet(&[cube()], &zero, &dir).expect("build");
        let scene = scene_json(&packet);
        let types: Vec<&str> = scene["items"]
            .as_array()
            .unwrap()
            .iter()
            .filter_map(|i| i["type"].as_str())
            .collect();
        assert!(!types.contains(&"WarpRgb"), "{types:?}");
        fs::remove_dir_all(&dir).ok();

        // Reflect wrap, a negative direction and the boundary weights and
        // smoothing reach the packet unchanged.
        let mut refl = settings();
        refl.warp_rgb = true;
        refl.warp_amount = 1.0;
        refl.warp_weights = [4.0, 0.0, 0.25];
        refl.warp_direction = -45.0;
        refl.warp_smoothing = 0.0;
        refl.warp_wrap = "reflect".into();
        let dir = temp_dir("pfx-warp-reflect");
        let packet = build_packet(&[cube()], &refl, &dir).expect("build");
        let scene = scene_json(&packet);
        let warp = item_of(&scene, "WarpRgb");
        assert_eq!(warp["channels"]["amount"]["v"], 1.0);
        assert_eq!(warp["channels"]["warpRed"]["v"], 4.0);
        assert_eq!(warp["channels"]["warpGreen"]["v"], 0.0);
        assert_eq!(warp["channels"]["warpBlue"]["v"], 0.25);
        assert_eq!(warp["channels"]["direction"]["v"], -45.0);
        assert_eq!(warp["channels"]["smoothing"]["v"], 0.0);
        assert_eq!(warp["channels"]["wrap"]["v"], "reflect");
        // Neutral modifiers keep the old packet: no new channels are written.
        for key in [
            "channelSpread",
            "channelPhase",
            "ripple",
            "ripplePeriod",
            "ripplePhase",
            "rippleFalloff",
        ] {
            assert!(
                warp["channels"].get(key).is_none(),
                "neutral modifier {key} written"
            );
        }
        fs::remove_dir_all(&dir).ok();
    }

    /// PFX-2: non-default denoise knobs reach the Denoise item's channels
    /// and clamp to tetopath's accepted ranges; defaults keep the old
    /// packet (method only), and a method request with Denoise off is
    /// named in the report.
    #[test]
    fn denoise_knobs_reach_the_packet_only_when_non_default() {
        let dir = temp_dir("denoise-knobs");
        let mut cfg = settings();
        cfg.denoise = true;
        cfg.denoise_method = "atrous".into();
        cfg.denoise_strength = 0.75;
        cfg.denoise_quality = "high".into();
        cfg.denoise_device = "metal".into();
        cfg.denoise_guides = "off".into();
        let packet = build_packet(&[cube()], &cfg, &dir).expect("build");
        let scene = scene_json(&packet);
        let denoise = item_of(&scene, "Denoise");
        assert_eq!(denoise["channels"]["method"]["v"], "atrous");
        assert_eq!(denoise["channels"]["strength"]["v"], 0.75);
        assert_eq!(denoise["channels"]["quality"]["v"], "high");
        assert_eq!(denoise["channels"]["device"]["v"], "metal");
        assert_eq!(denoise["channels"]["guides"]["v"], "off");
        fs::remove_dir_all(&dir).ok();

        // Defaults keep the old single-channel packet.
        let dir = temp_dir("denoise-defaults");
        let mut cfg = settings();
        cfg.denoise = true;
        cfg.denoise_method = "auto".into();
        let packet = build_packet(&[cube()], &cfg, &dir).expect("build");
        let scene = scene_json(&packet);
        let denoise = item_of(&scene, "Denoise");
        assert_eq!(denoise["channels"].as_object().unwrap().len(), 1);
        assert_eq!(denoise["channels"]["method"]["v"], "auto");
        fs::remove_dir_all(&dir).ok();

        // Hand-built out-of-range values clamp to the reader's ranges.
        let dir = temp_dir("denoise-clamps");
        let mut cfg = settings();
        cfg.denoise = true;
        cfg.denoise_method = "weird".into();
        cfg.denoise_strength = 9.0;
        cfg.denoise_quality = "imaginary".into();
        cfg.denoise_device = "quantum".into();
        cfg.denoise_guides = "maybe".into();
        let packet = build_packet(&[cube()], &cfg, &dir).expect("build");
        let scene = scene_json(&packet);
        let denoise = item_of(&scene, "Denoise");
        assert_eq!(denoise["channels"]["method"]["v"], "auto");
        assert_eq!(denoise["channels"]["strength"]["v"], 1.0);
        assert!(denoise["channels"].get("quality").is_none());
        assert!(denoise["channels"].get("device").is_none());
        assert!(denoise["channels"].get("guides").is_none());
        fs::remove_dir_all(&dir).ok();

        // Method requested while the master switch is off: no item, named note.
        let dir = temp_dir("denoise-off-note");
        let mut cfg = settings();
        cfg.denoise = false;
        cfg.denoise_method = "atrous".into();
        let packet = build_packet(&[cube()], &cfg, &dir).expect("build");
        let scene = scene_json(&packet);
        assert!(
            scene["items"]
                .as_array()
                .unwrap()
                .iter()
                .all(|i| i["type"] != "Denoise")
        );
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("atrous denoise is off")),
            "{:?}",
            packet.report.unsupported
        );
        fs::remove_dir_all(&dir).ok();
    }

    /// The host Bloom/Glare rows become tetopath's PF2/PF3 layers: power
    /// is the normalized intensity (capped at 1), threshold is
    /// minBrightness, radius/length becomes the spread pair at the
    /// 1024:1 ratio, and a non-white tint reaches tetopath's tint channel.
    #[test]
    fn bloom_and_glare_become_tetopath_layers() {
        let dir = temp_dir("bloom-glare-layers");
        let mut cfg = settings();
        cfg.bloom_enabled = true;
        cfg.bloom_threshold = 2.5;
        cfg.bloom_intensity = 0.5;
        cfg.bloom_radius = 0.2;
        cfg.glare_enabled = true;
        cfg.glare_threshold = 3.0;
        cfg.glare_intensity = 2.5; // above tetopath's cap: saturates at 1
        cfg.glare_streaks = 6;
        cfg.glare_angle = 30.0;
        cfg.glare_length = 0.4;
        let packet = build_packet(&[cube()], &cfg, &dir).expect("build");
        let scene = scene_json(&packet);
        let bloom = item_of(&scene, "Bloom");
        assert_eq!(bloom["channels"]["power"]["v"], 0.5);
        assert_eq!(bloom["channels"]["minBrightness"]["v"], 2.5);
        assert_eq!(bloom["channels"]["spreadEnd"]["v"], 0.2);
        let start = bloom["channels"]["spreadStart"]["v"].as_f64().unwrap();
        assert!((start - 0.2 / 1024.0).abs() < 1e-12, "spreadStart {start}");
        let glare = item_of(&scene, "Glare");
        assert_eq!(glare["channels"]["power"]["v"], 1.0);
        assert_eq!(glare["channels"]["minBrightness"]["v"], 3.0);
        assert_eq!(glare["channels"]["rayAmount"]["v"], 6);
        assert_eq!(glare["channels"]["angle"]["v"], 30.0);
        assert_eq!(glare["channels"]["spreadEnd"]["v"], 0.4);
        fs::remove_dir_all(&dir).ok();

        // Off (or zero intensity) writes neither layer.
        let dir = temp_dir("bloom-glare-off");
        let mut cfg = settings();
        cfg.bloom_enabled = true;
        cfg.bloom_intensity = 0.0;
        cfg.glare_enabled = true;
        cfg.glare_intensity = 0.0;
        let packet = build_packet(&[cube()], &cfg, &dir).expect("build");
        let scene = scene_json(&packet);
        let types: Vec<&str> = scene["items"]
            .as_array()
            .unwrap()
            .iter()
            .filter_map(|i| i["type"].as_str())
            .collect();
        assert!(!types.contains(&"Bloom"), "{types:?}");
        assert!(!types.contains(&"Glare"), "{types:?}");
        fs::remove_dir_all(&dir).ok();
    }

    /// The host Lens Flare rows become tetopath's PF4 layer: strength is
    /// the normalized 0..1 energy share, threshold the minBrightness floor
    /// and extent the single length/spacing scalar.
    #[test]
    fn lens_flare_becomes_a_tetopath_layer() {
        let dir = temp_dir("lens-flare-layer");
        let mut cfg = settings();
        cfg.flare_enabled = true;
        cfg.flare_strength = 0.6;
        cfg.flare_threshold = 2.5;
        cfg.flare_extent = 2.0;
        let packet = build_packet(&[cube()], &cfg, &dir).expect("build");
        let scene = scene_json(&packet);
        let flare = item_of(&scene, "LensFlare");
        assert_eq!(flare["channels"]["strength"]["v"], 0.6);
        assert_eq!(flare["channels"]["minBrightness"]["v"], 2.5);
        assert_eq!(flare["channels"]["extent"]["v"], 2.0);
        fs::remove_dir_all(&dir).ok();

        // Off (or zero strength) writes no layer.
        let dir = temp_dir("lens-flare-off");
        let mut cfg = settings();
        cfg.flare_enabled = true;
        cfg.flare_strength = 0.0;
        let packet = build_packet(&[cube()], &cfg, &dir).expect("build");
        let scene = scene_json(&packet);
        let types: Vec<&str> = scene["items"]
            .as_array()
            .unwrap()
            .iter()
            .filter_map(|i| i["type"].as_str())
            .collect();
        assert!(!types.contains(&"LensFlare"), "{types:?}");
        fs::remove_dir_all(&dir).ok();
    }

    /// The realistic lens reaches tetopath as its glass channels and
    /// turns the synthetic distortion/Seidel/vignette off with a note
    /// (tetopath refuses them together); without a preset or Depth of
    /// Field it is off with a note, never a failed render.
    #[test]
    fn the_realistic_lens_replaces_the_synthetic_lens() {
        use operandi_core::camera_light::LensPreset;
        let dir = temp_dir("realistic-lens");
        let mut cfg = settings();
        cfg.lens_distortion = 0.3;
        cfg.lens = operandi_render::LensShape {
            optical_vignette_distance: 0.1,
            seidel_aberrations: true,
            spherical_aberration: 0.2,
            realistic_lens: true,
            lens_preset: LensPreset::Petzval85mm,
            ..operandi_render::LensShape::default()
        };
        cfg.view.dof = Some(operandi_render::Dof {
            aperture_radius: 0.01,
            focus_distance: 4.0,
            blades: 0,
            blades_rotation: 0.0,
        });
        let packet = build_packet(&[cube()], &cfg, &dir).expect("build");
        let scene = scene_json(&packet);
        let camera = scene["items"]
            .as_array()
            .unwrap()
            .iter()
            .find(|i| i["type"] == "Camera")
            .expect("camera");
        let channels = &camera["channels"];
        assert_eq!(channels["realisticLens"]["v"], true);
        assert_eq!(channels["lensPreset"]["v"], "Petzval 85mm");
        for gone in [
            "lensDistortion",
            "seidelAberrations",
            "sphericalAberration",
            "opticalVignetteDistance",
            "opticalVignetteScale",
        ] {
            assert!(channels.get(gone).is_none(), "{gone} reaches tetopath");
        }
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|r| r.contains("Realistic Lens supplies")),
            "{:?}",
            packet.report.unsupported
        );

        // Preset Off: the realistic lens is off with a note.
        cfg.lens.lens_preset = LensPreset::Off;
        let packet = build_packet(&[cube()], &cfg, &dir).expect("build");
        let scene = scene_json(&packet);
        let camera = scene["items"]
            .as_array()
            .unwrap()
            .iter()
            .find(|i| i["type"] == "Camera")
            .expect("camera");
        assert!(camera["channels"].get("realisticLens").is_none());
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|r| r.contains("needs a glass preset")),
            "{:?}",
            packet.report.unsupported
        );

        // No Depth of Field: off with a note (no focus distance).
        cfg.lens.lens_preset = LensPreset::Petzval100mm;
        cfg.view.dof = None;
        let packet = build_packet(&[cube()], &cfg, &dir).expect("build");
        let scene = scene_json(&packet);
        let camera = scene["items"]
            .as_array()
            .unwrap()
            .iter()
            .find(|i| i["type"] == "Camera")
            .expect("camera");
        assert!(camera["channels"].get("realisticLens").is_none());
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|r| r.contains("needs Depth of Field")),
            "{:?}",
            packet.report.unsupported
        );
        fs::remove_dir_all(&dir).ok();
    }

    #[test]
    fn auto_denoise_becomes_a_post_layer() {
        let dir = temp_dir("auto_denoise");
        let mut settings = settings();
        settings.denoise = true;
        settings.denoise_method = "auto".into();
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let denoise = item_of(&scene, "Denoise");
        assert_eq!(denoise["channels"]["method"]["v"], "auto");
        assert!(
            !packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("denois")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    /// OIDN and the CPU oracle are named as themselves; an unknown method
    /// falls back to tetopath's "auto" rather than sending a word it refuses.
    #[test]
    fn every_denoise_method_is_forwarded_by_name() {
        for (requested, expected) in [
            ("metalfx", "metalfx"),
            ("oidn", "oidn"),
            ("atrous", "atrous"),
            ("auto", "auto"),
            ("unexpected", "auto"),
        ] {
            let dir = temp_dir("denoise_method");
            let mut settings = settings();
            settings.denoise = true;
            settings.denoise_method = requested.into();
            let packet = build_packet(&[cube()], &settings, &dir).expect("build");
            let scene = scene_json(&packet);
            assert_eq!(
                item_of(&scene, "Denoise")["channels"]["method"]["v"],
                expected,
                "{requested}"
            );
            fs::remove_dir_all(dir).ok();
        }
    }

    #[test]
    fn metalfx_denoise_becomes_a_post_layer() {
        let dir = temp_dir("metalfx");
        let mut settings = settings();
        settings.denoise = true;
        settings.denoise_method = "metalfx".into();
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let denoise = item_of(&scene, "Denoise");
        assert_eq!(denoise["channels"]["method"]["v"], "metalfx");
        assert!(
            !packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("denois")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn an_image_format_tetopath_cannot_load_is_reported() {
        let dir = temp_dir("exr-image");
        let mut mesh = cube();
        let mut shader = plain_shader();
        let node = push_image(&mut shader, "/textures/beauty.exr", false, 0, -1);
        shader.inputs[Input::BaseColor as usize] = node;
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene = scene_json(&packet);
        assert!(
            scene["items"]
                .as_array()
                .unwrap()
                .iter()
                .all(|i| i["type"] != "TexImage")
        );
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("cannot load")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    /// Q6: with Lamps Only, an emissive surface must not light the scene.
    /// tetopath has no separate light-sampling switch, so the packet zeroes
    /// its emission weight (and reports it) rather than leaving it to NEE.
    #[test]
    fn lamps_only_switches_emissive_surfaces_off() {
        let dir = temp_dir("lamps-only");
        let mut mesh = cube();
        let mut shader = plain_shader();
        shader.ops.push(shader_op(
            operandi_render::ShaderOp::CONST,
            [1.0, 0.5, 0.25],
        ));
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [5.0, 5.0, 5.0]));
        shader.inputs[Input::EmissionColor as usize] = 0;
        shader.inputs[Input::EmissionStrength as usize] = 1;
        mesh.shader = Some(shader);

        // The ordinary render keeps the emitter.
        let mut lit = settings();
        let scene = scene_json(&build_packet(&[mesh.clone()], &lit, &dir).expect("build"));
        assert_eq!(
            item_of(&scene, "Material")["channels"]["emissionWeight"]["v"],
            json!(5.0)
        );

        // Lamps Only switches it off and says why.
        lit.lamps_only = true;
        let packet = build_packet(&[mesh], &lit, &dir).expect("build");
        let scene = scene_json(&packet);
        assert_eq!(
            item_of(&scene, "Material")["channels"]["emissionWeight"]["v"],
            json!(0.0)
        );
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("Lamps Only")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn constant_principled_inputs_become_material_channels() {
        let dir = temp_dir("constant");
        let mut mesh = cube();
        let mut shader = plain_shader();
        // Two constant nodes: Base Color red, Roughness 0.25.
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::CONST, [1.0, 0.0, 0.0]));
        shader.ops.push(shader_op(
            operandi_render::ShaderOp::CONST,
            [0.25, 0.25, 0.25],
        ));
        shader.inputs[Input::BaseColor as usize] = 0;
        shader.inputs[Input::Roughness as usize] = 1;
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene: Value = serde_json::from_str(&packet.json).expect("json");
        let material = scene["items"]
            .as_array()
            .unwrap()
            .iter()
            .find(|i| i["type"] == "Material")
            .expect("material");
        assert_eq!(material["channels"]["albedo"]["v"], json!([1.0, 0.0, 0.0]));
        assert_eq!(material["channels"]["roughness"]["v"].as_f64(), Some(0.25));
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn osl_material_becomes_an_osl_shader_item_and_link() {
        let dir = temp_dir("osl");
        let mut mesh = cube();
        mesh.material_name = "ball1".into();
        let mut shader = plain_shader();
        shader.osl = Some(OslShader {
            source: "shader ball(output color c = 0) { c = color(0.2, 0.4, 0.6); }".into(),
            role: operandi_core::osl::OslRole::Surface,
            parameters: std::collections::BTreeMap::from([
                ("gain".into(), operandi_core::osl::OslParameter::Float(2.0)),
                (
                    "tint".into(),
                    operandi_core::osl::OslParameter::Color([1.0, 0.25, 0.0]),
                ),
            ]),
        });
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        let scene: Value = serde_json::from_str(&packet.json).expect("json");
        let items = scene["items"].as_array().expect("items");
        let osl = items
            .iter()
            .find(|i| i["type"] == "OslShader")
            .expect("OslShader item");
        assert_eq!(osl["channels"]["role"]["v"], "surface");
        assert!(
            osl["channels"]["sourceInline"]["v"]
                .as_str()
                .unwrap()
                .contains("shader ball")
        );
        assert_eq!(osl["channels"]["param.gain"]["v"].as_f64(), Some(2.0));
        assert_eq!(osl["channels"]["param.tint"]["v"], json!([1.0, 0.25, 0.0]));
        let material = items
            .iter()
            .find(|i| i["type"] == "Material")
            .expect("material");
        let link = scene["links"]
            .as_array()
            .unwrap()
            .iter()
            .find(|l| l["to"]["channel"] == "osl")
            .expect("osl link");
        assert_eq!(link["to"]["item"], material["id"]);
        assert_eq!(link["from"]["node"], osl["id"]);
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn two_meshes_sharing_a_tag_share_one_osl_item() {
        let dir = temp_dir("osl-shared");
        let osl = OslShader {
            source: "shader shared(output color c = 0) { c = color(0.5); }".into(),
            role: operandi_core::osl::OslRole::Surface,
            parameters: Default::default(),
        };
        let mut meshes = [cube(), cube()];
        for mesh in &mut meshes {
            mesh.material_name = "ball2".into();
            let mut shader = plain_shader();
            shader.osl = Some(osl.clone());
            mesh.shader = Some(shader);
        }
        let packet = build_packet(&meshes, &settings(), &dir).expect("build");
        let scene: Value = serde_json::from_str(&packet.json).expect("json");
        let items = scene["items"].as_array().expect("items");
        let osl_items: Vec<&Value> = items.iter().filter(|i| i["type"] == "OslShader").collect();
        assert_eq!(osl_items.len(), 1, "one program per material tag");
        let osl_links: Vec<&Value> = scene["links"]
            .as_array()
            .unwrap()
            .iter()
            .filter(|l| l["to"]["channel"] == "osl")
            .collect();
        assert_eq!(osl_links.len(), 2, "every material links to it");
        assert!(
            osl_links
                .iter()
                .all(|l| l["from"]["node"] == osl_items[0]["id"])
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_pattern_osl_role_is_reported() {
        let dir = temp_dir("osl-pattern");
        let mut mesh = cube();
        let mut shader = plain_shader();
        shader.osl = Some(OslShader {
            source: "shader stripes(output float f = 0) { f = 0.5; }".into(),
            role: operandi_core::osl::OslRole::Pattern,
            parameters: Default::default(),
        });
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|n| n.contains("OSL pattern programs")),
            "{:?}",
            packet.report.unsupported
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_closure_osl_role_binds_without_a_note() {
        // tetopath's plan stage binds a `closure` program (render.cpp); only
        // `pattern` is refused, so a closure must not be reported as
        // unsupported.
        let dir = temp_dir("osl-closure");
        let mut mesh = cube();
        let mut shader = plain_shader();
        shader.osl = Some(OslShader {
            source: "closure color glass() { return transparent(); }".into(),
            role: operandi_core::osl::OslRole::Closure,
            parameters: Default::default(),
        });
        mesh.shader = Some(shader);
        let packet = build_packet(&[mesh], &settings(), &dir).expect("build");
        assert!(
            !packet.report.unsupported.iter().any(|n| n.contains("OSL")),
            "{:?}",
            packet.report.unsupported
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn maps_lights_and_reports_portals() {
        let mut settings = settings();
        settings.lights = Some(vec![
            SceneLight {
                shape: LightShape::Sun { angle: 0.0 },
                position: glam::DVec3::ZERO,
                right: glam::DVec3::X,
                up: glam::DVec3::Y,
                direction: glam::DVec3::NEG_Y,
                strength: [2.0, 1.0, 1.0],
                cast_shadow: true,
                visible_to_camera: true,
                affects_diffuse: true,
                affects_specular: true,
                shadow_samples: 1,
                shadow_softness: 0.0,
                shadow_bias: 0.0,
                two_sided: false,
                bounce_card: false,
                role: operandi_core::camera_light::LightRole::Other,
                visible_to_reflection: true,
                visible_to_refraction: true,
                ies: None,
                lightgroup: None,
                layers: Vec::new(),
                gobo_tan_half: 0.0,
                light_membership: None,
                shadow_membership: None,
                caustics_only: false,
            },
            SceneLight {
                shape: LightShape::Portal {
                    size: [1.0, 1.0],
                    ellipse: false,
                },
                position: glam::DVec3::ZERO,
                right: glam::DVec3::X,
                up: glam::DVec3::Y,
                direction: glam::DVec3::NEG_Z,
                strength: [1.0; 3],
                cast_shadow: true,
                visible_to_camera: true,
                affects_diffuse: true,
                affects_specular: true,
                shadow_samples: 1,
                shadow_softness: 0.0,
                shadow_bias: 0.0,
                two_sided: false,
                bounce_card: false,
                role: operandi_core::camera_light::LightRole::Other,
                visible_to_reflection: true,
                visible_to_refraction: true,
                ies: None,
                lightgroup: None,
                layers: Vec::new(),
                gobo_tan_half: 0.0,
                light_membership: None,
                shadow_membership: None,
                caustics_only: false,
            },
        ]);
        let dir = temp_dir("lights");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene: Value = serde_json::from_str(&packet.json).expect("json");
        let sun = scene["items"]
            .as_array()
            .unwrap()
            .iter()
            .find(|i| i["type"] == "SunLight")
            .expect("sun");
        assert_eq!(sun["channels"]["color"]["v"], json!([1.0, 0.5, 0.5]));
        assert_eq!(sun["channels"]["intensity"]["v"], 2.0);
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("portals")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    /// Cycles' point-light strength is total power (4πI); tetopath samples
    /// radiant intensity, so the packet undoes the conversion and keeps the
    /// hue.
    #[test]
    fn a_point_light_becomes_radiant_intensity() {
        // The brightest channel is 4 W/sr, so Cycles' total power is 4π·4.
        let peak = 4.0f64;
        let power = 4.0 * std::f64::consts::PI * peak;
        let mut settings = settings();
        settings.lights = Some(vec![light(
            LightShape::Point { radius: 0.0 },
            [power as f32, (power * 0.5) as f32, (power * 0.25) as f32],
        )]);
        let dir = temp_dir("point-light-units");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let point = item_of(&scene, "PointLight");
        assert_eq!(point["channels"]["color"]["v"], json!([1.0, 0.5, 0.25]));
        let got = point["channels"]["intensity"]["v"]
            .as_f64()
            .expect("intensity");
        assert!((got - 4.0).abs() < 1e-6, "peak 4 / 4π → {got}");
        fs::remove_dir_all(dir).ok();
    }

    /// A spot has the same radiant-intensity unit as a point.
    #[test]
    fn a_spot_light_becomes_radiant_intensity() {
        let intensity = 3.0f64;
        let power = 4.0 * std::f64::consts::PI * intensity;
        let mut settings = settings();
        settings.lights = Some(vec![light(
            LightShape::Spot {
                radius: 0.05,
                size: 1.0,
                blend: 0.25,
            },
            [power as f32; 3],
        )]);
        let dir = temp_dir("spot-light-units");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let spot = item_of(&scene, "SpotLight");
        let got = spot["channels"]["intensity"]["v"]
            .as_f64()
            .expect("intensity");
        assert!((got - intensity).abs() < 1e-6, "intensity {got}");
        fs::remove_dir_all(dir).ok();
    }

    /// Cycles' area strength is total power (L·area·π) and its size is the
    /// full width/height; tetopath samples radiance and its size is a
    /// half-width/half-height. Both must be converted.
    #[test]
    fn an_area_light_becomes_radiance_with_half_sizes() {
        let radiance = 3.0f64;
        let (width, height) = (2.0f32, 1.0f32);
        let power = radiance * f64::from(width * height) * std::f64::consts::PI;
        let mut settings = settings();
        settings.lights = Some(vec![light(
            LightShape::Area {
                size: [width, height],
                ellipse: false,
            },
            [power as f32; 3],
        )]);
        let dir = temp_dir("area-light-units");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let area = item_of(&scene, "AreaLight");
        let got = area["channels"]["intensity"]["v"]
            .as_f64()
            .expect("intensity");
        assert!((got - radiance).abs() < 1e-6, "intensity {got}");
        assert_eq!(area["channels"]["sizeX"]["v"], 1.0);
        assert_eq!(area["channels"]["sizeY"]["v"], 0.5);
        fs::remove_dir_all(dir).ok();
    }

    /// W5: the light extras reach their tetopath channels: shadow samples,
    /// softness, bias, the rig role, and two-sided emission on an area
    /// light only.
    #[test]
    fn light_extras_reach_their_channels() {
        let mut area = light(
            LightShape::Area {
                size: [1.0, 1.0],
                ellipse: false,
            },
            [1.0; 3],
        );
        area.shadow_samples = 8;
        area.shadow_softness = 0.5;
        area.shadow_bias = 0.01;
        area.two_sided = true;
        area.bounce_card = true;
        area.role = operandi_core::camera_light::LightRole::Key;
        let mut point = light(LightShape::Point { radius: 0.05 }, [1.0; 3]);
        point.shadow_samples = 3;
        point.role = operandi_core::camera_light::LightRole::Fill;
        let mut settings = settings();
        settings.lights = Some(vec![area, point]);
        let dir = temp_dir("light-extras");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let area = item_of(&scene, "AreaLight");
        assert_eq!(area["channels"]["shadowSamples"]["v"], 8);
        assert_eq!(area["channels"]["shadowSoftness"]["v"], 0.5);
        assert_eq!(area["channels"]["shadowBias"]["v"], 0.01);
        assert_eq!(area["channels"]["twoSided"]["v"], true);
        assert_eq!(area["channels"]["bounceCard"]["v"], true);
        assert_eq!(area["channels"]["role"]["v"], "Key");
        let point = item_of(&scene, "PointLight");
        assert_eq!(point["channels"]["shadowSamples"]["v"], 3);
        assert_eq!(point["channels"]["role"]["v"], "Fill");
        assert!(
            point["channels"].get("twoSided").is_none(),
            "two-sided is an area-light row"
        );
        fs::remove_dir_all(dir).ok();
    }

    /// A sun is a light kind and a rig role in tetopath: its role is "Sun"
    /// whatever the Operandi rig row says. A bounce card travels as its own
    /// flag.
    #[test]
    fn a_sun_is_tetopaths_sun_role() {
        let mut sun = light(LightShape::Sun { angle: 0.0 }, [1.0; 3]);
        sun.role = operandi_core::camera_light::LightRole::Rim;
        sun.bounce_card = true;
        let mut settings = settings();
        settings.lights = Some(vec![sun]);
        let dir = temp_dir("sun-role");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let sun = item_of(&scene, "SunLight");
        assert_eq!(sun["channels"]["role"]["v"], "Sun");
        assert_eq!(sun["channels"]["bounceCard"]["v"], true);
        fs::remove_dir_all(dir).ok();
    }

    /// A zero-size area light would divide by zero; Cycles gives it no power,
    /// so the packet reports it and writes zero radiance.
    #[test]
    fn a_zero_size_area_light_gives_no_light() {
        let mut settings = settings();
        settings.lights = Some(vec![light(
            LightShape::Area {
                size: [0.0, 1.0],
                ellipse: false,
            },
            [10.0; 3],
        )]);
        let dir = temp_dir("area-light-zero-size");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let area = item_of(&scene, "AreaLight");
        assert_eq!(area["channels"]["intensity"]["v"], 0.0);
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|s| s.contains("zero size")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn black_world_maps_to_black_sky() {
        let dir = temp_dir("sky");
        let packet = build_packet(&[cube()], &settings(), &dir).expect("build");
        let scene: Value = serde_json::from_str(&packet.json).expect("json");
        let sky = scene["items"]
            .as_array()
            .unwrap()
            .iter()
            .find(|i| i["type"] == "SkyLight")
            .expect("sky");
        // Black, and claiming every ray kind: without an item tetopath would
        // fall back to its own engine sky.
        assert_eq!(sky["channels"]["skyColor"]["v"], json!([0.0, 0.0, 0.0]));
        assert_eq!(sky["channels"]["groundColor"]["v"], json!([0.0, 0.0, 0.0]));
        assert_eq!(sky["channels"]["aspects"]["v"], 15);
        fs::remove_dir_all(dir).ok();
    }

    /// A constant environment whose kind and poles the tests below edit.
    fn environment(colour: [f32; 3], intensity: f32) -> EnvironmentLayer {
        EnvironmentLayer::flat(colour, intensity)
    }

    #[test]
    fn a_two_colour_environment_is_the_legacy_two_lobe_sky() {
        use operandi_core::environment::EnvironmentType;
        let mut layer = environment([0.0; 3], 1.0);
        layer.material.kind = EnvironmentType::TwoColor;
        layer.material.zenith = [0.75, 0.5, 0.25];
        layer.material.nadir = [0.125, 0.25, 0.375];
        layer.intensity = 2.0;
        let mut settings = settings();
        settings.world = vec![layer];
        let dir = temp_dir("sky-two-colour");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let sky = item_of(&scene, "SkyLight");
        assert_eq!(sky["channels"]["skyColor"]["v"], json!([1.5, 1.0, 0.5]));
        assert_eq!(
            sky["channels"]["groundColor"]["v"],
            json!([0.25, 0.5, 0.75])
        );
        // No horizon channel: that keeps tetopath on its two-lobe gradient,
        // which is exactly Cycles' 2 Color Gradient.
        assert!(sky["channels"].get("horizonColor").is_none());
        assert_eq!(sky["channels"]["intensity"]["v"], 1.0);
        assert_eq!(sky["channels"]["aspects"]["v"], 15);
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_four_colour_environment_is_sent_exactly() {
        use operandi_core::environment::EnvironmentType;
        let mut layer = environment([0.2; 3], 1.0);
        layer.material.kind = EnvironmentType::FourColor;
        layer.material.zenith = [0.9, 0.8, 0.7];
        layer.material.sky = [0.3, 0.4, 0.5];
        layer.material.ground = [0.2, 0.25, 0.3];
        layer.material.nadir = [0.02, 0.03, 0.04];
        layer.material.sky_exponent = 2.0;
        layer.material.ground_exponent = 3.5;
        layer.intensity = 2.0;
        let mut settings = settings();
        settings.world = vec![layer];
        let dir = temp_dir("sky-four-colour");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        assert!(
            !packet
                .report
                .unsupported
                .iter()
                .any(|n| n.contains("4 Color Gradient")),
            "{:?}",
            packet.report
        );
        let scene = scene_json(&packet);
        let sky = item_of(&scene, "SkyLight");
        let near = |name: &str, want: [f64; 3]| {
            let got = sky["channels"][name]["v"].as_array().expect(name);
            assert_eq!(got.len(), 3, "{name}");
            for (i, (got, want)) in got.iter().zip(want).enumerate() {
                let got = got.as_f64().expect(name);
                assert!((got - want).abs() < 1e-6, "{name}[{i}]: {got} != {want}");
            }
        };
        near("zenithColor", [1.8, 1.6, 1.4]);
        near("skyColor", [0.6, 0.8, 1.0]);
        near("groundColor", [0.4, 0.5, 0.6]);
        near("nadirColor", [0.04, 0.06, 0.08]);
        assert_eq!(sky["channels"]["skyExponent"]["v"], 2.0);
        assert_eq!(sky["channels"]["groundExponent"]["v"], 3.5);
        assert_eq!(sky["channels"]["intensity"]["v"], 1.0);
        assert!(sky["channels"].get("horizonColor").is_none());

        // The channels reconstruct the exact 4 Color Gradient at any height,
        // including the hard horizon and both poles.
        let channel = |name: &str| -> [f64; 3] {
            sky["channels"][name]["v"]
                .as_array()
                .expect(name)
                .iter()
                .map(|v| v.as_f64().expect(name))
                .collect::<Vec<_>>()
                .try_into()
                .unwrap()
        };
        let zenith = channel("zenithColor");
        let horizon_sky = channel("skyColor");
        let horizon_ground = channel("groundColor");
        let nadir = channel("nadirColor");
        let sky_exp = sky["channels"]["skyExponent"]["v"].as_f64().unwrap();
        let ground_exp = sky["channels"]["groundExponent"]["v"].as_f64().unwrap();
        for s in [-1.0f64, -0.75, -0.25, 0.0, 0.25, 0.75, 1.0] {
            let t = if s >= 0.0 {
                (1.0 - s).powf(sky_exp)
            } else {
                (1.0 + s).powf(ground_exp)
            };
            let (pole, horizon) = if s >= 0.0 {
                (zenith, horizon_sky)
            } else {
                (nadir, horizon_ground)
            };
            let got = [0, 1, 2].map(|i| pole[i] + (horizon[i] - pole[i]) * t);
            let want = settings.world[0]
                .material
                .color_at_height(s)
                .map(|v| v * 2.0);
            for i in 0..3 {
                assert!(
                    (got[i] - want[i]).abs() < 1e-5,
                    "s={s} channel {i}: {} != {}",
                    got[i],
                    want[i]
                );
            }
        }
        // Exactly on the horizon the two colours meet without blending.
        let below = settings.world[0]
            .material
            .color_at_height(-1e-12)
            .map(|v| v * 2.0);
        assert!(below[0] > 0.3, "{below:?}");
        fs::remove_dir_all(dir).ok();
    }

    /// Rebuild the four corner colours/exponents a gradient SkyLight carries
    /// and evaluate it at height `s` the way tetopath does.
    fn gradient_at(sky: &Value, s: f64) -> [f64; 3] {
        let channel = |name: &str| -> [f64; 3] {
            sky["channels"][name]["v"]
                .as_array()
                .expect(name)
                .iter()
                .map(|v| v.as_f64().expect(name))
                .collect::<Vec<_>>()
                .try_into()
                .unwrap()
        };
        let zenith = channel("zenithColor");
        let horizon_sky = channel("skyColor");
        let horizon_ground = channel("groundColor");
        let nadir = channel("nadirColor");
        let sky_exp = sky["channels"]["skyExponent"]["v"].as_f64().unwrap();
        let ground_exp = sky["channels"]["groundExponent"]["v"].as_f64().unwrap();
        let (pole, horizon, t) = if s >= 0.0 {
            (zenith, horizon_sky, (1.0 - s).powf(sky_exp))
        } else {
            (nadir, horizon_ground, (1.0 + s).powf(ground_exp))
        };
        [0, 1, 2].map(|i| pole[i] + (horizon[i] - pole[i]) * t)
    }

    #[test]
    fn an_overcast_environment_is_sent_exactly_as_a_gradient() {
        use operandi_core::environment::{EnvironmentType, environment_mix};
        use operandi_render::{EnvironmentTexture, EnvironmentTextureSource};
        let mut layer = environment([0.0; 3], 1.0);
        layer.material.kind = EnvironmentType::Overcast;
        layer.material.zenith = [0.9, 0.6, 0.3];
        layer.material.nadir = [0.05, 0.1, 0.15];
        layer.material.sky = [9.0, 9.0, 9.0]; // unused by Overcast
        layer.material.ground = [8.0, 8.0, 8.0];
        layer.material_opacity = 0.7;
        layer.material_invert = true;
        layer.intensity = 1.5;
        layer.layers = vec![EnvironmentTexture {
            source: EnvironmentTextureSource::Constant([0.25, 0.5, 0.75]),
            opacity: 0.4,
            mix: environment_mix(operandi_core::shader_tree::BlendMode::Screen).cycles_code(),
            invert: false,
            to_image: glam::DMat3::IDENTITY,
            light_probe: false,
        }];
        let mut settings = settings();
        settings.world = vec![layer.clone()];
        let dir = temp_dir("sky-overcast");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        assert!(packet.report.unsupported.is_empty(), "{:?}", packet.report);
        let scene = scene_json(&packet);
        let sky = item_of(&scene, "SkyLight");
        assert_eq!(sky["channels"]["skyExponent"]["v"], 1.0);
        assert_eq!(sky["channels"]["groundExponent"]["v"], 1.0);
        assert!(sky["channels"].get("horizonColor").is_none());
        for s in [-1.0f64, -0.75, -1e-9, 1e-9, 0.25, 0.5, 0.75, 1.0] {
            let r = (1.0 - s * s).max(0.0).sqrt();
            let want = layer.radiance(glam::DVec3::new(r, s, 0.0));
            let got = gradient_at(sky, s);
            for i in 0..3 {
                assert!(
                    (got[i] - f64::from(want[i])).abs() < 2e-5,
                    "Overcast s={s} channel {i}: {} != {}",
                    got[i],
                    want[i]
                );
            }
        }
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn physical_daylight_without_a_sun_uses_its_four_colours_exactly() {
        use operandi_core::environment::EnvironmentType;
        let mut layer = environment([0.0; 3], 1.0);
        layer.material.kind = EnvironmentType::Physical;
        layer.material.zenith = [0.85, 0.80, 0.95];
        layer.material.sky = [0.30, 0.45, 0.80];
        layer.material.ground = [0.70, 0.40, 0.15];
        layer.material.nadir = [0.04, 0.05, 0.06];
        layer.material.sky_exponent = 2.5;
        layer.material.ground_exponent = 1.5;
        layer.intensity = 2.0;
        let mut settings = settings();
        settings.world = vec![layer.clone()];
        let dir = temp_dir("sky-physical-no-sun");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        assert!(
            !packet
                .report
                .unsupported
                .iter()
                .any(|n| n.contains("Physically-based Daylight")),
            "{:?}",
            packet.report
        );
        let scene = scene_json(&packet);
        let sky = item_of(&scene, "SkyLight");
        assert_eq!(sky["channels"]["skyExponent"]["v"], 2.5);
        assert_eq!(sky["channels"]["groundExponent"]["v"], 1.5);
        for s in [-1.0f64, -0.5, -1e-9, 1e-9, 0.35, 0.8, 1.0] {
            let r = (1.0 - s * s).max(0.0).sqrt();
            let want = layer.radiance(glam::DVec3::new(r, s, 0.0));
            let got = gradient_at(sky, s);
            for i in 0..3 {
                assert!(
                    (got[i] - f64::from(want[i])).abs() < 2e-5,
                    "Physical s={s} channel {i}: {} != {}",
                    got[i],
                    want[i]
                );
            }
        }
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn physical_daylight_with_a_sun_sends_its_gradient_and_names_the_missing_sky() {
        use operandi_core::environment::EnvironmentType;
        use operandi_render::PhysicalSky;
        let mut layer = environment([0.0; 3], 1.0);
        layer.material.kind = EnvironmentType::Physical;
        layer.material.zenith = [0.85, 0.80, 0.95];
        layer.material.sky = [0.30, 0.45, 0.80];
        layer.material.ground = [0.70, 0.40, 0.15];
        layer.material.nadir = [0.04, 0.05, 0.06];
        layer.material.sky_exponent = 2.5;
        layer.material.ground_exponent = 1.5;
        layer.sky = Some(PhysicalSky {
            toward_sun: glam::DVec3::new(0.0, 0.5, 0.866),
            sun_size: 0.01,
            ground_albedo: 0.5,
            aerosol: 1.0,
        });
        let mut settings = settings();
        settings.world = vec![layer.clone()];
        let dir = temp_dir("sky-physical-sun");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|n| n.contains("Physically-based Daylight")
                    && n.contains("no scattering sky")),
            "{:?}",
            packet.report
        );
        let scene = scene_json(&packet);
        let sky = item_of(&scene, "SkyLight");
        for s in [-1.0f64, -0.5, 1e-9, 0.35, 0.8, 1.0] {
            let r = (1.0 - s * s).max(0.0).sqrt();
            let want = layer.radiance(glam::DVec3::new(r, s, 0.0));
            let got = gradient_at(sky, s);
            for i in 0..3 {
                assert!(
                    (got[i] - f64::from(want[i])).abs() < 2e-5,
                    "Physical+Sun s={s} channel {i}: {} != {}",
                    got[i],
                    want[i]
                );
            }
        }
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_two_colour_environment_with_a_nonlinear_layer_is_reported() {
        use operandi_core::environment::{EnvironmentType, environment_mix};
        use operandi_render::{EnvironmentTexture, EnvironmentTextureSource};
        let mut layer = environment([0.0; 3], 1.0);
        layer.material.kind = EnvironmentType::TwoColor;
        layer.material.zenith = [0.8, 0.7, 0.6];
        layer.material.nadir = [0.1, 0.2, 0.3];
        layer.layers = vec![EnvironmentTexture {
            source: EnvironmentTextureSource::Constant([0.25, 0.5, 0.75]),
            opacity: 1.0,
            mix: environment_mix(operandi_core::shader_tree::BlendMode::Difference).cycles_code(),
            invert: false,
            to_image: glam::DMat3::IDENTITY,
            light_probe: false,
        }];
        let mut settings = settings();
        settings.world = vec![layer];
        let dir = temp_dir("sky-two-colour-nonlinear");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|n| n.contains("Constant environment layer") && n.contains("non-linearly")),
            "{:?}",
            packet.report
        );
        let scene = scene_json(&packet);
        let sky = item_of(&scene, "SkyLight");
        assert!(sky["channels"].get("zenithColor").is_none());
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_constant_environment_with_a_nonlinear_layer_is_not_reported() {
        use operandi_core::environment::{EnvironmentType, environment_mix};
        use operandi_render::{EnvironmentTexture, EnvironmentTextureSource};
        let mut layer = environment([0.0; 3], 1.0);
        layer.material.kind = EnvironmentType::Constant;
        layer.material.zenith = [0.4, 0.5, 0.6];
        layer.layers = vec![EnvironmentTexture {
            source: EnvironmentTextureSource::Constant([0.25, 0.5, 0.75]),
            opacity: 1.0,
            mix: environment_mix(operandi_core::shader_tree::BlendMode::Difference).cycles_code(),
            invert: false,
            to_image: glam::DMat3::IDENTITY,
            light_probe: false,
        }];
        let mut settings = settings();
        settings.world = vec![layer];
        let dir = temp_dir("sky-constant-nonlinear");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        assert!(
            !packet
                .report
                .unsupported
                .iter()
                .any(|n| n.contains("Constant environment layer")),
            "{:?}",
            packet.report
        );
        let scene = scene_json(&packet);
        let sky = item_of(&scene, "SkyLight");
        assert!(sky["channels"].get("zenithColor").is_none());
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_four_colour_environment_folds_invert_opacity_and_linear_layers() {
        use operandi_core::environment::{EnvironmentType, environment_mix};
        use operandi_render::{EnvironmentTexture, EnvironmentTextureSource};
        let mut layer = environment([0.0; 3], 1.0);
        layer.material.kind = EnvironmentType::FourColor;
        layer.material.zenith = [0.9, 0.8, 0.7];
        layer.material.sky = [0.5, 0.4, 0.3];
        layer.material.ground = [0.2, 0.3, 0.4];
        layer.material.nadir = [0.1, 0.1, 0.1];
        layer.material.sky_exponent = 2.0;
        layer.material.ground_exponent = 3.0;
        layer.intensity = 2.0;
        layer.material_opacity = 0.5;
        layer.material_invert = true;
        layer.layers = vec![EnvironmentTexture {
            source: EnvironmentTextureSource::Constant([0.25, 0.5, 0.75]),
            opacity: 0.5,
            mix: environment_mix(operandi_core::shader_tree::BlendMode::Multiply).cycles_code(),
            invert: false,
            to_image: glam::DMat3::IDENTITY,
            light_probe: false,
        }];
        let mut settings = settings();
        settings.world = vec![layer];
        let dir = temp_dir("sky-four-colour-stack");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        assert!(packet.report.unsupported.is_empty(), "{:?}", packet.report);
        let scene = scene_json(&packet);
        let sky = item_of(&scene, "SkyLight");
        // (1 - c) * 0.5 then Multiply by 0.5 at 0.5 -> (1 - c) * 0.5 *
        // (0.5 + 0.5 * b) * 2 = (1 - c) * (0.5 + 0.5 * b).
        let expect = |c: [f64; 3]| {
            [0, 1, 2].map(|i| {
                let b = [0.25, 0.5, 0.75][i];
                (1.0 - c[i]) * (0.5 + 0.5 * b)
            })
        };
        for (name, c) in [
            ("zenithColor", [0.9, 0.8, 0.7]),
            ("skyColor", [0.5, 0.4, 0.3]),
            ("groundColor", [0.2, 0.3, 0.4]),
            ("nadirColor", [0.1, 0.1, 0.1]),
        ] {
            let got = sky["channels"][name]["v"].as_array().expect(name);
            for (i, want) in expect(c).into_iter().enumerate() {
                let got = got[i].as_f64().expect(name);
                assert!((got - want).abs() < 1e-6, "{name}[{i}]: {got} != {want}");
            }
        }
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_nonlinear_constant_layer_states_the_gradient_approximation() {
        use operandi_core::environment::{EnvironmentType, environment_mix};
        use operandi_render::{EnvironmentTexture, EnvironmentTextureSource};
        let mut layer = environment([0.0; 3], 1.0);
        layer.material.kind = EnvironmentType::FourColor;
        layer.layers = vec![EnvironmentTexture {
            source: EnvironmentTextureSource::Constant([0.25, 0.5, 0.75]),
            opacity: 1.0,
            mix: environment_mix(operandi_core::shader_tree::BlendMode::Difference).cycles_code(),
            invert: false,
            to_image: glam::DMat3::IDENTITY,
            light_probe: false,
        }];
        let mut settings = settings();
        settings.world = vec![layer];
        let dir = temp_dir("sky-four-colour-nonlinear");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|n| n.contains("Constant environment layer") && n.contains("non-linearly")),
            "{:?}",
            packet.report
        );
        assert!(
            !packet
                .report
                .unsupported
                .iter()
                .any(|n| n.contains("two-colour sky")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn an_environment_image_becomes_an_hdri_with_its_yaw() {
        use operandi_render::EnvironmentTexture;
        let mut layer = environment([0.0; 3], 1.0);
        layer.intensity = 0.5;
        layer.layers = vec![EnvironmentTexture {
            source: EnvironmentTextureSource::Image("/textures/sky.hdr".into()),
            opacity: 1.0,
            mix: Mix::Blend.cycles_code(),
            invert: false,
            to_image: glam::DMat3::from_rotation_y(0.5),
            light_probe: false,
        }];
        let mut settings = settings();
        settings.world = vec![layer];
        let dir = temp_dir("sky-hdri");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let sky = item_of(&scene, "SkyLight");
        assert_eq!(sky["channels"]["environment"]["v"], "/textures/sky.hdr");
        assert_eq!(sky["channels"]["intensity"]["v"], 0.5);
        let rotation = sky["channels"]["rotation"]["v"].as_f64().unwrap();
        let expected = -(90.0 + 0.5f64.to_degrees());
        assert!(
            (rotation - expected).abs() < 1e-9,
            "rotation {rotation}, expected {expected}"
        );
        assert!(
            !packet
                .report
                .unsupported
                .iter()
                .any(|n| n.contains("image")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn an_environment_light_probe_is_reported_and_left_to_the_gradient() {
        use operandi_render::EnvironmentTexture;
        let mut layer = environment([0.3; 3], 1.0);
        layer.layers = vec![EnvironmentTexture {
            source: EnvironmentTextureSource::Image("/textures/probe.png".into()),
            opacity: 1.0,
            mix: Mix::Blend.cycles_code(),
            invert: false,
            to_image: glam::DMat3::IDENTITY,
            light_probe: true,
        }];
        let mut settings = settings();
        settings.world = vec![layer];
        let dir = temp_dir("sky-probe");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let sky = item_of(&scene, "SkyLight");
        assert!(sky["channels"].get("environment").is_none());
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|n| n.contains("light probe")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_blended_environment_image_is_reported_and_left_to_the_gradient() {
        use operandi_render::EnvironmentTexture;
        let mut layer = environment([0.3; 3], 1.0);
        layer.layers = vec![EnvironmentTexture {
            source: EnvironmentTextureSource::Image("/textures/sky.hdr".into()),
            opacity: 0.5,
            mix: Mix::Blend.cycles_code(),
            invert: false,
            to_image: glam::DMat3::IDENTITY,
            light_probe: false,
        }];
        let mut settings = settings();
        settings.world = vec![layer];
        let dir = temp_dir("sky-blended");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let sky = item_of(&scene, "SkyLight");
        assert!(sky["channels"].get("environment").is_none());
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|n| n.contains("blended or inverted")),
            "{:?}",
            packet.report
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn each_environment_layer_claims_its_ray_kinds() {
        let mut camera = environment([0.5; 3], 1.0);
        camera.visible = [true, false, false, false];
        let mut indirect = environment([0.25; 3], 1.0);
        indirect.visible = [false, true, true, false];
        let mut settings = settings();
        settings.world = vec![camera, indirect];
        let dir = temp_dir("sky-stack");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let skies: Vec<&Value> = scene["items"]
            .as_array()
            .unwrap()
            .iter()
            .filter(|i| i["type"] == "SkyLight")
            .collect();
        assert_eq!(skies.len(), 2);
        // Cycles order is kept; the aspects bits are camera, indirect,
        // reflection, refraction.
        assert_eq!(skies[0]["name"], "sky0");
        assert_eq!(skies[0]["channels"]["aspects"]["v"], 0b0001);
        assert_eq!(
            skies[0]["channels"]["skyColor"]["v"],
            json!([0.5, 0.5, 0.5])
        );
        assert_eq!(skies[1]["name"], "sky1");
        assert_eq!(skies[1]["channels"]["aspects"]["v"], 0b0110);
        assert_eq!(
            skies[1]["channels"]["skyColor"]["v"],
            json!([0.25, 0.25, 0.25])
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_world_hidden_from_every_ray_is_black() {
        let mut layer = environment([0.5; 3], 1.0);
        layer.visible = [false; 4];
        let mut settings = settings();
        settings.world = vec![layer];
        let dir = temp_dir("sky-hidden");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let sky = item_of(&scene, "SkyLight");
        assert_eq!(sky["channels"]["skyColor"]["v"], json!([0.0, 0.0, 0.0]));
        assert_eq!(sky["channels"]["aspects"]["v"], 15);
        fs::remove_dir_all(dir).ok();
    }

    fn bulb() -> operandi_render::RenderSdf {
        operandi_render::RenderSdf {
            program: 0,
            light_set: 0,
            power: 8.0,
            iterations: 10,
            center: [1.0, 0.0, 0.0],
            scale: 1.0,
            bounds_min: [-0.5, -1.5, -1.5],
            bounds_max: [2.5, 1.5, 1.5],
            epsilon: 0.001,
            max_steps: 128,
            max_distance: 100.0,
            step_scale: 0.9,
            bailout: 2.0,
            julia_c: [-0.2, 0.6, 0.2, 0.2],
            fold_scale: -1.5,
            min_radius: 0.5,
            fixed_radius: 1.0,
            box_limit: 1.0,
            variant: 0,
            polyhedron: 0,
            surface: 0,
            planar_kind: 0,
            rotate: false,
            rotation_axis: [0.0, 0.0, 1.0],
            rotation_angle: 0.0,
            inversion_radius: 1.0,
            similarity_scale: 2.0,
            name: "Bulb".into(),
            material: String::new(),
            shader: None,
            warps: Vec::new(),
            placement_problem: None,
        }
    }

    #[test]
    fn a_mandelbulb_becomes_an_osl_sdf_item_with_its_material() {
        let mut settings = settings();
        settings.sdfs = vec![bulb()];
        let dir = temp_dir("sdf");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        assert!(
            packet.report.unsupported.is_empty(),
            "{:?}",
            packet.report.unsupported
        );
        let scene = scene_json(&packet);
        let sdf = item_of(&scene, "OslSdf");
        assert_eq!(sdf["channels"]["program"]["v"], json!(0));
        assert_eq!(sdf["channels"]["power"]["v"], json!(8.0));
        assert_eq!(sdf["channels"]["iterations"]["v"], json!(10));
        assert_eq!(sdf["channels"]["maxSteps"]["v"], json!(128));
        assert_eq!(sdf["channels"]["stepScale"]["v"], json!(0.9));
        assert_eq!(sdf["channels"]["center"]["v"], json!([1.0, 0.0, 0.0]));
        assert_eq!(sdf["channels"]["boundsMin"]["v"], json!([-0.5, -1.5, -1.5]));
        assert_eq!(sdf["channels"]["boundsMax"]["v"], json!([2.5, 1.5, 1.5]));
        let material = sdf["channels"]["material"]["v"].as_str().unwrap();
        // The material it names is a real Material item.
        assert!(items_named(&scene, material));
        // With no tag the surface is the scene's clay: settings.base_color.
        let material_item = scene["items"]
            .as_array()
            .unwrap()
            .iter()
            .find(|i| i["type"] == "Material" && i["name"] == material)
            .unwrap();
        let albedo = material_item["channels"]["albedo"]["v"].as_array().unwrap();
        for (value, expected) in albedo.iter().zip([0.6, 0.3, 0.2]) {
            assert!((value.as_f64().unwrap() - expected).abs() < 1e-6);
        }
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn sdfs_sharing_a_tag_share_one_material_and_one_osl_program() {
        let mut settings = settings();
        let mut wax = plain_shader();
        wax.osl = Some(operandi_core::osl::OslShader {
            source: "surface wax() { }".into(),
            ..Default::default()
        });
        settings.sdfs = vec![
            operandi_render::RenderSdf {
                name: "A".into(),
                material: "Wax".into(),
                shader: Some(wax.clone()),
                ..bulb()
            },
            operandi_render::RenderSdf {
                name: "B".into(),
                material: "Wax".into(),
                shader: Some(wax),
                ..bulb()
            },
        ];
        let dir = temp_dir("sdf-tag");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        assert!(
            packet.report.unsupported.is_empty(),
            "{:?}",
            packet.report.unsupported
        );
        let scene = scene_json(&packet);
        let items = scene["items"].as_array().unwrap();
        let sdfs: Vec<&Value> = items.iter().filter(|i| i["type"] == "OslSdf").collect();
        assert_eq!(sdfs.len(), 2);
        let names: Vec<&str> = sdfs
            .iter()
            .map(|s| s["channels"]["material"]["v"].as_str().unwrap())
            .collect();
        assert_eq!(names[0], names[1], "one material name for the shared tag");

        // One Material for the tag (the cube's own is `mat0`).
        let materials: Vec<&Value> = items
            .iter()
            .filter(|i| {
                i["type"] == "Material"
                    && i["name"].as_str().is_some_and(|n| n.starts_with("sdfMat"))
            })
            .collect();
        assert_eq!(materials.len(), 1, "{materials:?}");
        assert_eq!(materials[0]["name"], names[0]);
        // The material is built from the SDF's compiled surface, not the
        // scene's clay: plain_shader's default Base Color is 0.8.
        let albedo = materials[0]["channels"]["albedo"]["v"].as_array().unwrap();
        for value in albedo {
            assert!((value.as_f64().unwrap() - 0.8).abs() < 1e-6);
        }
        let osl: Vec<&Value> = items.iter().filter(|i| i["type"] == "OslShader").collect();
        assert_eq!(osl.len(), 1);
        let links = scene["links"].as_array().unwrap();
        let to_material = links
            .iter()
            .filter(|l| l["to"]["item"] == materials[0]["id"] && l["to"]["channel"] == "osl")
            .count();
        assert_eq!(to_material, 1);
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn an_sdf_material_that_needs_uvs_is_reported_not_silently_mapped() {
        let mut settings = settings();
        let mut shader = plain_shader();
        shader
            .ops
            .push(shader_op(operandi_render::ShaderOp::UV, [0.0; 3]));
        settings.sdfs = vec![operandi_render::RenderSdf {
            name: "Bulb".into(),
            material: "Wax".into(),
            shader: Some(shader),
            ..bulb()
        }];
        let dir = temp_dir("sdf-uv");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|n| n.contains("SDF Bulb") && n.contains("no UVs")),
            "{:?}",
            packet.report.unsupported
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_scaled_mandelbulb_packet_carries_the_effective_field_values() {
        // SDF-SC-1: the host computes `field_scale = Field Scale × item
        // scale` (here 2 × 3 = 6) and sends the resulting world-unit bounds,
        // center, epsilon and reach unchanged; the packet must not rescale.
        let mut settings = settings();
        settings.sdfs = vec![operandi_render::RenderSdf {
            name: "Scaled".into(),
            center: [1.0, 0.0, 0.0],
            scale: 6.0,
            bounds_min: [-8.0, -9.0, -9.0],
            bounds_max: [10.0, 9.0, 9.0],
            epsilon: 0.006,
            max_distance: 600.0,
            ..bulb()
        }];
        let dir = temp_dir("sdf-scaled");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        assert!(packet.report.unsupported.is_empty());
        let scene = scene_json(&packet);
        let sdf = item_of(&scene, "OslSdf");
        let channels = &sdf["channels"];
        assert_eq!(channels["center"]["v"], json!([1.0, 0.0, 0.0]));
        assert_eq!(channels["boundsMin"]["v"], json!([-8.0, -9.0, -9.0]));
        assert_eq!(channels["boundsMax"]["v"], json!([10.0, 9.0, 9.0]));
        assert_eq!(channels["scale"]["v"], json!(6.0));
        assert_eq!(channels["epsilon"]["v"], json!(0.006));
        assert_eq!(channels["maxDistance"]["v"], json!(600.0));
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_menger_sponge_becomes_an_osl_sdf_item_with_program_one() {
        let mut settings = settings();
        settings.sdfs = vec![operandi_render::RenderSdf {
            program: 1,
            iterations: 5,
            // The Menger fold period rides julia_c[0].
            julia_c: [1.8, 0.6, 0.2, 0.2],
            ..bulb()
        }];
        let dir = temp_dir("sdf-menger");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let sdf = item_of(&scene, "OslSdf");
        assert_eq!(sdf["channels"]["program"]["v"], json!(1));
        assert_eq!(sdf["channels"]["iterations"]["v"], json!(5));
        assert_eq!(sdf["channels"]["foldOffset"]["v"], json!(1.8));
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_sierpinski_tetrahedron_becomes_an_osl_sdf_item_with_program_five() {
        let mut settings = settings();
        settings.sdfs = vec![operandi_render::RenderSdf {
            program: 5,
            iterations: 12,
            bounds_min: [-2.0; 3],
            bounds_max: [2.0; 3],
            ..bulb()
        }];
        let dir = temp_dir("sdf-sierpinski");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let sdf = item_of(&scene, "OslSdf");
        assert_eq!(sdf["channels"]["program"]["v"], json!(5));
        assert_eq!(sdf["channels"]["iterations"]["v"], json!(12));
        assert_eq!(sdf["channels"]["boundsMin"]["v"], json!([-2.0, -2.0, -2.0]));
        assert_eq!(sdf["channels"]["boundsMax"]["v"], json!([2.0, 2.0, 2.0]));
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn the_new_escape_programs_reach_the_packet_with_their_rows() {
        for (program, power) in [(6, 8.0), (7, 2.0), (8, 2.0), (9, 2.0), (10, 2.0)] {
            let mut settings = settings();
            settings.sdfs = vec![operandi_render::RenderSdf {
                program,
                power,
                iterations: 12,
                bounds_min: [-2.0; 3],
                bounds_max: [2.0; 3],
                julia_c: [-0.2, 0.6, 0.2, 0.0],
                ..bulb()
            }];
            let dir = temp_dir(&format!("sdf-program-{program}"));
            let packet = build_packet(&[cube()], &settings, &dir).expect("build");
            let scene = scene_json(&packet);
            let sdf = item_of(&scene, "OslSdf");
            assert_eq!(sdf["channels"]["program"]["v"], json!(program));
            assert_eq!(sdf["channels"]["power"]["v"], json!(power));
            assert_eq!(sdf["channels"]["iterations"]["v"], json!(12));
            assert_eq!(sdf["channels"]["juliaC"]["v"], json!([-0.2, 0.6, 0.2]));
            assert_eq!(sdf["channels"]["juliaW"]["v"], json!(0.0));
            fs::remove_dir_all(dir).ok();
        }
    }

    #[test]
    fn a_warp_stack_reaches_the_packet_as_one_versioned_string() {
        let mut settings = settings();
        settings.sdfs = vec![operandi_render::RenderSdf {
            warps: vec![
                SdfWarp::of_kind(WarpKind::Mirror),
                SdfWarp::of_kind(WarpKind::Twist),
            ],
            ..bulb()
        }];
        let dir = temp_dir("sdf-warps");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let sdf = item_of(&scene, "OslSdf");
        assert_eq!(
            sdf["channels"]["warps"]["v"],
            json!("v1;mirror:xy;twist:y:30")
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_kleinian_reaches_the_packet_with_its_rows() {
        let mut settings = settings();
        settings.sdfs = vec![operandi_render::RenderSdf {
            program: 11,
            iterations: 12,
            bounds_min: [-1.5; 3],
            bounds_max: [1.5; 3],
            julia_c: [0.5, 0.5, 0.5, 0.0],
            min_radius: 0.01,
            ..bulb()
        }];
        let dir = temp_dir("sdf-program-11");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let sdf = item_of(&scene, "OslSdf");
        assert_eq!(sdf["channels"]["program"]["v"], json!(11));
        assert_eq!(sdf["channels"]["iterations"]["v"], json!(12));
        assert_eq!(sdf["channels"]["inversionRadius"]["v"], json!(1.0));
        assert_eq!(sdf["channels"]["similarityScale"]["v"], json!(2.0));
        assert_eq!(sdf["channels"]["minRadius"]["v"], json!(0.01));
        assert_eq!(sdf["channels"]["juliaC"]["v"], json!([0.5, 0.5, 0.5]));
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn an_apollonian_reaches_the_packet_with_its_rows() {
        let mut settings = settings();
        settings.sdfs = vec![operandi_render::RenderSdf {
            program: 12,
            iterations: 12,
            bounds_min: [-2.0; 3],
            bounds_max: [2.0; 3],
            julia_c: [1.0, 1.0, 1.0, 0.0],
            min_radius: 0.01,
            ..bulb()
        }];
        let dir = temp_dir("sdf-program-12");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let sdf = item_of(&scene, "OslSdf");
        assert_eq!(sdf["channels"]["program"]["v"], json!(12));
        assert_eq!(sdf["channels"]["iterations"]["v"], json!(12));
        assert_eq!(sdf["channels"]["inversionRadius"]["v"], json!(1.0));
        assert_eq!(sdf["channels"]["similarityScale"]["v"], json!(2.0));
        assert_eq!(sdf["channels"]["minRadius"]["v"], json!(0.01));
        assert_eq!(sdf["channels"]["juliaC"]["v"], json!([1.0, 1.0, 1.0]));
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_koch_prism_reaches_the_packet_with_its_half_thickness() {
        let mut settings = settings();
        settings.sdfs = vec![operandi_render::RenderSdf {
            program: 13,
            iterations: 12,
            julia_c: [0.25, 0.0, 0.0, 0.0],
            ..bulb()
        }];
        let dir = temp_dir("sdf-program-13");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let sdf = item_of(&scene, "OslSdf");
        assert_eq!(sdf["channels"]["program"]["v"], json!(13));
        assert_eq!(sdf["channels"]["iterations"]["v"], json!(12));
        assert_eq!(sdf["channels"]["juliaC"]["v"], json!([0.25, 0.0, 0.0]));
        assert_eq!(sdf["channels"]["halfThickness"]["v"], json!(0.25));
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_polyhedral_kifs_reaches_the_packet_with_its_solid() {
        let mut settings = settings();
        settings.sdfs = vec![operandi_render::RenderSdf {
            program: 14,
            iterations: 10,
            fold_scale: 2.0,
            julia_c: [1.6, -0.8, -0.8, 0.0],
            polyhedron: 3,
            ..bulb()
        }];
        let dir = temp_dir("sdf-program-14");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let sdf = item_of(&scene, "OslSdf");
        assert_eq!(sdf["channels"]["program"]["v"], json!(14));
        assert_eq!(sdf["channels"]["iterations"]["v"], json!(10));
        assert_eq!(sdf["channels"]["foldScale"]["v"], json!(2.0));
        assert_eq!(sdf["channels"]["juliaC"]["v"], json!([1.6, -0.8, -0.8]));
        assert_eq!(sdf["channels"]["polyhedron"]["v"], json!(3));
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_koch_surface_reaches_the_packet_with_its_shell_thickness() {
        let mut settings = settings();
        settings.sdfs = vec![operandi_render::RenderSdf {
            program: 15,
            iterations: 12,
            julia_c: [0.05, 0.0, 0.0, 0.0],
            bounds_min: [-0.8; 3],
            bounds_max: [0.8; 3],
            ..bulb()
        }];
        let dir = temp_dir("sdf-program-15");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let sdf = item_of(&scene, "OslSdf");
        assert_eq!(sdf["channels"]["program"]["v"], json!(15));
        assert_eq!(sdf["channels"]["iterations"]["v"], json!(12));
        assert_eq!(sdf["channels"]["juliaC"]["v"], json!([0.05, 0.0, 0.0]));
        assert_eq!(sdf["channels"]["halfThickness"]["v"], json!(0.05));
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_bicomplex_julia_reaches_the_packet_with_its_constant_and_slice() {
        let mut settings = settings();
        settings.sdfs = vec![operandi_render::RenderSdf {
            program: 16,
            iterations: 12,
            bailout: 2.0,
            julia_c: [0.0, 0.4, 0.0, 0.0],
            // scene_sdfs puts the item's `slice_w` in this slot.
            fixed_radius: 0.1,
            step_scale: 0.6,
            bounds_min: [-2.0; 3],
            bounds_max: [2.0; 3],
            ..bulb()
        }];
        let dir = temp_dir("sdf-program-16");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let sdf = item_of(&scene, "OslSdf");
        assert_eq!(sdf["channels"]["program"]["v"], json!(16));
        assert_eq!(sdf["channels"]["iterations"]["v"], json!(12));
        // The packet's colour channel carries x/y/z; juliaW carries c.w.
        assert_eq!(sdf["channels"]["juliaC"]["v"], json!([0.0, 0.4, 0.0]));
        assert_eq!(sdf["channels"]["juliaW"]["v"], json!(0.0));
        assert_eq!(sdf["channels"]["fixedRadius"]["v"], json!(0.1));
        assert_eq!(sdf["channels"]["stepScale"]["v"], json!(0.6));
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_periodic_surface_reaches_the_packet_with_its_kind_frequency_and_shell() {
        let mut settings = settings();
        settings.sdfs = vec![operandi_render::RenderSdf {
            program: 17,
            // The frequency rides the power slot.
            power: 2.5,
            julia_c: [0.15, 0.0, 0.0, 0.0],
            surface: 2,
            step_scale: 0.5,
            bounds_min: [-3.2; 3],
            bounds_max: [3.2; 3],
            ..bulb()
        }];
        let dir = temp_dir("sdf-program-17");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let sdf = item_of(&scene, "OslSdf");
        assert_eq!(sdf["channels"]["program"]["v"], json!(17));
        assert_eq!(sdf["channels"]["power"]["v"], json!(2.5));
        assert_eq!(sdf["channels"]["halfThickness"]["v"], json!(0.15));
        // The kind is its own channel; tetopath reads it from the same lane
        // as the quaternion variant.
        assert_eq!(sdf["channels"]["surfaceKind"]["v"], json!(2));
        assert_eq!(sdf["channels"]["stepScale"]["v"], json!(0.5));
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_planar_relief_reaches_the_packet_with_its_set_and_slab() {
        let mut settings = settings();
        settings.sdfs = vec![operandi_render::RenderSdf {
            program: 18,
            iterations: 32,
            bailout: 2.0,
            julia_c: [0.2, 0.0, 0.0, 0.0],
            planar_kind: 3,
            step_scale: 0.5,
            bounds_min: [-2.5, -2.0, -0.3],
            bounds_max: [1.5, 1.5, 0.3],
            ..bulb()
        }];
        let dir = temp_dir("sdf-program-18");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let sdf = item_of(&scene, "OslSdf");
        assert_eq!(sdf["channels"]["program"]["v"], json!(18));
        assert_eq!(sdf["channels"]["iterations"]["v"], json!(32));
        assert_eq!(sdf["channels"]["bailout"]["v"], json!(2.0));
        assert_eq!(sdf["channels"]["halfThickness"]["v"], json!(0.2));
        // The set is its own channel, like the periodic surface's kind.
        assert_eq!(sdf["channels"]["planarKind"]["v"], json!(3));
        assert_eq!(sdf["channels"]["stepScale"]["v"], json!(0.5));
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_julia_and_a_mandelbox_reach_the_packet_with_their_rows() {
        let mut julia_settings = settings();
        julia_settings.sdfs = vec![operandi_render::RenderSdf {
            program: 2,
            power: 2.0,
            julia_c: [-0.2, 0.6, 0.2, 0.2],
            variant: 3,
            polyhedron: 0,
            ..bulb()
        }];
        let dir = temp_dir("sdf-julia");
        let packet = build_packet(&[cube()], &julia_settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let sdf = item_of(&scene, "OslSdf");
        assert_eq!(sdf["channels"]["program"]["v"], json!(2));
        assert_eq!(sdf["channels"]["power"]["v"], json!(2.0));
        assert_eq!(sdf["channels"]["juliaC"]["v"], json!([-0.2, 0.6, 0.2]));
        assert_eq!(sdf["channels"]["juliaW"]["v"], json!(0.2));
        assert_eq!(sdf["channels"]["variant"]["v"], json!(3));

        let mut box_settings = settings();
        box_settings.sdfs = vec![operandi_render::RenderSdf {
            program: 3,
            fold_scale: -1.5,
            min_radius: 0.5,
            fixed_radius: 1.0,
            step_scale: 0.5,
            box_limit: 0.8,
            rotate: true,
            rotation_axis: [1.0, 0.0, 0.0],
            rotation_angle: 45.0,
            ..bulb()
        }];
        let dir = temp_dir("sdf-mandelbox");
        let packet = build_packet(&[cube()], &box_settings, &dir).expect("build");
        let scene = scene_json(&packet);
        let sdf = item_of(&scene, "OslSdf");
        assert_eq!(sdf["channels"]["program"]["v"], json!(3));
        assert_eq!(sdf["channels"]["foldScale"]["v"], json!(-1.5));
        assert_eq!(sdf["channels"]["minRadius"]["v"], json!(0.5));
        assert_eq!(sdf["channels"]["fixedRadius"]["v"], json!(1.0));
        assert_eq!(sdf["channels"]["stepScale"]["v"], json!(0.5));
        assert_eq!(sdf["channels"]["boxLimit"]["v"], json!(0.8));
        assert_eq!(sdf["channels"]["boxRotationOn"]["v"], json!(true));
        assert_eq!(sdf["channels"]["boxRotation"]["v"], json!([1.0, 0.0, 0.0]));
        assert_eq!(sdf["channels"]["boxRotationAngle"]["v"], json!(45.0));
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_non_integer_julia_power_and_an_inverted_mandelbox_are_errors() {
        let mut julia_settings = settings();
        julia_settings.sdfs = vec![operandi_render::RenderSdf {
            program: 2,
            power: 2.5,
            ..bulb()
        }];
        let dir = temp_dir("sdf-julia-range");
        let error = build_packet(&[cube()], &julia_settings, &dir).unwrap_err();
        assert!(error.contains("whole number 2..8"), "{error}");

        let mut box_settings = settings();
        box_settings.sdfs = vec![operandi_render::RenderSdf {
            program: 3,
            min_radius: 2.0,
            ..bulb()
        }];
        let dir = temp_dir("sdf-box-range");
        let error = build_packet(&[cube()], &box_settings, &dir).unwrap_err();
        assert!(error.contains("fixedRadius"), "{error}");
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_bulb_tetopath_cannot_place_is_reported_not_drawn() {
        let mut bad = bulb();
        bad.placement_problem = Some("rotation cannot be represented".into());
        let mut settings = settings();
        settings.sdfs = vec![bad];
        let dir = temp_dir("sdf-placed");
        let packet = build_packet(&[cube()], &settings, &dir).expect("build");
        assert!(
            packet
                .report
                .unsupported
                .iter()
                .any(|n| n.contains("rotation cannot be represented"))
        );
        let scene = scene_json(&packet);
        assert!(
            !scene["items"]
                .as_array()
                .unwrap()
                .iter()
                .any(|i| i["type"] == "OslSdf")
        );
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn an_out_of_range_mandelbulb_is_an_error_naming_the_row() {
        let mut settings = settings();
        settings.sdfs = vec![operandi_render::RenderSdf {
            iterations: 65,
            ..bulb()
        }];
        let dir = temp_dir("sdf-range");
        let error = build_packet(&[cube()], &settings, &dir).unwrap_err();
        assert!(error.contains("iterations must be 1..64"), "{error}");
        fs::remove_dir_all(dir).ok();
    }

    #[test]
    fn a_breathing_mandelbulb_changes_the_packet() {
        let dir = temp_dir("sdf-breath");
        let mut powers = Vec::new();
        for power in [8.0, 8.4, 8.8] {
            let mut settings = settings();
            settings.sdfs = vec![operandi_render::RenderSdf { power, ..bulb() }];
            let packet = build_packet(&[cube()], &settings, &dir).expect("build");
            let scene = scene_json(&packet);
            powers.push(item_of(&scene, "OslSdf")["channels"]["power"]["v"].clone());
        }
        assert!(
            powers.windows(2).all(|pair| pair[0] != pair[1]),
            "the packet ignored the posed power: {powers:?}"
        );
        fs::remove_dir_all(dir).ok();
    }

    fn items_named(scene: &Value, name: &str) -> bool {
        scene["items"]
            .as_array()
            .is_some_and(|items| items.iter().any(|i| i["name"] == name))
    }

    #[test]
    fn panoramic_camera_is_an_error_not_a_different_picture() {
        let dir = temp_dir("panorama");
        let mut settings = settings();
        settings.view.panorama = Some(operandi_render::Panorama {
            cylindrical: false,
            vr: false,
        });
        let error = build_packet(&[cube()], &settings, &dir).unwrap_err();
        assert!(error.contains("panoramic"), "{error}");
        fs::remove_dir_all(dir).ok();
    }
}
