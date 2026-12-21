//! The neutral render packet: the scene translated into plain arrays
//! (`RenderMesh`, `RenderShader`, `Settings`, `View`) that a renderer
//! consumes. tetopath renders from it on this fork (hard fork Phase 4,
//! `docs/additions/tetopath-replaces-cycles.md`). There is no renderer in
//! this crate any more — the Cycles C++ bridge that used to live here is
//! gone.
use glam::{DMat4, DVec3};
use operandi_core::Result;
use operandi_core::sdf::{MENGER_FOLD_OFFSET_MAX, MENGER_FOLD_OFFSET_MIN, SdfProgram, SdfWarp};

mod outputs;
mod scene_post;
mod surface_export;
use operandi_core::camera_light::{
    AreaShape, LightFalloff, LightKind, LightSettings, LinkMode, Projection, ShadowType,
};
pub use operandi_core::material_values::MaterialValue;
pub use operandi_core::render_outputs::CryptomatteType;
use operandi_core::scene::Scene;
use operandi_core::shader_eval::{Context, Expr, Input, Principled, SeeThroughKind};
use operandi_core::shader_tree::{AlphaType, NodeKind, ShaderChannels, ShaderTree};
use operandi_core::texture_locator::Tiling;
pub use outputs::{
    AA_OFF_NOTE, CryptoLayers, LPE_EMITTERS, LPE_LIGHTS, LPE_WORLD, OutputContext, UNSHADOWED_STEP,
    ao_distance, attach_unshadowed, cryptomatte_layers, is_hidden_group, needs_unshadowed,
    output_passes, output_pictures, output_pictures_in, output_values, prepare_outputs,
    unshadowed_settings,
};
pub use scene_post::apply_scene_post;

/// One mesh ready for Cycles: points and triangles in the mesh's own
/// space (placed by `transform`), all with one surface.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct RenderMesh {
    pub positions: Vec<[f32; 3]>,
    pub triangles: Vec<[u32; 3]>,
    /// One flag per triangle: smooth unless the scene's Smoothing is 0 %
    /// or the material's Smoothing is off.
    pub smooth: Vec<u8>,
    /// Texture coordinates, three per triangle (its corners), when the
    /// surface reads an image or a normal map; empty otherwise.
    pub uvs: Vec<[f32; 2]>,
    /// `None` renders with the settings' default material (studio clay):
    /// polygons the shader tree leaves at its defaults.
    pub shader: Option<RenderShader>,
    /// LP-30..32: the Cycles receiver (and shadow blocker) light set of
    /// the item this mesh comes from; 0 = lit by every light.
    pub light_set: u32,
    /// For a glowing surface that is a light: the receiver sets it lights;
    /// `None` = all.
    pub light_membership: Option<u64>,
    /// The shader's corner attributes (`RenderShader::attributes`), RGBA per
    /// triangle corner, the attributes of one corner side by side.
    pub attributes: Vec<[f32; 4]>,
    /// The shading normal at each triangle corner (three per triangle), in
    /// the mesh's own space, as the viewport shades it. Empty: Cycles
    /// averages the triangles around each point.
    pub normals: Vec<[f32; 3]>,
    /// Row-major 3x4 matrix placing the mesh in the world; `None`: the
    /// points are in world space already.
    pub transform: Option<[f32; 12]>,
    /// Cryptomatte names: the item's name, its top-level ancestor's name
    /// (the item's own without one) and the surface's material tag
    /// (render outputs RO-Q16).
    pub name: String,
    pub asset_name: String,
    pub material_name: String,
    /// The Segment ID output's colour for this piece
    /// (`render_outputs::segment_color`).
    pub segment_color: [f32; 3],
    /// The item it comes from (a light's glowing surface: the light).
    pub item_id: u64,
    /// The surface the shader tree gave these polygons (`None`: the studio
    /// clay).
    pub principled: Option<std::sync::Arc<Principled>>,
}

impl RenderMesh {
    /// The points in world space (`transform` applied).
    pub fn world_positions(&self) -> Vec<[f32; 3]> {
        let Some(m) = self.transform else {
            return self.positions.clone();
        };
        self.positions
            .iter()
            .map(|p| {
                std::array::from_fn(|r| {
                    m[r * 4] * p[0] + m[r * 4 + 1] * p[1] + m[r * 4 + 2] * p[2] + m[r * 4 + 3]
                })
            })
            .collect()
    }
}

/// One procedural SDF surface carried to a renderer (program 0 the
/// Mandelbulb, 1 the Menger sponge, 2 the quaternion Julia set, 3 the
/// Mandelbox, 4 the quaternion Mandelbrot, 5 the Sierpinski tetrahedron,
/// 6 the Mandelbulb Julia, 7 the Burning Ship, 8 the Mandelbar, 9 the
/// Celtic, 10 the bicomplex Mandelbrot, 11 the Kleinian limit set, 12 the
/// Apollonian gasket, 13 the Koch snowflake prism, 14 the polyhedral KIFS,
/// 15 the true 3D Koch surface, 16 the bicomplex Julia set, 17 the periodic
/// surfaces (gyroid, Schwarz P/D) and 18 the planar escape-time relief).
/// It has
/// no mesh and no transform
/// of its own: `center`, `scale` and the bounds already describe its world
/// placement. Engines that cannot raymarch it (Cycles) ignore the list and
/// report it.
#[derive(Clone, Debug, PartialEq)]
pub struct RenderSdf {
    pub program: u32,
    /// LP-30..32: the receiver light set of the item this field came from;
    /// tetopath maps a light's links to object names with it.
    pub light_set: u32,
    pub power: f64,
    pub iterations: u32,
    pub center: [f64; 3],
    pub scale: f64,
    pub bounds_min: [f64; 3],
    pub bounds_max: [f64; 3],
    pub epsilon: f64,
    pub max_steps: u32,
    pub max_distance: f64,
    /// March step as a fraction of the distance estimate, 0.1..=1. Lower is
    /// safer where the estimate is not an exact bound; 0.9 is the default.
    pub step_scale: f64,
    pub bailout: f64,
    /// Julia constant (x, y, z, w): all four for program 2, only `w` for
    /// program 4 (the Mandelbrot's slice), x/y/z for program 6 (the triplex
    /// constant), only `w` for program 10 (the bicomplex slice), all four for
    /// program 16 (the bicomplex Julia constant) and only `x`
    /// for programs 13, 15, 17 and 18 (the Koch prism's slab, the Koch
    /// surface's shell, and the periodic and planar shells' half-thickness).
    pub julia_c: [f64; 4],
    /// Mandelbox box-fold scale (program 3); at least 1 in magnitude.
    pub fold_scale: f64,
    /// Mandelbox sphere-fold inner radius (program 3), > 0.
    pub min_radius: f64,
    /// Mandelbox sphere-fold outer radius (program 3), > `min_radius`.
    pub fixed_radius: f64,
    /// Mandelbox box-fold limit (program 3), > 0; 1 is the classic box.
    pub box_limit: f64,
    /// Quaternion step variant (programs 2 and 4): 0 standard, 1 conjugate,
    /// 2 abs, 3 Celtic.
    pub variant: u32,
    /// The polyhedral KIFS's solid (program 14): 0 tetrahedron, 1 octahedron,
    /// 2 dodecahedron, 3 icosahedron.
    pub polyhedron: u32,
    /// The periodic surface's kind (program 17): 0 gyroid, 1 Schwarz P,
    /// 2 Schwarz D.
    pub surface: u32,
    /// The planar relief's 2D set (program 18): 0 Mandelbrot, 1 Burning Ship,
    /// 2 Tricorn, 3 Celtic, 4 Buffalo.
    pub planar_kind: u32,
    /// Mandelbox per-iteration rotation (program 3).
    pub rotate: bool,
    /// Mandelbox rotation axis (program 3); any nonzero direction.
    pub rotation_axis: [f64; 3],
    /// Mandelbox rotation per iteration in degrees (program 3).
    pub rotation_angle: f64,
    /// Kleinian/Apollonian sphere-inversion radius (programs 11, 12), > 0.
    pub inversion_radius: f64,
    /// Kleinian/Apollonian similarity scale (programs 11, 12), > 0.
    pub similarity_scale: f64,
    /// The item's name, for reports and scene item names.
    pub name: String,
    /// The material tag the surface renders with; empty is the scene's
    /// `Default` material. The packet links this tag's surface and OSL
    /// program, so a fractal shades like any other surface.
    pub material: String,
    /// The surface `material` compiles to, or `None` for the studio clay.
    /// It is the same value a mesh with that tag carries, so the packet
    /// emits one Material for both.
    pub shader: Option<RenderShader>,
    /// The item's fixed domain-warp stack, applied in order before the base
    /// program. Empty keeps the raw program (and every earlier scene).
    pub warps: Vec<SdfWarp>,
    /// Why the item's transform cannot place the field (rotation or
    /// non-uniform scale), when it cannot. A packet reports these instead
    /// of drawing a different shape.
    pub placement_problem: Option<String>,
}

impl RenderSdf {
    /// tetopath's `PlanSdf` ranges, named by row: a saved scene validates
    /// at load, but a caller can hand `Settings` anything. Rows a program
    /// does not use are not checked (the packet keeps their defaults).
    pub fn validate(&self) -> std::result::Result<(), String> {
        if !matches!(self.program, 0..=18) {
            return Err(format!(
                "program {} is not a built-in SDF program (0 Mandelbulb, 1 Menger sponge, 2 Julia, 3 Mandelbox, 4 Quaternion, 5 Sierpinski, 6 Mandelbulb Julia, 7 Burning Ship, 8 Mandelbar, 9 Celtic, 10 Bicomplex, 11 Kleinian, 12 Apollonian, 13 Koch, 14 Polyhedral KIFS, 15 Koch Surface, 16 Bicomplex Julia, 17 Periodic Surface, 18 Planar Relief)",
                self.program
            ));
        }
        let positive = |value: f64, row: &str| -> std::result::Result<(), String> {
            if value.is_finite() && value > 0.0 {
                Ok(())
            } else {
                Err(format!("{row} must be greater than 0"))
            }
        };
        let finite = |value: f64, row: &str| -> std::result::Result<(), String> {
            if value.is_finite() {
                Ok(())
            } else {
                Err(format!("{row} must be finite"))
            }
        };
        self.validate_program()?;
        // Common packet channels: every program emits these, and tetopath's
        // parser refuses non-finite or non-positive values for all of them.
        positive(self.power, "power")?;
        positive(self.bailout, "bailout")?;
        finite(self.fold_scale, "foldScale")?;
        finite(self.min_radius, "minRadius")?;
        finite(self.fixed_radius, "fixedRadius")?;
        finite(self.box_limit, "boxLimit")?;
        for (axis, value) in ["x", "y", "z"].iter().zip(self.rotation_axis) {
            finite(value, &format!("rotationAxis {axis}"))?;
        }
        finite(self.rotation_angle, "rotationAngle")?;
        finite(self.inversion_radius, "inversionRadius")?;
        finite(self.similarity_scale, "similarityScale")?;
        for (axis, value) in ["x", "y", "z", "w"].iter().zip(self.julia_c) {
            finite(value, &format!("juliaC {axis}"))?;
        }
        if !(1..=64).contains(&self.iterations) {
            return Err("iterations must be 1..64".into());
        }
        positive(self.epsilon, "epsilon")?;
        if !(1..=4096).contains(&self.max_steps) {
            return Err("maxSteps must be 1..4096".into());
        }
        positive(self.max_distance, "maxDistance")?;
        if !(0.1..=1.0).contains(&self.step_scale) {
            return Err("stepScale must be 0.1..1".into());
        }
        positive(self.scale, "scale")?;
        for (axis, (lo, hi)) in self.bounds_min.iter().zip(&self.bounds_max).enumerate() {
            if !lo.is_finite() || !hi.is_finite() {
                return Err(format!("bounds must be finite on axis {axis}"));
            }
            if lo >= hi {
                return Err("boundsMin must be less than boundsMax on every axis".into());
            }
        }
        if self.center.iter().any(|v| !v.is_finite()) {
            return Err("center must be finite".into());
        }
        if self.warps.len() > operandi_core::sdf::MAX_SDF_WARPS {
            return Err(format!(
                "at most {} warps are allowed (got {})",
                operandi_core::sdf::MAX_SDF_WARPS,
                self.warps.len()
            ));
        }
        for (index, warp) in self.warps.iter().enumerate() {
            warp.validate()
                .map_err(|e| format!("warp {} ({}): {e}", index + 1, warp.kind.label()))?;
        }
        Ok(())
    }

    /// Program-specific row ranges (SDF-SC-0): every program's rows are
    /// checked as a set, with the same messages the UI and tests name.
    fn validate_program(&self) -> std::result::Result<(), String> {
        let positive = |value: f64, row: &str| -> std::result::Result<(), String> {
            if value.is_finite() && value > 0.0 {
                Ok(())
            } else {
                Err(format!("{row} must be greater than 0"))
            }
        };
        let finite = |value: f64, row: &str| -> std::result::Result<(), String> {
            if value.is_finite() {
                Ok(())
            } else {
                Err(format!("{row} must be finite"))
            }
        };
        match self.program {
            0 => {
                positive(self.power, "power")?;
                positive(self.bailout, "bailout")?;
            }
            1 => {
                // The Menger sponge's fold period rides julia_c[0].
                if !(MENGER_FOLD_OFFSET_MIN..=MENGER_FOLD_OFFSET_MAX).contains(&self.julia_c[0]) {
                    return Err(format!(
                        "foldOffset must be {MENGER_FOLD_OFFSET_MIN}..{MENGER_FOLD_OFFSET_MAX}"
                    ));
                }
            }
            2 => {
                positive(self.power, "power")?;
                if !(2.0..=8.0).contains(&self.power) || self.power.fract().abs() > 1e-9 {
                    return Err("power must be a whole number 2..8 for the Julia program".into());
                }
                positive(self.bailout, "bailout")?;
                if self.variant > 3 {
                    return Err("variant must be 0..3".into());
                }
                for (axis, value) in ["x", "y", "z", "w"].iter().zip(self.julia_c) {
                    finite(value, &format!("juliaC {axis}"))?;
                }
            }
            3 => {
                finite(self.fold_scale, "foldScale")?;
                if self.fold_scale.abs() < 1.0 {
                    return Err("foldScale must be at least 1 in magnitude".into());
                }
                positive(self.min_radius, "minRadius")?;
                positive(self.fixed_radius, "fixedRadius")?;
                if self.fixed_radius <= self.min_radius {
                    return Err("fixedRadius must be greater than minRadius".into());
                }
                positive(self.box_limit, "boxLimit")?;
                for (axis, value) in ["x", "y", "z"].iter().zip(self.rotation_axis) {
                    finite(value, &format!("rotationAxis {axis}"))?;
                }
                finite(self.rotation_angle, "rotationAngle")?;
                if self.rotate && glam::DVec3::from(self.rotation_axis).length() < 1e-9 {
                    return Err("rotationAxis must be nonzero when rotate is on".into());
                }
            }
            4 => {
                positive(self.power, "power")?;
                if !(2.0..=8.0).contains(&self.power) || self.power.fract().abs() > 1e-9 {
                    return Err(
                        "power must be a whole number 2..8 for the Quaternion program".into(),
                    );
                }
                positive(self.bailout, "bailout")?;
                if self.variant > 3 {
                    return Err("variant must be 0..3".into());
                }
                finite(self.julia_c[3], "sliceW")?;
            }
            6 => {
                positive(self.power, "power")?;
                positive(self.bailout, "bailout")?;
                for (axis, value) in ["x", "y", "z"].iter().zip(&self.julia_c[..3]) {
                    finite(*value, &format!("juliaC {axis}"))?;
                }
            }
            7..=9 => {
                positive(self.power, "power")?;
                positive(self.bailout, "bailout")?;
            }
            10 => {
                positive(self.bailout, "bailout")?;
                finite(self.julia_c[3], "sliceW")?;
            }
            11 | 12 => {
                positive(self.inversion_radius, "inversionRadius")?;
                positive(self.similarity_scale, "similarityScale")?;
                positive(self.min_radius, "minRadius")?;
                for (axis, value) in ["x", "y", "z"].iter().zip(&self.julia_c[..3]) {
                    finite(*value, &format!("offset {axis}"))?;
                }
            }
            13 | 15 => {
                // The Koch prism's slab and the Koch surface's shell keep
                // their half-thickness in julia_c[0].
                positive(self.julia_c[0], "halfThickness")?;
            }
            18 => {
                // The planar relief's slab keeps its half-thickness in
                // julia_c[0]; iterations and bailout are checked below/above.
                positive(self.julia_c[0], "halfThickness")?;
                positive(self.bailout, "bailout")?;
                if self.planar_kind > 4 {
                    return Err(
                        "planarKind must be 0..4 (Mandelbrot, Burning Ship, Tricorn, Celtic, Buffalo)"
                            .into(),
                    );
                }
            }
            16 => {
                // The Bicomplex Julia keeps its full constant in julia_c and
                // its slice in the Fixed Radius slot, which the program does
                // not otherwise use.
                positive(self.bailout, "bailout")?;
                for (axis, value) in ["x", "y", "z", "w"].iter().zip(self.julia_c) {
                    finite(value, &format!("juliaC {axis}"))?;
                }
                finite(self.fixed_radius, "sliceW")?;
            }
            14 => {
                if self.polyhedron > 3 {
                    return Err("polyhedron must be 0..3".into());
                }
                if !(self.fold_scale > 1.0 && self.fold_scale <= 4.0) {
                    return Err("foldScale must be greater than 1 and at most 4".into());
                }
                for (axis, value) in ["x", "y", "z"].iter().zip(&self.julia_c[..3]) {
                    finite(*value, &format!("offset {axis}"))?;
                }
            }
            17 => {
                // The periodic surface stores its frequency in `power` and
                // its shell half-thickness in `julia_c[0]`.
                positive(self.julia_c[0], "halfThickness")?;
                if !(0.25..=8.0).contains(&self.power) {
                    return Err("frequency must be 0.25..8".into());
                }
                if self.surface > 2 {
                    return Err("surface must be 0..2 (gyroid, Schwarz P, Schwarz D)".into());
                }
            }
            _ => {}
        }
        Ok(())
    }
}

/// [`transform_rows`] back to a matrix.
pub fn rows_matrix(t: [f32; 12]) -> DMat4 {
    let r = |i: usize| glam::Vec4::from_slice(&t[i * 4..i * 4 + 4]).as_dvec4();
    DMat4::from_cols(r(0), r(1), r(2), glam::DVec4::W).transpose()
}

/// The first three rows of `m`, row-major (a 3x4 affine transform).
pub fn transform_rows(m: DMat4) -> [f32; 12] {
    let mut out = [0.0f32; 12];
    for r in 0..3 {
        let row = m.row(r);
        out[r * 4..r * 4 + 4].copy_from_slice(&row.as_vec4().to_array());
    }
    out
}

/// One node of a compiled surface (shader_eval::Expr, flattened). `a`, `b`
/// and `fac` index earlier nodes; `image` indexes `RenderShader::images`.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ShaderOp {
    pub op: u32,
    pub mode: u32,
    pub a: i32,
    pub b: i32,
    pub fac: i32,
    pub value: [f32; 3],
    pub image: i32,
    /// LOCATOR: world -> locator space, row-major 3×4. PATTERN: the
    /// pattern's parameters (see `pattern_params`).
    pub xform: [f32; 12],
}
impl ShaderOp {
    pub const CONST: u32 = 0;
    pub const IMAGE_COLOR: u32 = 1;
    pub const IMAGE_ALPHA: u32 = 2;
    pub const LUMA: u32 = 3;
    pub const MIX: u32 = 4;
    /// Component `mode` (0 red, 1 green, 2 blue) of `a`, as a grey.
    pub const CHANNEL: u32 = 5;
    /// `a` raised to `value[0]` per component (Cycles' Gamma node).
    pub const GAMMA: u32 = 6;
    /// The shading point (world position) in a Texture Locator's space:
    /// `xform` applied to it (a vector).
    pub const LOCATOR: u32 = 7;
    /// Planar coordinates of locator-space vector `a` for axis `mode`
    /// (0 X, 1 Y, 2 Z): ((in-plane + value[0]) × value[1..3]), depth 0.
    pub const PLANAR: u32 = 8;
    /// The mesh UVs × (value[0], value[1]), rotated value[2] radians about
    /// (0, 0) (a vector).
    pub const UV: u32 = 9;
    /// Vector `a` tiled per axis: `mode` = horizontal | vertical << 2, each
    /// an `OC_TILE_*`.
    pub const TILE: u32 = 10;
    /// 1 where vector `a` lies in 0..1 on each clipped axis (`mode` bit 0
    /// horizontal, bit 1 vertical), else 0.
    pub const INSIDE: u32 = 11;
    /// A procedural pattern's t (0..1) at vector `a`: `mode` 0 Checker,
    /// 1 Grid, 2 Dots, 3 Noise, 4 Cellular, 5 Wood, 6 Ripples, 7 Weave,
    /// 8 Gabor Noise, 9 Poisson Cells;
    /// parameters in `xform` (`pattern_params`).
    pub const PATTERN: u32 = 12;
    /// Perlin bias (value[0]) then gain (value[1]) of `a`.
    pub const BIAS_GAIN: u32 = 13;
    /// Cylindrical (`mode` bit 2 clear) or Spherical coordinates of
    /// locator vector `a` around axis `mode & 3`: ((u0, v0) + value[0]) ×
    /// value[1..3].
    pub const WRAP: u32 = 14;
    /// The world normal through the 3×3 matrix in `xform[0..9]`, normalised.
    pub const NORMAL: u32 = 15;
    /// A projection face's weight from normal `a`: `mode` = face |
    /// kind << 3 (kind 0 Box signed, 1 Cubic dominant, 2 Triplanar power
    /// value[0]).
    pub const FACE_WEIGHT: u32 = 16;
    /// 1 where normal `a` has component `mode` > 0, else 0.
    pub const FACING: u32 = 17;
    /// Falloff opacity of locator point `a`: `mode` 0 Cubic, 1 Spherical,
    /// 2..4 Linear X/Y/Z; amounts in `value`.
    pub const FALLOFF: u32 = 18;
    /// Three random numbers (value, hue, saturation) for the pattern cell
    /// at vector `a`; `mode` and `xform` as PATTERN.
    pub const CELL_RANDOM: u32 = 19;
    /// Colour `a` with brightness, hue and saturation varied by randoms
    /// `b` by up to value[0..3] (shader_eval::hsv_vary).
    pub const HSV_VARY: u32 = 20;
    pub const PROBE: u32 = 21;
    /// Gradient family: a geometry value (`mode` = `OC_GEOMETRY_*`).
    pub const GEOMETRY: u32 = 40;
    /// Metres from the shading point to `value`.
    pub const DISTANCE: u32 = 41;
    pub const LOCATOR_INCIDENCE: u32 = 48;
    /// A Gradient ramp read at `a` from `value[0]` to `value[1]`: `mode`
    /// stops of `RenderShader::ramps` from `image`; its colour or alpha.
    pub const RAMP_COLOR: u32 = 42;
    pub const RAMP_ALPHA: u32 = 43;
    /// A mesh corner attribute (`RenderShader::attributes[image]`): its
    /// colour or alpha.
    pub const ATTRIBUTE_COLOR: u32 = 44;
    pub const ATTRIBUTE_ALPHA: u32 = 45;
    /// Process: `a` in HSV, hue × value[0] + value[1]°, saturation × value[2].
    pub const HSV: u32 = 46;
    /// Occlusion: the open fraction of `image` rays within value[0] metres;
    /// `mode` bit 0 same object only, bit 1 fired inside.
    pub const OCCLUSION: u32 = 47;
    /// A graph node's output: socket `RenderGraph::sockets[image]` of
    /// node `a` of the surface's node list (node editing, NE-03).
    pub const NODE: u32 = 49;
}

/// A pattern's op mode and parameters for the C bridge (`OC_EXPR_PATTERN`):
/// [subtype, axis, ...]. Checker: transition. Grid: line width,
/// transition. Dots: dot width, transition. Noise: octaves, frequency
/// ratio, amplitude ratio, smooth tops, flow (0/1), flow phase.
pub fn pattern_params(p: &operandi_core::procedural::Pattern, axis: u8) -> (u32, [f32; 12]) {
    p.packed(axis)
}

/// Tiling / image extension codes for the C bridge (`OC_TILE_*`).
pub fn tile_code(t: Tiling) -> u32 {
    match t {
        Tiling::Repeat => 0,
        Tiling::Edge => 1,
        Tiling::Reset => 2,
        Tiling::Mirror => 3,
    }
}

/// Image filtering codes for the C bridge (`OC_FILTER_*`).
fn filter_code(f: operandi_core::shader_tree::Filtering) -> u32 {
    use operandi_core::shader_tree::Filtering;
    match f {
        Filtering::Nearest => 0,
        Filtering::Bilinear => 1,
        Filtering::Bicubic => 2,
    }
}

/// A shader tree surface compiled for Cycles' principled shader.
#[derive(Clone, Debug, PartialEq)]
pub struct RenderShader {
    pub ops: Vec<ShaderOp>,
    /// Per principled input (`shader_eval::Input` order): its node, or -1
    /// to keep Cycles' default.
    pub inputs: [i32; Input::COUNT],
    /// Image file paths the ops read; the same file read with two
    /// filterings is listed twice.
    pub images: Vec<String>,
    /// Per image: its filtering (`OC_FILTER_*`).
    pub image_filters: Vec<u32>,
    /// Per image: 1 when it is read as plain numbers (a normal map), not
    /// as colour.
    pub image_raw: Vec<u32>,
    /// Per image: the node giving its lookup vector (an earlier op), or -1
    /// for the mesh UVs.
    pub image_vectors: Vec<i32>,
    /// Per image: its extension (`OC_TILE_*`).
    pub image_extensions: Vec<u32>,
    /// Gradient ramp stops (RGBA), the RAMP ops' tables back to back.
    pub ramps: Vec<[f32; 4]>,
    /// Corner attributes the ops read (vertex maps, variation numbers).
    pub attributes: Vec<String>,
    /// The UV map the mesh exports for the UV ops: `None` the first map.
    /// One map per surface: when layers ask for different maps the first
    /// one asked wins (provisional, TL-Q04).
    pub uv_map: Option<String>,
    /// Node giving the Bump node's height in scene units (Distance 1,
    /// Strength 1), or -1 for no bump (G-07).
    pub bump: i32,
    /// Node giving the tangent-space normal colour, or -1.
    pub normal_map: i32,
    /// Node giving how far the surface moves along its normal, in scene
    /// units, or -1: no displacement, and no subdivision cost.
    pub displacement: i32,
    /// How much of the bump the clear coat follows (0..1).
    pub coat_bump: f32,
    /// The see-through part (`OC_TRANSPARENCY_*`): 0 none, 1 a Transparent
    /// BSDF, 2 a Glass BSDF, mixed over the principled surface by
    /// `transparency_amount`. The nodes below are -1 for none.
    pub transparency_mode: u32,
    pub transparency_amount: i32,
    pub transparency_color: i32,
    pub refraction_ior: i32,
    pub refraction_roughness: i32,
    pub visible_to_camera: bool,
    pub visible_to_diffuse: bool,
    pub visible_to_glossy: bool,
    pub visible_to_transmission: bool,
    pub cast_shadows: bool,
    pub shadow_catcher: bool,
    /// A light's visible beam (LP-40): the mesh is a volume, not a surface.
    pub volume: Option<VolumeBeam>,
    /// LP-22: the light group a glowing surface counts toward.
    pub lightgroup: Option<String>,
    /// The winning Shader's Alpha Type Constant and fog (shader item v1).
    pub look: SurfaceLook,
    /// Rounded Edge Width in metres (0 = none) and the see-through
    /// absorption (colour, density per metre; density 0 = none).
    pub rounded_edge: f32,
    /// How round the bevel profile is (0 a chamfer, 1 a full round).
    /// Cycles has no such input; tetopath's `roundEdgesRoundness` reads it.
    pub rounded_edge_roundness: f32,
    /// OpenPBR coat_darkening (linear 0..1): how strongly the coat
    /// attenuates the base. Cycles always darkens; tetopath's channel is
    /// written from this so both engines show the same material.
    pub coat_darkening: f32,
    pub absorption: ([f32; 3], f32),
    /// OpenPBR (OPM-03): the see-through inside's scattering (colour,
    /// density per metre, anisotropy; density 0 = none), Thin Wall, and
    /// the see-through glass built as a principled transmission.
    pub scatter: ([f32; 3], f32, f32),
    pub thin_wall: bool,
    pub glass_principled: bool,
    /// RO-Q03 v2: bit k set where the k-th grouped Render Output's
    /// Material Group applies to this surface.
    pub output_groups: u32,
    /// A Node Material's graph mixed over this surface (NM-31), `None`
    /// for layer-only materials (which then render exactly as before).
    pub node_graph: Option<RenderGraph>,
    /// A Node Material kept as a tetopath-native graph (items and links in
    /// the `.mrx` shape): the tetopath packet writes it verbatim, and the
    /// Cycles path has no form for it. `node_graph` then holds only the
    /// layer's coverage, if any.
    pub tetograph: Option<std::sync::Arc<operandi_core::tetograph::Tetograph>>,
    /// Per material value (`MaterialValue::ALL` order): the node an output
    /// AOV writes, or -1 (material_values.rs).
    pub values: [i32; MaterialValue::COUNT],
    /// The material tag's inline OSL surface, if it has one. Cycles has no
    /// OSL interpreter and renders the Principled values; the tetopath
    /// packet compiles this into an `OslShader` item (osl.rs).
    pub osl: Option<operandi_core::osl::OslShader>,
}

/// A node graph for the C bridge's general node list (NM-30).
#[derive(Clone, Debug, PartialEq)]
pub struct RenderGraph {
    /// Cycles nodes and links (node_graph::StoredGraph::flatten);
    /// `FlatValue::Driven(k)` reads op `drivers[k]`.
    pub graph: operandi_core::node_graph::FlatGraph,
    pub drivers: Vec<i32>,
    /// The op giving the Mix Shader factor (the layer's coverage), or -1
    /// for full coverage.
    pub mix: i32,
    /// Output socket names `ShaderOp::NODE` ops read (node editing).
    pub sockets: Vec<String>,
    /// Free nodes already in `graph`, with the index of their first node.
    pub free: Vec<(std::sync::Arc<operandi_core::node_view::NodeOut>, usize)>,
}
impl RenderGraph {
    /// Whether the graph moves the surface (its output's Displacement).
    pub fn displaces(&self) -> bool {
        self.graph.feeding("Displacement").is_some()
    }
}

/// What the winning Shader adds over the surface (shader item v1, §6, §8).
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct SurfaceLook {
    /// Alpha Type Constant: how much of the surface is held out of the
    /// picture's alpha (1 − Alpha Value); 0 for the other types.
    pub holdout: f32,
    pub fog: Option<Fog>,
}

/// Shader fog (§8): the surface's colour blends toward `color` by a factor
/// from the camera distance; the C side builds it for camera rays only.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Fog {
    /// `OC_FOG_*`: 1 Linear, 2 Exponential, 3 Layered, 4 Underwater.
    pub kind: u32,
    pub color: [f32; 3],
    /// Underwater only: the world colour instead of `color` (SH-5).
    pub use_environment: bool,
    pub start: f32,
    pub end: f32,
    pub density: f32,
}
impl Fog {
    pub fn of(shader: &operandi_core::shader_tree::ShaderChannels) -> Option<Fog> {
        use operandi_core::shader_tree::FogType;
        let m = &shader.more;
        let kind = match m.fog_type {
            FogType::None => return None,
            FogType::Linear => 1,
            FogType::Exponential => 2,
            FogType::Layered => 3,
            FogType::Underwater => 4,
        };
        Some(Fog {
            kind,
            color: m.fog_color.map(|c| c as f32),
            use_environment: kind == 4 && m.fog_use_environment,
            start: m.fog_start as f32,
            end: m.fog_end as f32,
            density: m.fog_density as f32,
        })
    }
}

/// LM-30..32 as a Cycles volume scatter: colour, density and the fade
/// with distance from the light.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct VolumeBeam {
    pub color: [f32; 3],
    pub density: f32,
    pub attenuation: f32,
    pub origin: [f32; 3],
}
impl RenderShader {
    /// Compiles a tree surface through its MaterialX form (materials
    /// architecture stages 3-4, docs/MATERIALX_GRAPHS.md): the surface is
    /// written as its MaterialX graph, and what Cycles renders is that
    /// graph read back, the same text a scene file saves. This is the only
    /// way a surface reaches Cycles; the direct route from the layers
    /// retired with stage 4. Debug builds check the graph against the
    /// surface it came from; a graph that can't be read back (a writer
    /// bug, which the round-trip tests guard) renders as the default
    /// clay rather than from the layers.
    pub fn compile_through_graph(p: &Principled, scene: &Scene) -> Self {
        use operandi_core::materialx::tree;
        let graph = match tree::read(&tree::write(p, scene, "Surface")) {
            Ok(graph) => {
                debug_assert!(
                    graph == *p,
                    "the tree's MaterialX graph reads back differently"
                );
                graph
            }
            Err(e) => {
                debug_assert!(false, "the tree's MaterialX graph doesn't read back: {e}");
                eprintln!(
                    "Operandi: a material's MaterialX graph doesn't read back ({e}); rendering clay"
                );
                operandi_core::shader_tree::ShaderTree::default()
                    .evaluate(&operandi_core::shader_eval::Context {
                        item: 0,
                        ancestors: &[],
                        material: operandi_core::material::DEFAULT_MATERIAL,
                        part: None,
                        sets: &[],
                        locators: &[],
                    })
                    .principled()
            }
        };
        Self::compile(&graph, scene)
    }

    /// Compiles a surface read from its MaterialX graph; images resolve
    /// through `scene`. Callers go through
    /// [`RenderShader::compile_through_graph`]; public so the tetopath
    /// packet's tests can compile a surface the same way.
    pub fn compile(p: &Principled, scene: &Scene) -> Self {
        let mut out = Self {
            ops: Vec::new(),
            inputs: [-1; Input::COUNT],
            images: Vec::new(),
            image_filters: Vec::new(),
            image_raw: Vec::new(),
            image_vectors: Vec::new(),
            image_extensions: Vec::new(),
            ramps: Vec::new(),
            attributes: Vec::new(),
            uv_map: None,
            bump: -1,
            normal_map: -1,
            displacement: -1,
            coat_bump: p.coat_bump as f32,
            transparency_mode: 0,
            transparency_amount: -1,
            transparency_color: -1,
            refraction_ior: -1,
            refraction_roughness: -1,
            visible_to_camera: p.shader.visible_to_camera,
            visible_to_diffuse: p.shader.visible_to_indirect,
            visible_to_glossy: p.shader.visible_to_reflection,
            visible_to_transmission: p.shader.visible_to_refraction,
            cast_shadows: p.shader.cast_shadows,
            shadow_catcher: p.shader.alpha_type == AlphaType::ShadowCatcher,
            volume: None,
            lightgroup: None,
            look: SurfaceLook {
                holdout: if p.shader.alpha_type == AlphaType::Constant {
                    (1.0 - p.shader.alpha_value.clamp(0.0, 1.0)) as f32
                } else {
                    0.0
                },
                fog: Fog::of(&p.shader),
            },
            rounded_edge: p.rounded_edge.map_or(0.0, |r| r.width) as f32,
            rounded_edge_roundness: p.rounded_edge.map_or(1.0, |r| r.roundness) as f32,
            coat_darkening: p.coat_darkening as f32,
            absorption: p
                .absorption
                .map_or(([1.0; 3], 0.0), |(c, d)| (c.map(|v| v as f32), d as f32)),
            scatter: p.scatter.map_or(([1.0; 3], 0.0, 0.0), |(c, d, g)| {
                (c.map(|v| v as f32), d as f32, g as f32)
            }),
            thin_wall: p.thin_walled,
            glass_principled: p.glass_principled,
            output_groups: 0,
            node_graph: None,
            tetograph: None,
            values: [-1; MaterialValue::COUNT],
            osl: None,
        };
        let mut seen: Vec<(Expr, bool, i32)> = Vec::new();
        // Colour inputs read their pictures as sRGB; numbers (roughness,
        // metal, alpha, heights) read them as plain data, so an 8-bit
        // roughness map isn't darkened by the sRGB curve.
        for (input, expr) in &p.inputs {
            out.inputs[*input as usize] = out.emit(expr, !input.is_colour(), scene, &mut seen);
        }
        if let Some(e) = &p.bump {
            out.bump = out.emit(e, true, scene, &mut seen);
        }
        // Normal maps are directions, not colours: their images are read
        // without the colour conversion.
        if let Some(e) = &p.normal_map {
            out.normal_map = out.emit(e, true, scene, &mut seen);
        }
        if let Some(e) = &p.displacement {
            out.displacement = out.emit(e, true, scene, &mut seen);
        }
        if let Some(s) = &p.see_through {
            out.transparency_amount = out.emit(&s.amount, true, scene, &mut seen);
            out.transparency_color = out.emit(&s.color, false, scene, &mut seen);
            out.transparency_mode = match s.kind {
                SeeThroughKind::Transparent => 1,
                SeeThroughKind::Glass => {
                    out.refraction_ior = out.emit(&s.ior, true, scene, &mut seen);
                    out.refraction_roughness = out.emit(&s.roughness, true, scene, &mut seen);
                    2
                }
            };
        }
        if let Some(n) = &p.node {
            // A tetopath-native graph is not Cycles-shaped: carry it as it
            // is (with this layer's exposed-input values written into its
            // root Material's channels), with the layer's coverage when
            // that isn't full.
            if let Some(mut t) = scene
                .shader_tree
                .node_graphs
                .get(n.graph)
                .and_then(|g| g.tetograph.clone())
            {
                // This layer's own values (the fold's resolved values only
                // cover stored exposed inputs; a tetopath graph's are
                // derived from its channels, so read the layer directly).
                if let Some(operandi_core::shader_tree::NodeKind::NodeMaterial(m)) =
                    scene.shader_tree.get(n.layer).map(|node| &node.kind)
                {
                    t.apply_overrides(&m.overrides);
                }
                let mix = if n.coverage == Expr::scalar(1.) {
                    -1
                } else {
                    out.emit(&n.coverage, false, scene, &mut seen)
                };
                out.tetograph = Some(std::sync::Arc::new(t));
                match &mut out.node_graph {
                    Some(g) => g.mix = mix,
                    None => {
                        out.node_graph = Some(RenderGraph {
                            graph: Default::default(),
                            drivers: Vec::new(),
                            mix,
                            sockets: Vec::new(),
                            free: Vec::new(),
                        });
                    }
                }
            } else if let Some(g) = out.compile_graph(n, scene, &mut seen) {
                // Free nodes driving channels (NE-03) came first; the Node
                // Material's nodes follow them.
                match &mut out.node_graph {
                    Some(free) => {
                        let at = free.graph.nodes.len();
                        free.graph.nodes.extend(g.graph.nodes);
                        free.graph
                            .links
                            .extend(g.graph.links.into_iter().map(|mut l| {
                                l.from += at;
                                l.to += at;
                                l
                            }));
                        free.drivers = g.drivers;
                        free.mix = g.mix;
                    }
                    None => out.node_graph = Some(g),
                }
            }
        }
        for (v, e) in &p.values {
            out.values[v.index()] = out.emit(e, !v.is_color(), scene, &mut seen);
        }
        out
    }

    /// The Node Material's graph with its drivers and coverage as ops. A
    /// graph that can't flatten (missing, unknown nodes) renders nothing:
    /// the layers show (NM-03).
    fn compile_graph(
        &mut self,
        n: &operandi_core::shader_eval::NodeUse,
        scene: &Scene,
        seen: &mut Vec<(Expr, bool, i32)>,
    ) -> Option<RenderGraph> {
        let g = scene.shader_tree.node_graphs.get(n.graph)?;
        let mut drivers = Vec::new();
        let mut values = operandi_core::node_graph::ExposedValues {
            values: n.values.clone(),
            ..Default::default()
        };
        for (name, e) in &n.drivers {
            values.drivers.insert(name.clone(), drivers.len());
            drivers.push(self.emit(e, false, scene, seen));
        }
        let graph = g.flatten(&values).ok()?;
        let mix = if n.coverage == Expr::scalar(1.) {
            -1
        } else {
            self.emit(&n.coverage, false, scene, seen)
        };
        Some(RenderGraph {
            graph,
            drivers,
            mix,
            sockets: Vec::new(),
            free: Vec::new(),
        })
    }
    /// Flattens `e` (and what it reads) into `ops`; `raw` reads its images
    /// as plain numbers.
    fn emit(
        &mut self,
        e: &Expr,
        raw: bool,
        scene: &Scene,
        seen: &mut Vec<(Expr, bool, i32)>,
    ) -> i32 {
        if let Some((_, _, i)) = seen.iter().find(|(x, r, _)| x == e && *r == raw) {
            return *i;
        }
        let blank = ShaderOp {
            op: ShaderOp::CONST,
            mode: 0,
            a: -1,
            b: -1,
            fac: -1,
            value: [0.; 3],
            image: -1,
            xform: [0.; 12],
        };
        let op = match e {
            Expr::Const(c) => ShaderOp {
                value: c.map(|v| v as f32),
                ..blank
            },
            // Graph layers render through their own node list (NM-30); a
            // tree surface never holds these viewport sums. Their average
            // if one ever arrives.
            Expr::Func(_) => ShaderOp {
                value: e.eval(&|_, _| [0.5; 4]).map(|v| v as f32),
                ..blank
            },
            // A free node's output (NE-03): its Cycles nodes join the
            // surface's node list once, and the op reads their output.
            Expr::Nodes(n) => {
                let g = self.node_graph.get_or_insert_with(|| RenderGraph {
                    graph: Default::default(),
                    drivers: Vec::new(),
                    mix: -1,
                    sockets: Vec::new(),
                    free: Vec::new(),
                });
                let start = match g.free.iter().find(|(x, _)| **x == **n) {
                    Some((_, at)) => *at,
                    None => {
                        let at = g.graph.nodes.len();
                        g.graph.nodes.extend(n.flat.nodes.iter().cloned());
                        g.graph
                            .links
                            .extend(n.flat.links.iter().cloned().map(|mut l| {
                                l.from += at;
                                l.to += at;
                                l
                            }));
                        g.free.push((n.clone(), at));
                        at
                    }
                };
                let socket = match g.sockets.iter().position(|s| *s == n.at.1) {
                    Some(i) => i,
                    None => {
                        g.sockets.push(n.at.1.clone());
                        g.sockets.len() - 1
                    }
                };
                ShaderOp {
                    op: ShaderOp::NODE,
                    a: (start + n.at.0) as i32,
                    image: socket as i32,
                    ..blank
                }
            }
            Expr::ImageColor(l) | Expr::ImageAlpha(l) => {
                let path = scene
                    .images
                    .iter()
                    .find(|i| i.id == l.image)
                    .map_or(String::new(), |i| i.path.clone());
                let filter = filter_code(l.filtering);
                // The vector comes first, so the image node (made at its
                // first read) only reads earlier nodes.
                let vector = self.emit(&l.vector, raw, scene, seen);
                let extension = tile_code(l.extension);
                let raw = u32::from(raw);
                let image = match (0..self.images.len()).position(|i| {
                    self.images[i] == path
                        && self.image_filters[i] == filter
                        && self.image_raw[i] == raw
                        && self.image_vectors[i] == vector
                        && self.image_extensions[i] == extension
                }) {
                    Some(i) => i,
                    None => {
                        self.images.push(path);
                        self.image_filters.push(filter);
                        self.image_raw.push(raw);
                        self.image_vectors.push(vector);
                        self.image_extensions.push(extension);
                        self.images.len() - 1
                    }
                } as i32;
                ShaderOp {
                    op: if matches!(e, Expr::ImageColor(..)) {
                        ShaderOp::IMAGE_COLOR
                    } else {
                        ShaderOp::IMAGE_ALPHA
                    },
                    image,
                    ..blank
                }
            }
            Expr::Locator(m) => ShaderOp {
                op: ShaderOp::LOCATOR,
                xform: m.map(|v| v as f32),
                ..blank
            },
            Expr::Planar {
                of,
                axis,
                centre,
                repeat,
                mirror,
            } => ShaderOp {
                op: ShaderOp::PLANAR,
                mode: u32::from((*axis).min(2)) | u32::from(*mirror & 3) << 2,
                a: self.emit(of, raw, scene, seen),
                value: [*centre as f32, repeat[0] as f32, repeat[1] as f32],
                ..blank
            },
            Expr::Wrap {
                of,
                axis,
                spherical,
                centre,
                repeat,
            } => ShaderOp {
                op: ShaderOp::WRAP,
                mode: u32::from((*axis).min(2)) | u32::from(*spherical) << 2,
                a: self.emit(of, raw, scene, seen),
                value: [*centre as f32, repeat[0] as f32, repeat[1] as f32],
                ..blank
            },
            Expr::Probe { of, axis, repeat } => ShaderOp {
                op: ShaderOp::PROBE,
                mode: u32::from((*axis).min(2)),
                a: self.emit(of, raw, scene, seen),
                value: [repeat[0] as f32, repeat[1] as f32, 0.],
                ..blank
            },
            Expr::Normal(m) => {
                let mut xform = [0f32; 12];
                for (k, v) in m.iter().enumerate() {
                    xform[k] = *v as f32;
                }
                ShaderOp {
                    op: ShaderOp::NORMAL,
                    xform,
                    ..blank
                }
            }
            Expr::FaceWeight { normal, face, kind } => {
                use operandi_core::shader_eval::FaceKind;
                let (code, k) = match kind {
                    FaceKind::Signed => (0, 0.),
                    FaceKind::Dominant => (1, 0.),
                    FaceKind::Power(k) => (2, *k),
                };
                ShaderOp {
                    op: ShaderOp::FACE_WEIGHT,
                    mode: u32::from((*face).min(5)) | code << 3,
                    a: self.emit(normal, raw, scene, seen),
                    value: [k as f32, 0., 0.],
                    ..blank
                }
            }
            Expr::Facing(normal, axis) => ShaderOp {
                op: ShaderOp::FACING,
                mode: u32::from((*axis).min(2)),
                a: self.emit(normal, raw, scene, seen),
                ..blank
            },
            Expr::Falloff { of, kind, amount } => {
                use operandi_core::texture_locator::FalloffType as F;
                ShaderOp {
                    op: ShaderOp::FALLOFF,
                    mode: match kind {
                        F::Cubic => 0,
                        F::Spherical => 1,
                        F::LinearX => 2,
                        F::LinearY => 3,
                        F::LinearZ => 4,
                    },
                    a: self.emit(of, raw, scene, seen),
                    value: amount.map(|v| v as f32),
                    ..blank
                }
            }
            Expr::MeshUv {
                map,
                repeat,
                rotation,
            } => {
                if self.uv_map.is_none() {
                    self.uv_map = map.clone();
                }
                ShaderOp {
                    op: ShaderOp::UV,
                    value: [
                        repeat[0] as f32,
                        repeat[1] as f32,
                        rotation.to_radians() as f32,
                    ],
                    ..blank
                }
            }
            Expr::Tile(a, tiling) => ShaderOp {
                op: ShaderOp::TILE,
                mode: tile_code(tiling[0]) | tile_code(tiling[1]) << 2,
                a: self.emit(a, raw, scene, seen),
                ..blank
            },
            Expr::Inside(a, clip) => ShaderOp {
                op: ShaderOp::INSIDE,
                mode: u32::from(clip[0]) | u32::from(clip[1]) << 1,
                a: self.emit(a, raw, scene, seen),
                ..blank
            },
            Expr::Pattern(p) => {
                let (mode, params) = pattern_params(&p.pattern, p.axis);
                ShaderOp {
                    op: ShaderOp::PATTERN,
                    mode,
                    a: self.emit(&p.vector, raw, scene, seen),
                    xform: params,
                    ..blank
                }
            }
            Expr::CellRandom(p) => {
                let (mode, params) = pattern_params(&p.pattern, p.axis);
                ShaderOp {
                    op: ShaderOp::CELL_RANDOM,
                    mode,
                    a: self.emit(&p.vector, raw, scene, seen),
                    xform: params,
                    ..blank
                }
            }
            Expr::HsvVary {
                color,
                random,
                amounts,
            } => ShaderOp {
                op: ShaderOp::HSV_VARY,
                a: self.emit(color, raw, scene, seen),
                b: self.emit(random, raw, scene, seen),
                value: amounts.map(|v| v as f32),
                ..blank
            },
            Expr::BiasGain(a, bias, gain) => ShaderOp {
                op: ShaderOp::BIAS_GAIN,
                a: self.emit(a, raw, scene, seen),
                value: [*bias as f32, *gain as f32, 0.],
                ..blank
            },
            // A picture read through Luma is a number: an image on a
            // number effect (Diffuse Amount, a mask...) is always read that
            // way in shader_eval, even where it is folded into a colour
            // input, as Diffuse Amount is into Base Color. Its picture
            // stays plain data, not sRGB-decoded.
            Expr::Luma(a) => ShaderOp {
                op: ShaderOp::LUMA,
                a: self.emit(a, true, scene, seen),
                ..blank
            },
            Expr::Channel(a, k) => ShaderOp {
                op: ShaderOp::CHANNEL,
                mode: u32::from(*k),
                a: self.emit(a, raw, scene, seen),
                ..blank
            },
            Expr::Gamma(a, power) => ShaderOp {
                op: ShaderOp::GAMMA,
                a: self.emit(a, raw, scene, seen),
                value: [*power as f32; 3],
                ..blank
            },
            Expr::Mix { mode, fac, a, b } => ShaderOp {
                op: ShaderOp::MIX,
                mode: mode.cycles_code(),
                fac: self.emit(fac, raw, scene, seen),
                a: self.emit(a, raw, scene, seen),
                b: self.emit(b, raw, scene, seen),
                ..blank
            },
            Expr::Attribute { name, alpha } => {
                let at = match self.attributes.iter().position(|a| a == name) {
                    Some(i) => i,
                    None => {
                        self.attributes.push(name.clone());
                        self.attributes.len() - 1
                    }
                };
                ShaderOp {
                    op: if *alpha {
                        ShaderOp::ATTRIBUTE_ALPHA
                    } else {
                        ShaderOp::ATTRIBUTE_COLOR
                    },
                    image: at as i32,
                    ..blank
                }
            }
            Expr::Hsv {
                of,
                hue_scale,
                hue_shift,
                saturation_scale,
            } => ShaderOp {
                op: ShaderOp::HSV,
                a: self.emit(of, raw, scene, seen),
                value: [
                    *hue_scale as f32,
                    *hue_shift as f32,
                    *saturation_scale as f32,
                ],
                ..blank
            },
            Expr::Occlusion {
                rays,
                distance,
                same_surface,
                inside,
                toward,
            } => ShaderOp {
                op: ShaderOp::OCCLUSION,
                mode: u32::from(*same_surface) | u32::from(*inside) << 1 | toward.code() << 2,
                value: [*distance as f32, 0.0, 0.0],
                image: (*rays).min(1024) as i32,
                ..blank
            },
            Expr::Geometry(g) => ShaderOp {
                op: ShaderOp::GEOMETRY,
                mode: g.code(),
                ..blank
            },
            Expr::LocatorIncidence(p) => ShaderOp {
                op: ShaderOp::LOCATOR_INCIDENCE,
                value: p.map(|v| v as f32),
                ..blank
            },
            Expr::DistanceTo(p) => ShaderOp {
                op: ShaderOp::DISTANCE,
                value: p.map(|v| v as f32),
                ..blank
            },
            Expr::Ramp {
                input,
                lo,
                hi,
                stops,
                alpha,
            } => {
                let a = self.emit(input, raw, scene, seen);
                let table: Vec<[f32; 4]> = stops.iter().map(|s| s.map(|v| v as f32)).collect();
                // The colour and alpha reads of one curve share a table.
                let start = self
                    .ramps
                    .windows(table.len().max(1))
                    .position(|w| w == table.as_slice())
                    .unwrap_or_else(|| {
                        self.ramps.extend(&table);
                        self.ramps.len() - table.len()
                    });
                ShaderOp {
                    op: if *alpha {
                        ShaderOp::RAMP_ALPHA
                    } else {
                        ShaderOp::RAMP_COLOR
                    },
                    mode: table.len() as u32,
                    a,
                    value: [*lo as f32, *hi as f32, 0.0],
                    image: start as i32,
                    ..blank
                }
            }
        };
        self.ops.push(op);
        let i = (self.ops.len() - 1) as i32;
        seen.push((e.clone(), raw, i));
        i
    }
    /// An input's value when it is a plain constant.
    pub fn constant(&self, input: Input) -> Option<[f32; 3]> {
        let i = self.inputs[input as usize];
        let op = self.ops.get(usize::try_from(i).ok()?)?;
        (op.op == ShaderOp::CONST).then_some(op.value)
    }
    /// Every node reads only nodes before it, images exist, numbers are
    /// finite: what the C bridge relies on.
    pub fn is_valid(&self) -> bool {
        let earlier = |i: usize, r: i32| r >= 0 && (r as usize) < i;
        self.ops.iter().enumerate().all(|(i, o)| {
            o.value.iter().chain(&o.xform).all(|v| v.is_finite())
                && match o.op {
                    ShaderOp::CONST | ShaderOp::LOCATOR | ShaderOp::UV => true,
                    ShaderOp::IMAGE_COLOR | ShaderOp::IMAGE_ALPHA => {
                        o.image >= 0
                            && (o.image as usize) < self.images.len()
                            && self
                                .image_vectors
                                .get(o.image as usize)
                                .is_some_and(|&v| v == -1 || earlier(i, v))
                    }
                    ShaderOp::LUMA | ShaderOp::GAMMA => earlier(i, o.a),
                    ShaderOp::PLANAR => earlier(i, o.a) && (o.mode & 3) < 3 && o.mode < 16,
                    ShaderOp::WRAP => earlier(i, o.a) && (o.mode & 3) < 3 && o.mode < 8,
                    ShaderOp::PROBE => earlier(i, o.a) && o.mode < 3,
                    ShaderOp::NORMAL => true,
                    ShaderOp::FACE_WEIGHT => earlier(i, o.a) && (o.mode & 7) < 6 && o.mode < 24,
                    ShaderOp::FACING => earlier(i, o.a) && o.mode < 3,
                    ShaderOp::FALLOFF => earlier(i, o.a) && o.mode < 5,
                    ShaderOp::TILE => earlier(i, o.a) && o.mode < 16,
                    ShaderOp::INSIDE => earlier(i, o.a) && o.mode < 4,
                    ShaderOp::PATTERN | ShaderOp::CELL_RANDOM => earlier(i, o.a) && o.mode < 10,
                    ShaderOp::HSV_VARY => earlier(i, o.a) && earlier(i, o.b),
                    ShaderOp::BIAS_GAIN => earlier(i, o.a),
                    ShaderOp::CHANNEL => earlier(i, o.a) && o.mode < 3,
                    ShaderOp::MIX => earlier(i, o.a) && earlier(i, o.b) && earlier(i, o.fac),
                    ShaderOp::GEOMETRY => o.mode < 7,
                    ShaderOp::DISTANCE | ShaderOp::LOCATOR_INCIDENCE => true,
                    ShaderOp::HSV => earlier(i, o.a),
                    ShaderOp::OCCLUSION => o.mode < 16 && (1..=1024).contains(&o.image),
                    ShaderOp::ATTRIBUTE_COLOR | ShaderOp::ATTRIBUTE_ALPHA => {
                        o.image >= 0 && (o.image as usize) < self.attributes.len()
                    }
                    // Checked against the node list below.
                    ShaderOp::NODE => true,
                    ShaderOp::RAMP_COLOR | ShaderOp::RAMP_ALPHA => {
                        earlier(i, o.a)
                            && o.mode >= 2
                            && o.image >= 0
                            && o.image as usize + o.mode as usize <= self.ramps.len()
                    }
                    _ => false,
                }
        }) && self.ramps.iter().flatten().all(|v| v.is_finite())
            && self.image_filters.len() == self.images.len()
            && self.image_raw.len() == self.images.len()
            && self.image_vectors.len() == self.images.len()
            && self.image_extensions.len() == self.images.len()
            && self.image_extensions.iter().all(|&e| e < 4)
            && self.image_filters.iter().all(|&f| f < 3)
            && self.coat_bump.is_finite()
            && self.transparency_mode < 3
            && (self.transparency_mode == 0
                || (self.transparency_amount >= 0 && self.transparency_color >= 0))
            && (self.transparency_mode != 2
                || (self.refraction_ior >= 0 && self.refraction_roughness >= 0))
            && self
                .inputs
                .iter()
                .chain([
                    &self.bump,
                    &self.normal_map,
                    &self.displacement,
                    &self.transparency_amount,
                    &self.transparency_color,
                    &self.refraction_ior,
                    &self.refraction_roughness,
                ])
                .chain(
                    self.node_graph
                        .iter()
                        .flat_map(|g| g.drivers.iter().chain([&g.mix])),
                )
                .all(|&i| i == -1 || (i >= 0 && (i as usize) < self.ops.len()))
            && self.ops.iter().all(|o| {
                o.op != ShaderOp::NODE
                    || self.node_graph.as_ref().is_some_and(|g| {
                        o.a >= 0
                            && (o.a as usize) < g.graph.nodes.len()
                            && o.image >= 0
                            && (o.image as usize) < g.sockets.len()
                    })
            })
            && self.node_graph.as_ref().is_none_or(|g| {
                let n = g.graph.nodes.len();
                g.graph.links.iter().all(|l| l.from < n && l.to < n)
                    && g.graph
                        .nodes
                        .iter()
                        .flat_map(|x| &x.values)
                        .all(|(_, v)| match v {
                            operandi_core::node_graph::FlatValue::Driven(k) => *k < g.drivers.len(),
                            operandi_core::node_graph::FlatValue::Float(x) => x.is_finite(),
                            operandi_core::node_graph::FlatValue::Vec3(x) => {
                                x.iter().all(|c| c.is_finite())
                            }
                            operandi_core::node_graph::FlatValue::Ramp(t) => {
                                t.iter().flatten().all(|c| c.is_finite())
                            }
                            _ => true,
                        })
            })
    }
    pub fn reads_images(&self) -> bool {
        !self.images.is_empty()
    }
    /// The mesh must carry UVs: something reads them (UV Map
    /// projection), or a normal map needs its tangent space.
    pub fn needs_uvs(&self) -> bool {
        // A node graph may read UVs anywhere (Texture Coordinate, image
        // textures, normal maps); always give it them.
        self.ops.iter().any(|o| o.op == ShaderOp::UV)
            || self.normal_map >= 0
            || self.node_graph.is_some()
    }
    pub fn displaces(&self) -> bool {
        self.displacement >= 0 || self.node_graph.as_ref().is_some_and(RenderGraph::displaces)
    }
}

/// Where the camera is and how wide it sees.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct View {
    pub position: DVec3,
    pub right: DVec3,
    pub up: DVec3,
    /// Points into the scene.
    pub forward: DVec3,
    /// Tangent of half the vertical field of view.
    pub half_height_tan: f64,
    /// An orthographic camera: half the picture's height in metres.
    pub orthographic: Option<f64>,
    /// Film offset: the picture moved by this many half-widths (x) and
    /// half-heights (y).
    pub shift: [f64; 2],
    /// Near and far clip distances.
    pub clip: (f64, f64),
    /// CP-V13: a Spherical or Cylindrical camera; `None` for perspective
    /// and orthographic.
    pub panorama: Option<Panorama>,
    /// CP-E01 depth of field; `None` renders everything sharp.
    pub dof: Option<Dof>,
}

/// A panoramic camera (CAM-Q01, CAM-Q02).
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Panorama {
    /// Cylindrical (360° around, height from the picture's shape) rather
    /// than Spherical (equirectangular).
    pub cylindrical: bool,
    /// The VR variants: the view direction at the picture's centre. The
    /// others put the camera's back there.
    pub vr: bool,
}

impl Panorama {
    /// The Cycles ranges (`OcSettings::panorama_range`) for a picture of
    /// `width` × `height` pixels.
    pub fn range(&self, width: u32, height: u32) -> [f64; 4] {
        use std::f64::consts::{FRAC_PI_2, PI};
        // Longitude runs from max at the left to min at the right (Cycles'
        // convention), centred on min + max = 0 (forward) or −2π (back).
        let (lo, hi) = if self.vr { (-PI, PI) } else { (-2.0 * PI, 0.0) };
        if self.cylindrical {
            // Square pixels: the height on the unit cylinder spans
            // 2π × height ÷ width.
            let half = PI * f64::from(height) / f64::from(width.max(1));
            [lo, hi, -half, half]
        } else {
            [lo, hi, -FRAC_PI_2, FRAC_PI_2]
        }
    }
}

/// Depth of field for Cycles (CP-E01..E06).
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Dof {
    /// Metres: Focal Length ÷ (2 × F-Stop).
    pub aperture_radius: f64,
    pub focus_distance: f64,
    /// 0 = round.
    pub blades: u32,
    /// Radians.
    pub blades_rotation: f64,
}

impl View {
    /// A pinhole view with no offset and the default clip range.
    pub fn perspective(
        position: DVec3,
        right: DVec3,
        up: DVec3,
        forward: DVec3,
        half_height_tan: f64,
    ) -> Self {
        Self {
            position,
            right,
            up,
            forward,
            half_height_tan,
            orthographic: None,
            shift: [0.0, 0.0],
            clip: DEFAULT_CLIP,
            panorama: None,
            dof: None,
        }
    }
}

/// Clip range when a camera's Clipping is off.
pub const DEFAULT_CLIP: (f64, f64) = (0.01, 1.0e5);

/// How a scene light is shaped in Cycles.
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum LightShape {
    /// Angular diameter, radians (the light's Spread Angle).
    Sun {
        angle: f32,
    },
    Point {
        radius: f32,
    },
    /// `size` is the full cone angle; `blend` the soft fraction (0..1).
    Spot {
        radius: f32,
        size: f32,
        blend: f32,
    },
    /// Width and height in metres along the light's right and up axes.
    Area {
        size: [f32; 2],
        ellipse: bool,
    },
    /// LP-PO: a Cycles area-light portal of that size. It makes no light;
    /// it guides how the world's light is sampled through it.
    Portal {
        size: [f32; 2],
        ellipse: bool,
    },
}

/// One scene light for Cycles.
#[derive(Clone, Debug, PartialEq)]
pub struct SceneLight {
    pub shape: LightShape,
    pub position: DVec3,
    pub right: DVec3,
    pub up: DVec3,
    /// Direction the light travels (the light item's -Z in world space).
    pub direction: DVec3,
    /// Strength per colour channel: colour × power × (1 − dissolve).
    pub strength: [f32; 3],
    pub cast_shadow: bool,
    pub visible_to_camera: bool,
    pub affects_diffuse: bool,
    pub affects_specular: bool,
    /// tetopath only: soft-shadow rays per hit (1..16), jitter (0..1) and
    /// normal offset (metres). Cycles ray-traces from the light's size.
    pub shadow_samples: u32,
    pub shadow_softness: f64,
    pub shadow_bias: f64,
    /// tetopath only: an area light emits from both faces.
    pub two_sided: bool,
    /// tetopath only: a helper card that bounces light into the scene
    /// instead of lighting it directly. Cycles has no such flag.
    pub bounce_card: bool,
    /// The light's part in the rig (tetopath's `role`).
    pub role: operandi_core::camera_light::LightRole,
    /// LP-20 / LP-21: the light's shape is seen in reflections /
    /// through refraction. Cycles can't tell the two apart: either one
    /// lets every bounced ray hit the light (multiple importance sampling
    /// on), provisional (LPROP-Q05).
    pub visible_to_reflection: bool,
    pub visible_to_refraction: bool,
    /// LP-PH: the photometric light's IES file text; Cycles shapes the
    /// light by it (the strength then multiplies the file's own watts).
    pub ies: Option<std::sync::Arc<str>>,
    /// LP-22: the light group (its own pass) the light counts toward.
    pub lightgroup: Option<String>,
    /// Light-material image layers projected through a spot's cone:
    /// image, Cycles Mix type, opacity.
    pub layers: Vec<(String, u32, f32)>,
    /// tan(half the cone) for the layers' projection; 0 = none.
    pub gobo_tan_half: f32,
    /// LP-30..32: the receiver light sets it lights (and whose blockers
    /// shadow it); `None` = all.
    pub light_membership: Option<u64>,
    /// The sets whose blockers shadow it when that differs from
    /// `light_membership` (a shader item v1 light copy); `None` = the same.
    pub shadow_membership: Option<u64>,
    /// Direct Caustics: this light only casts caustics through glass
    /// (a copy of a scene light at its Affect Caustics share).
    pub caustics_only: bool,
}

/// What a surface's winning Shader asks of the lights (shader item v1):
/// Light Linking (§7), the Direct Illum Multiplier (§4) and Receive
/// Shadows (§5).
#[derive(Clone, Debug, PartialEq)]
pub struct ShaderLightRule {
    /// Include or Exclude, and the light group's members.
    pub link: Option<(LinkMode, Vec<u64>)>,
    pub direct: f64,
    pub receive_shadows: bool,
}
impl Default for ShaderLightRule {
    fn default() -> Self {
        Self {
            link: None,
            direct: 1.0,
            receive_shadows: true,
        }
    }
}
impl ShaderLightRule {
    /// The rule of `shader`; a light group that is gone links nothing.
    pub fn of(shader: &ShaderChannels, scene: &Scene) -> Self {
        let m = &shader.more;
        Self {
            link: m
                .light_group
                .filter(|g| scene.group(*g).is_some())
                .map(|g| (m.link_mode, scene.group_members(g))),
            direct: m.direct_multiplier.max(0.0),
            receive_shadows: shader.receive_shadows,
        }
    }
    pub fn is_plain(&self) -> bool {
        *self == Self::default()
    }
    /// Whether light item `light` lights these surfaces at all.
    fn lights(&self, light: u64) -> bool {
        match &self.link {
            None => true,
            Some((LinkMode::Include, members)) => members.contains(&light),
            Some((LinkMode::Exclude, members)) => !members.contains(&light),
        }
    }
    /// The light copy these surfaces need: (strength factor, shadows).
    fn variant(&self) -> (u64, bool) {
        (self.direct.to_bits(), self.receive_shadows)
    }
}

/// One extra copy of a light for surfaces whose shader scales direct
/// light or ignores shadows: the light's strength × `direct`, lighting
/// only `membership`; with `receive_shadows` off nothing shadows it.
#[derive(Clone, Debug, PartialEq)]
pub struct LightVariant {
    pub light: u64,
    pub direct: f64,
    pub receive_shadows: bool,
    pub membership: u64,
}

/// LP-30..32 Light Linking as Cycles light sets. Each linked light is one
/// rule; every item gets the receiver set of the rules that leave it out
/// (set 0 = no rule leaves it out). A light lights a set unless its own rule
/// leaves that set's items out. Shadows follow the same sets, so an item a
/// light doesn't light doesn't cast that light's shadow either (GRP-Q06).
/// Cycles has 64 sets; items past the 63rd distinct combination share set
/// 0 (`light_notes` says so).
///
/// Shader item v1: a surface's winning Shader can add its own Light
/// Linking, Direct Illum Multiplier and Receive Shadows off. Those surfaces
/// get receiver sets of their own (`surfaces`); every light then has a
/// rule, and each (multiplier, shadows) combination other than the plain
/// one gets copies of the lights (`variants`) that light only those sets.
/// Approximations: the default studio sun, cylinder and mesh lights, and
/// the world are not copied (they light such surfaces at full strength).
#[derive(Clone, Debug, Default, PartialEq)]
pub struct LinkSets {
    pub receiver: std::collections::BTreeMap<u64, u32>,
    /// Receiver sets of surfaces with a non-plain shader rule.
    pub surfaces: Vec<(u64, ShaderLightRule, u32)>,
    pub membership: std::collections::BTreeMap<u64, u64>,
    /// The sets whose blockers shadow each light: every set it lights,
    /// whatever the variant. Empty when it equals `membership`.
    pub shadow: std::collections::BTreeMap<u64, u64>,
    pub variants: Vec<LightVariant>,
    pub overflow: bool,
}

impl LinkSets {
    /// The receiver set of item `item`'s surfaces under `rule`.
    pub fn set_for(&self, item: u64, rule: &ShaderLightRule) -> u32 {
        if !rule.is_plain()
            && let Some((.., set)) = self
                .surfaces
                .iter()
                .find(|(i, r, _)| *i == item && r == rule)
        {
            return *set;
        }
        self.receiver.get(&item).copied().unwrap_or(0)
    }
}

/// The distinct non-plain shader rules on each mesh item's polygons.
fn shader_rules(scene: &Scene) -> Vec<(u64, ShaderLightRule)> {
    let tree = scene.shading_tree();
    let special = tree.nodes.iter().any(|n| match &n.kind {
        NodeKind::Shader(s) => !ShaderLightRule::of(s, scene).is_plain(),
        _ => false,
    });
    if !special {
        return Vec::new();
    }
    let mut out = Vec::new();
    for item in scene.items.iter().filter(|i| i.is_mesh()) {
        let ancestors = scene.item_ancestors(item.id);
        let locators = scene.locator_frames(item.id);
        let mut sets: Vec<Vec<&str>> = vec![Vec::new(); item.mesh.faces.len()];
        for (name, faces) in &item.mesh.attributes.polygon_sets {
            for &f in faces {
                if let Some(list) = sets.get_mut(f as usize) {
                    list.push(name.as_str());
                }
            }
        }
        let mut seen = std::collections::HashSet::new();
        for (face, sets) in item.mesh.faces.iter().zip(&sets) {
            if !seen.insert((face.material.as_str(), face.part.as_deref(), sets.clone())) {
                continue;
            }
            let ctx = Context {
                item: item.id,
                ancestors: &ancestors,
                material: &face.material,
                part: face.part.as_deref(),
                sets,
                locators: &locators,
            };
            let surface = tree.evaluate(&ctx);
            // A saved graph pinned here brings its own Shader settings.
            let shader = if scene.material_pins.is_empty() {
                surface.shader
            } else {
                operandi_core::materialx::saved::surface(scene, &ctx, surface.principled()).shader
            };
            let rule = ShaderLightRule::of(&shader, scene);
            if !rule.is_plain() && !out.iter().any(|(i, r)| *i == item.id && *r == rule) {
                out.push((item.id, rule));
            }
        }
    }
    out
}

pub fn link_sets(scene: &Scene) -> LinkSets {
    let surface_rules = shader_rules(scene);
    // The lights that render, each with its own linking rule (if any) and
    // its group's members.
    type Rule<'a> = (
        u64,
        Option<&'a operandi_core::camera_light::LightLinking>,
        Option<Vec<u64>>,
    );
    let rules: Vec<Rule> = scene
        .items
        .iter()
        .filter_map(|i| {
            let l = i.light.as_ref()?;
            if !l.renders(scene.shows(i)) || !l.kind.emits() {
                return None;
            }
            let link = l.linking.as_ref().filter(|k| k.control);
            // Without shader rules only linked lights need sets.
            if link.is_none() && surface_rules.is_empty() {
                return None;
            }
            let members = link
                .and_then(|k| k.group)
                .filter(|g| scene.group(*g).is_some())
                .map(|g| scene.group_members(g));
            Some((i.id, link, members))
        })
        .collect();
    let mut out = LinkSets::default();
    if rules.is_empty() {
        return out;
    }
    let plain = ShaderLightRule::default();
    // Every receiver: each item under the plain rule, then the surfaces
    // with rules of their own.
    let receivers: Vec<(u64, &ShaderLightRule)> = scene
        .items
        .iter()
        .map(|i| (i.id, &plain))
        .chain(surface_rules.iter().map(|(i, r)| (*i, r)))
        .collect();
    // A set is a pattern of lights left out plus the light copy it needs.
    type Pattern = (Vec<bool>, (u64, bool));
    let mut patterns: Vec<Pattern> = vec![(vec![false; rules.len()], plain.variant())];
    for (item, rule) in receivers {
        let left_out: Vec<bool> = rules
            .iter()
            .map(|(light, link, members)| {
                link.is_some_and(|k| !k.lights(item, members.as_deref())) || !rule.lights(*light)
            })
            .collect();
        let pattern = (left_out, rule.variant());
        let set = match patterns.iter().position(|p| *p == pattern) {
            Some(s) => s,
            None if patterns.len() < 64 => {
                patterns.push(pattern);
                patterns.len() - 1
            }
            None => {
                out.overflow = true;
                0
            }
        };
        if rule.is_plain() {
            out.receiver.insert(item, set as u32);
        } else {
            out.surfaces.push((item, rule.clone(), set as u32));
        }
    }
    let mut variants: Vec<(u64, bool)> = Vec::new();
    for (_, v) in &patterns {
        if *v != plain.variant() && !variants.contains(v) {
            variants.push(*v);
        }
    }
    for (k, (light, ..)) in rules.iter().enumerate() {
        let lit = |want: Option<(u64, bool)>| {
            let mut mask = 0u64;
            for (s, (p, v)) in patterns.iter().enumerate() {
                if !p[k] && want.is_none_or(|w| w == *v) {
                    mask |= 1 << s;
                }
            }
            mask
        };
        out.membership.insert(*light, lit(Some(plain.variant())));
        if !variants.is_empty() {
            out.shadow.insert(*light, lit(None));
        }
        for &(direct, receive_shadows) in &variants {
            let membership = lit(Some((direct, receive_shadows)));
            if membership != 0 {
                out.variants.push(LightVariant {
                    light: *light,
                    direct: f64::from_bits(direct),
                    receive_shadows,
                    membership,
                });
            }
        }
    }
    out
}

/// LM-01 / LM-04: the light material's Enable and Opacity scale the light
/// (with one material, Opacity dims it; off is off).
pub fn material_factor(light: &LightSettings) -> f64 {
    if light.stored.material_enabled {
        light.stored.opacity.clamp(0.0, 1.0)
    } else {
        0.0
    }
}

/// Cycles Mix Color type (NodeMix) for a light blend mode.
pub fn mix_type(blend: operandi_core::camera_light::LightBlend) -> u32 {
    use operandi_core::camera_light::LightBlend as B;
    match blend {
        B::Normal => 0,
        B::Add => 1,
        B::Multiply => 2,
        B::Subtract => 3,
        B::Screen => 4,
        B::Overlay => 9,
    }
}

/// LP-DM-01: the scene's dome lights as one even world radiance (linear
/// RGB): colour × Radiance × (1 − Dissolve), added to the world for every
/// ray but camera rays.
pub fn scene_dome(scene: &Scene) -> [f32; 3] {
    let mut out = [0.0f64; 3];
    for item in &scene.items {
        let Some(l) = item.light.as_ref() else {
            continue;
        };
        if l.kind != LightKind::Dome || !l.renders(scene.shows(item)) {
            continue;
        }
        let k = l.intensity * material_factor(l) * (1.0 - l.dissolve);
        for (o, c) in out.iter_mut().zip(l.color) {
            *o += c * k;
        }
    }
    out.map(|v| v as f32)
}

/// LP-22: the LPE Labels of lights that render, each once, in item order.
pub fn scene_light_groups(scene: &Scene) -> Vec<String> {
    let mut out: Vec<String> = Vec::new();
    for item in &scene.items {
        if let Some(l) = item.light.as_ref()
            && l.renders(scene.shows(item))
            && l.kind.has_visible_rows()
            && !l.lpe_label.is_empty()
            && !out.contains(&l.lpe_label)
        {
            out.push(l.lpe_label.clone());
        }
    }
    out
}

/// Segments round a beam volume.
const BEAM_SEGMENTS: usize = 32;

/// LP-40..44: each light's visible beam as a closed volume mesh — a
/// cylinder down a directional light's −Z (Radius × Height), a cone from a
/// spot (Base widening by the Cone Angle over Height), a sphere round a
/// point or photometric light (Sphere Radius) — filled with Scattering
/// Color at Density, fading by Light Attenuation per metre from the light.
/// Light Shift isn't rendered (LPROP-Q20).
pub fn light_volumes(scene: &Scene) -> Result<Vec<RenderMesh>> {
    let mut out = Vec::new();
    for item in &scene.items {
        let Some(l) = item.light.as_ref() else {
            continue;
        };
        let Some(v) = l
            .volumetrics
            .as_ref()
            .filter(|v| v.enabled && v.density > 0.0)
        else {
            continue;
        };
        if !l.renders(scene.shows(item)) || !l.kind.has_volumetrics() {
            continue;
        }
        let world = scene.world_matrix(item.id)?;
        let origin = world.transform_point3(DVec3::ZERO);
        let (rings, top, bottom): (Vec<(f64, f64)>, bool, bool) = match l.kind {
            LightKind::Directional => (vec![(0.0, v.radius), (-v.height, v.radius)], true, true),
            LightKind::Spot => {
                let spread = (l.cone_angle / 2.0).min(1.5).tan();
                (
                    vec![(0.0, v.radius), (-v.height, v.radius + v.height * spread)],
                    true,
                    true,
                )
            }
            _ => {
                let n = 16;
                let rings = (1..n)
                    .map(|k| {
                        let a = std::f64::consts::PI * k as f64 / n as f64;
                        (v.sphere_radius * a.cos(), v.sphere_radius * a.sin())
                    })
                    .collect();
                (rings, false, false)
            }
        };
        let mut positions: Vec<[f32; 3]> = Vec::new();
        let mut triangles: Vec<[u32; 3]> = Vec::new();
        let p = |x: f64, y: f64, z: f64| {
            world
                .transform_point3(DVec3::new(x, y, z))
                .as_vec3()
                .to_array()
        };
        let n = BEAM_SEGMENTS as u32;
        for (z, r) in &rings {
            for k in 0..BEAM_SEGMENTS {
                let a = k as f64 / BEAM_SEGMENTS as f64 * std::f64::consts::TAU;
                positions.push(p(r * a.cos(), r * a.sin(), *z));
            }
        }
        for ring in 0..rings.len() as u32 - 1 {
            for k in 0..n {
                let (a, b) = (ring * n + k, ring * n + (k + 1) % n);
                let (c, d) = (a + n, b + n);
                triangles.push([a, c, d]);
                triangles.push([a, d, b]);
            }
        }
        // Caps (cylinder, cone) or poles (sphere) close the volume.
        let last = (rings.len() as u32 - 1) * n;
        let (first_z, last_z) = (rings[0].0, rings[rings.len() - 1].0);
        let close = |positions: &mut Vec<[f32; 3]>,
                     triangles: &mut Vec<[u32; 3]>,
                     z: f64,
                     start: u32,
                     flip: bool| {
            let centre = positions.len() as u32;
            positions.push(p(0.0, 0.0, z));
            for k in 0..n {
                let (a, b) = (start + k, start + (k + 1) % n);
                triangles.push(if flip { [centre, b, a] } else { [centre, a, b] });
            }
        };
        if top {
            close(&mut positions, &mut triangles, first_z, 0, true);
        } else {
            close(&mut positions, &mut triangles, v.sphere_radius, 0, true);
        }
        if bottom {
            close(&mut positions, &mut triangles, last_z, last, false);
        } else {
            close(
                &mut positions,
                &mut triangles,
                -v.sphere_radius,
                last,
                false,
            );
        }
        let smooth = vec![0; triangles.len()];
        out.push(RenderMesh {
            positions,
            triangles,
            smooth,
            uvs: Vec::new(),
            light_set: 0,
            light_membership: None,
            attributes: Vec::new(),
            normals: Vec::new(),
            transform: None,
            name: item.name.clone(),
            asset_name: item.name.clone(),
            material_name: item.name.clone(),
            segment_color: operandi_core::render_outputs::segment_color(item.id, ""),
            item_id: item.id,
            principled: None,
            shader: Some(beam_shader(v, origin)),
        });
    }
    Ok(out)
}

/// A light's volumetric beam as a shader: a volume only, so no surface relief
/// or see-through part.
fn beam_shader(v: &operandi_core::camera_light::Volumetrics, origin: DVec3) -> RenderShader {
    RenderShader {
        ops: Vec::new(),
        inputs: [-1; Input::COUNT],
        images: Vec::new(),
        image_filters: Vec::new(),
        image_raw: Vec::new(),
        image_vectors: Vec::new(),
        image_extensions: Vec::new(),
        ramps: Vec::new(),
        attributes: Vec::new(),
        uv_map: None,
        bump: -1,
        normal_map: -1,
        displacement: -1,
        coat_bump: 0.0,
        transparency_mode: 0,
        transparency_amount: -1,
        transparency_color: -1,
        refraction_ior: -1,
        refraction_roughness: -1,
        visible_to_camera: true,
        visible_to_diffuse: true,
        visible_to_glossy: true,
        visible_to_transmission: true,
        cast_shadows: true,
        shadow_catcher: false,
        volume: Some(VolumeBeam {
            color: v.color.map(|c| c as f32),
            density: v.density as f32,
            attenuation: v.attenuation as f32,
            origin: origin.as_vec3().to_array(),
        }),
        lightgroup: None,
        look: SurfaceLook::default(),
        rounded_edge: 0.0,
        rounded_edge_roundness: 1.0,
        coat_darkening: 1.0,
        absorption: ([1.0; 3], 0.0),
        scatter: ([1.0; 3], 0.0, 0.0),
        thin_wall: false,
        glass_principled: false,
        output_groups: 0,
        node_graph: None,
        tetograph: None,
        values: [-1; MaterialValue::COUNT],
        osl: None,
    }
}

/// One environment of the render world (environments-2026-11-09, "ENV"):
/// its Environment Material, Intensity, which ray kinds see it, and its
/// item's up axis. `Settings::world` lists them newest first; each ray kind
/// sees the first one visible to it (ENV §6).
#[derive(Clone, Debug, PartialEq)]
pub struct EnvironmentLayer {
    /// Type, colours and exponents (ENV §3).
    pub material: operandi_core::environment::EnvironmentMaterial,
    /// Multiplies the colour (the Background node's Strength).
    pub intensity: f32,
    /// The gradients' "up" in world space (unit). Always +Y for a scene's
    /// environment: it has no transform (ENVIRONMENT-PLACEMENT §2).
    pub up: DVec3,
    /// Seen by camera, indirect (diffuse), reflection (glossy) and
    /// refraction (transmission) rays, in `RayKind::ALL` order.
    pub visible: [bool; 4],
    /// The Environment Material's Opacity and Invert: it blends over black.
    pub material_opacity: f32,
    pub material_invert: bool,
    /// Texture layers over the material, bottom first (ENV §5).
    pub layers: Vec<EnvironmentTexture>,
    /// World directions into the sky's frame (texture layers carry their
    /// own `to_image`). Identity for a scene's environment: it has no
    /// transform (ENVIRONMENT-PLACEMENT §2).
    pub item_inverse: glam::DMat3,
    /// Physically-based Daylight with a Sun Light: Cycles' Sky Texture
    /// (ENV §4). `None` draws the material's 4 Color Gradient.
    pub sky: Option<PhysicalSky>,
}

/// Cycles' single-scattering ("Nishita") sky for Physically-based
/// Daylight (ENV §4, Q-ENV1: its colours are Cycles' own).
#[derive(Clone, Debug, PartialEq)]
pub struct PhysicalSky {
    /// World direction toward the sun: opposite the Sun Light's travel
    /// direction (the light's -Z) [chosen: the sun sits where its light
    /// comes from].
    pub toward_sun: DVec3,
    /// The sun's angular diameter, radians: Solar Disc Size × 0.545°
    /// [chosen, Cycles' default sun], 0 = no disc.
    pub sun_size: f32,
    /// Ground Albedo's mean.
    pub ground_albedo: f32,
    /// Aerosol (dust) density: Haze Amount / 2, so the default haze 2 is
    /// Cycles' default 1 [chosen, Q-ENV2].
    pub aerosol: f32,
}

/// What an environment texture layer shows.
#[derive(Clone, Debug, PartialEq)]
pub enum EnvironmentTextureSource {
    /// One colour everywhere.
    Constant([f32; 3]),
    /// An image file: latitude-longitude (Spherical, ENV §5), or a Light
    /// Probe's mirror ball (`EnvironmentTexture::light_probe`).
    Image(String),
}

/// One texture layer of an environment, as Cycles renders it.
#[derive(Clone, Debug, PartialEq)]
pub struct EnvironmentTexture {
    pub source: EnvironmentTextureSource,
    pub opacity: f32,
    /// Cycles' Mix Color mode (`environment_mix`).
    pub mix: u32,
    pub invert: bool,
    /// World direction to the image's own frame (+Y the pole, longitude 0
    /// toward +Z): the locator's rotation undone (the item has none,
    /// ENVIRONMENT-PLACEMENT §2).
    pub to_image: glam::DMat3,
    /// An image read as a Light Probe (mirror ball,
    /// `operandi_core::environment::environment_probe_uv`).
    pub light_probe: bool,
}

impl EnvironmentLayer {
    /// The same colour in every direction, seen by every ray (a Constant
    /// environment).
    pub fn flat(color: [f32; 3], strength: f32) -> Self {
        Self {
            material: operandi_core::environment::EnvironmentMaterial {
                kind: operandi_core::environment::EnvironmentType::Constant,
                zenith: color.map(f64::from),
                ..Default::default()
            },
            intensity: strength,
            up: DVec3::Y,
            visible: [true; 4],
            material_opacity: 1.0,
            material_invert: false,
            layers: Vec::new(),
            item_inverse: glam::DMat3::IDENTITY,
            sky: None,
        }
    }

    /// Environment item `item` of `scene` as Cycles renders it. `None` for
    /// any other item. A disabled Environment Material shows black.
    pub fn of(scene: &Scene, item: &operandi_core::scene::Item) -> Option<Self> {
        use operandi_core::environment::RayKind;
        let env = item.environment.as_ref()?;
        // ENVIRONMENT-PLACEMENT §2: an environment item has no transform,
        // so its gradients stay world-up and nothing undoes an item
        // rotation; a sky turns on its layers' locators only.
        let up = DVec3::Y;
        let mut material = (*env.material.settings).clone();
        if !env.material.layer.enable {
            material.kind = operandi_core::environment::EnvironmentType::Constant;
            material.zenith = [0.0; 3];
        }
        let rotation = |id: u64| scene.locator_to_image(id);
        let item_inverse = glam::DMat3::IDENTITY;
        let mut layers = Vec::new();
        // Bottom first; only enabled Environment Color layers render.
        // Procedural, Gradient and the control effects aren't rendered yet
        // (ENV-Q-OP7).
        for node in env.layers.iter().rev() {
            use operandi_core::shader_tree::{NodeKind, TextureEffect, TextureSource};
            let NodeKind::Texture(t) = &node.kind else {
                continue;
            };
            if !node.layer.enable || t.effect != TextureEffect::EnvironmentColor {
                continue;
            }
            let source = match &t.source {
                TextureSource::Constant { color, .. } => {
                    EnvironmentTextureSource::Constant(color.map(|c| c as f32))
                }
                TextureSource::ImageMap {
                    image: Some(image), ..
                } => match scene.image(*image) {
                    Some(img) if !img.path.is_empty() => {
                        EnvironmentTextureSource::Image(img.path.clone())
                    }
                    _ => continue,
                },
                _ => continue,
            };
            let locator = t.locator.map_or(glam::DMat3::IDENTITY, rotation);
            let light_probe = matches!(source, EnvironmentTextureSource::Image(_))
                && t.locator
                    .and_then(|l| scene.texture_locator(l))
                    .is_some_and(|l| {
                        l.projection == operandi_core::shader_tree::Projection::LightProbe
                    });
            layers.push(EnvironmentTexture {
                source,
                opacity: node.layer.opacity as f32,
                mix: operandi_core::environment::environment_mix(node.layer.blend).cycles_code(),
                invert: node.layer.invert,
                to_image: locator * item_inverse,
                light_probe,
            });
        }
        // ENV §4: Physically-based Daylight follows its Sun Light. Without
        // one (or with a missing one) it draws its gradient [chosen].
        let sky = (material.kind == operandi_core::environment::EnvironmentType::Physical)
            .then_some(material.daylight.sun_light)
            .flatten()
            .and_then(|sun| {
                let light = scene.items.iter().find(|i| i.id == sun)?;
                light.light.as_ref()?;
                let travel = scene
                    .world_matrix(light.id)
                    .ok()?
                    .transform_vector3(-DVec3::Z)
                    .try_normalize()?;
                let d = &material.daylight;
                Some(PhysicalSky {
                    toward_sun: -travel,
                    sun_size: (0.545f64.to_radians() * d.disc_size.max(0.0)) as f32,
                    ground_albedo: (d.ground_albedo.iter().sum::<f64>() / 3.0).clamp(0.0, 1.0)
                        as f32,
                    aerosol: (d.haze / 2.0).max(0.0) as f32,
                })
            });
        Some(Self {
            material,
            intensity: env.intensity as f32,
            up,
            // A hidden environment is seen by no ray (ENVIRONMENT-PLACEMENT
            // §3.2, `Scene::environment_for`).
            visible: RayKind::ALL.map(|k| item.visible && env.visible_to(k)),
            material_opacity: env.material.layer.opacity as f32,
            material_invert: env.material.layer.invert,
            layers,
            item_inverse,
            sky,
        })
    }

    /// The radiance (colour × Intensity) along world `direction`: the Rust
    /// reference for the Cycles graph (`environment_color` in
    /// cycles/operandi_render.cpp), both from ENV §4 through
    /// `EnvironmentMaterial::color_at_height`.
    /// Image layers can't be read here and leave the colour as it was.
    pub fn radiance(&self, direction: DVec3) -> [f32; 3] {
        let s = direction.normalize_or_zero().dot(self.up).clamp(-1.0, 1.0);
        let mut c = self.material.color_at_height(s).map(|c| {
            let c = if self.material_invert { 1.0 - c } else { c };
            c * self.material_opacity as f64
        });
        for layer in &self.layers {
            let EnvironmentTextureSource::Constant(color) = &layer.source else {
                continue;
            };
            let mix = mix_of_code(layer.mix);
            for i in 0..3 {
                let v = if layer.invert {
                    1.0 - color[i]
                } else {
                    color[i]
                } as f64;
                c[i] = mix.apply(c[i], v, layer.opacity as f64);
            }
        }
        c.map(|v| v as f32 * self.intensity)
    }
}

/// Whether Cycles importance-samples the world (HDRI stage 5): when any
/// environment has an image layer, its background light is built (the C
/// bridge's `sync_lights` makes the same test), so a sun in the picture
/// lights the scene without fireflies.
pub fn world_samples_image(world: &[EnvironmentLayer]) -> bool {
    world.iter().any(|l| {
        l.layers
            .iter()
            .any(|t| matches!(&t.source, EnvironmentTextureSource::Image(p) if !p.is_empty()))
    })
}

fn mix_of_code(code: u32) -> operandi_core::shader_eval::Mix {
    use operandi_core::shader_eval::Mix;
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

/// The scene's environments for `Settings::world`, newest first (ENV §6).
/// No environment: an empty world, black (ENV §6 [chosen]).
pub fn scene_world(scene: &Scene) -> Vec<EnvironmentLayer> {
    scene
        .environments()
        .filter_map(|item| EnvironmentLayer::of(scene, item))
        .collect()
}

/// What a ray of `kind` along `direction` sees in `world`: the first
/// (newest) environment visible to it, else black.
pub fn world_radiance(
    world: &[EnvironmentLayer],
    kind: operandi_core::environment::RayKind,
    direction: DVec3,
) -> [f32; 3] {
    let k = operandi_core::environment::RayKind::ALL
        .iter()
        .position(|&r| r == kind)
        .unwrap_or(0);
    world
        .iter()
        .find(|e| e.visible[k])
        .map_or([0.0; 3], |e| e.radiance(direction))
}

/// The colour fog with "use environment" takes: what the camera sees at
/// the horizon, with Intensity [chosen; was the flat sky colour before
/// environments]. Black with no environment the camera sees.
pub fn environment_fog_color(world: &[EnvironmentLayer]) -> [f32; 3] {
    world.iter().find(|e| e.visible[0]).map_or([0.0; 3], |e| {
        e.material
            .color_at_height(0.0)
            .map(|c| c as f32 * e.intensity)
    })
}

/// The old flat studio sky, now the default world.
pub const STUDIO_WORLD_COLOR: [f32; 3] = [0.55, 0.6, 0.7];
pub const STUDIO_WORLD_STRENGTH: f32 = 0.6;

/// A camera's render-only lens shape (tetopath's C3/C3b/C3d/C3e channels).
/// Cycles has no matching controls, so it ignores these; the `View` still
/// fixes the picture's framing.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct LensShape {
    pub aperture_aspect: f64,
    pub aperture_roundedness: f64,
    pub aperture_edge: f64,
    pub central_obstruction: f64,
    pub pixel_aspect: f64,
    pub perspective_correction: bool,
    pub optical_vignette_distance: f64,
    pub optical_vignette_scale: f64,
    pub seidel_aberrations: bool,
    pub spherical_aberration: f64,
    pub coma: f64,
    pub astigmatism: f64,
    pub field_curvature: f64,
    /// Realistic lens: tetopath traces the primary rays through the
    /// `lens_preset` glass instead of the thin lens (the synthetic
    /// distortion, Seidel set and optical vignette above must be off).
    pub realistic_lens: bool,
    pub lens_preset: operandi_core::camera_light::LensPreset,
}

impl Default for LensShape {
    fn default() -> Self {
        Self {
            aperture_aspect: 1.0,
            aperture_roundedness: 0.0,
            aperture_edge: 0.0,
            central_obstruction: 0.0,
            pixel_aspect: 1.0,
            perspective_correction: false,
            optical_vignette_distance: 0.0,
            optical_vignette_scale: 1.0,
            seidel_aberrations: false,
            spherical_aberration: 0.0,
            coma: 0.0,
            astigmatism: 0.0,
            field_curvature: 0.0,
            realistic_lens: false,
            lens_preset: operandi_core::camera_light::LensPreset::default(),
        }
    }
}

impl LensShape {
    /// The camera item's lens shape.
    pub fn of(camera: &operandi_core::camera_light::CameraSettings) -> Self {
        Self {
            aperture_aspect: camera.aperture_aspect,
            aperture_roundedness: camera.aperture_roundedness,
            aperture_edge: camera.aperture_edge,
            central_obstruction: camera.central_obstruction,
            pixel_aspect: camera.pixel_aspect,
            perspective_correction: camera.perspective_correction,
            optical_vignette_distance: camera.optical_vignette_distance,
            optical_vignette_scale: camera.optical_vignette_scale,
            seidel_aberrations: camera.seidel_aberrations,
            spherical_aberration: camera.spherical_aberration,
            coma: camera.coma,
            astigmatism: camera.astigmatism,
            field_curvature: camera.field_curvature,
            realistic_lens: camera.realistic_lens,
            lens_preset: camera.lens_preset,
        }
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct Settings {
    pub width: u32,
    pub height: u32,
    pub samples: u32,
    pub view: View,
    /// The scene camera's film back in metres and its Lens Distortion
    /// (CP-V16, -1..1). The `View` still fixes the picture; tetopath reads
    /// both for its lens, Cycles reads the camera item itself. Through the
    /// viewport camera this is the 36 mm film and no distortion.
    pub film_width_m: f64,
    pub lens_distortion: f64,
    /// The camera item's render-only lens shape (tetopath).
    pub lens: LensShape,
    /// Tetopath post: chromatic aberration amount (0..1, 0 off) and
    /// vignette strength (0..1, 0 off), from the Render item's post.
    pub chroma_amount: f64,
    pub vignette_strength: f64,
    /// Tetopath Bloom/Glare post (PF2/PF3), translated from the Render
    /// item's Bloom/Glare rows by the packet (power/threshold/spread);
    /// the host-side Bloom/Glare apply is gone. Tints have no tetopath
    /// channel and are not sent.
    pub bloom_enabled: bool,
    pub bloom_threshold: f64,
    pub bloom_intensity: f64,
    pub bloom_radius: f64,
    /// PFX-6 Bloom completion: optional spread pair override (0 keeps the
    /// Radius mapping), spectral glow, film-size scaling and linear tint.
    pub bloom_spread_start: f64,
    pub bloom_spread_end: f64,
    pub bloom_spectral_intensity: f64,
    pub bloom_spectral_shift: f64,
    pub bloom_scale_with_film_size: bool,
    pub bloom_tint: [f64; 3],
    pub glare_enabled: bool,
    pub glare_threshold: f64,
    pub glare_intensity: f64,
    pub glare_streaks: u32,
    pub glare_angle: f64,
    pub glare_length: f64,
    /// PFX-6 Glare completion: spread override, spectral glow, film-size
    /// scaling, angle fan blur and linear tint.
    pub glare_spread_start: f64,
    pub glare_spread_end: f64,
    pub glare_spectral_intensity: f64,
    pub glare_spectral_shift: f64,
    pub glare_scale_with_film_size: bool,
    pub glare_angle_blur: f64,
    pub glare_tint: [f64; 3],
    /// PFX-6: HotPixels and Clamp post layers.
    pub hot_pixels: bool,
    pub hot_pixel_threshold: f64,
    pub clamp: bool,
    pub clamp_max: f64,
    /// PFX-3: provisional Warp RGB post layer and its displacement
    /// modifiers (channel spread/phase, radial ripple).
    pub warp_rgb: bool,
    pub warp_amount: f64,
    pub warp_weights: [f64; 3],
    pub warp_direction: f64,
    pub warp_smoothing: f64,
    pub warp_wrap: String,
    pub warp_channel_spread: f64,
    pub warp_channel_phase: f64,
    pub warp_ripple: f64,
    pub warp_ripple_period: f64,
    pub warp_ripple_phase: f64,
    pub warp_ripple_falloff: f64,
    /// PFX-5: `.cube` LUT post layer.
    pub lut: bool,
    pub lut_amount: f64,
    pub lut_file: String,
    /// Tetopath Lens Flare post (PF4), from the Render item's Lens Flare
    /// rows: `flare_enabled` with `flare_strength` 0..1 (the PF4 energy
    /// bound), a post-exposure `flare_threshold` and the single
    /// `flare_extent` scalar (0.25..4).
    pub flare_enabled: bool,
    pub flare_strength: f64,
    pub flare_threshold: f64,
    pub flare_extent: f64,
    /// Tetopath depth-aware fog post (PC4/PC7), from the Render item's
    /// post: density 0 is off (tetopath's exact identity); `fog_color` is
    /// the linear in-scatter colour, `fog_start` a distance gate, and
    /// `fog_height`/`fog_height_falloff` the exponential height term.
    pub fog_density: f64,
    pub fog_start: f64,
    pub fog_color: [f64; 3],
    pub fog_height: f64,
    pub fog_height_falloff: f64,
    /// Tetopath grading post (PC1/PC2/PC8), from the Render item's post:
    /// blur sigma 0 is off; sharpen amount 0 is off; white balance is
    /// manual (white point) or auto (grey-world at `white_balance_strength`,
    /// 0 is the identity); curve defaults are the exact identity.
    pub blur_sigma: f64,
    pub blur_max_radius: u32,
    pub sharpen_amount: f64,
    pub sharpen_sigma: f64,
    pub sharpen_threshold: f64,
    pub white_balance_auto: bool,
    pub white_balance_color: [f64; 3],
    pub white_balance_strength: f64,
    pub curve_exposure: f64,
    pub curve_contrast: f64,
    pub curve_saturation: f64,
    pub curve_rgb: [f64; 3],
    /// PFX-4: Curve control-point lists (empty is the identity).
    pub curve_points: operandi_core::post_effects::CurvePoints,
    pub curve_red: operandi_core::post_effects::CurvePoints,
    pub curve_green: operandi_core::post_effects::CurvePoints,
    pub curve_blue: operandi_core::post_effects::CurvePoints,
    pub curve_hue: operandi_core::post_effects::CurvePoints,
    /// Direction sunlight travels, from the sun toward the scene.
    pub sun_direction: DVec3,
    pub sun_strength: f32,
    /// The render world: environment layers, added together. Empty is a
    /// black world. Dome lights add to it separately (`dome`).
    pub world: Vec<EnvironmentLayer>,
    pub base_color: [f32; 3],
    pub roughness: f32,
    /// May render on a graphics card (Metal on macOS). Which one, or the
    /// CPU, follows the user's choice (`render_device`); false keeps this
    /// render on the CPU whatever the choice.
    pub gpu: bool,
    /// Clean up the remaining noise with OpenImageDenoise.
    pub denoise: bool,
    /// Which denoiser the denoise step asks for. tetopath's Preview reads
    /// it: "auto" (its own display-stage filter) or "metalfx" (the MetalFX
    /// temporal denoiser, opt-in; macOS 26+ and M3 or newer). Cycles ignores
    /// it and always uses OpenImageDenoise when `denoise` is on.
    pub denoise_method: String,
    /// PFX-2 denoise knobs: blend strength 0..1, OIDN quality/device and
    /// the albedo/normal guide policy, as tetopath's channel names.
    pub denoise_strength: f64,
    pub denoise_quality: String,
    pub denoise_device: String,
    pub denoise_guides: String,
    /// The scene's lights. When set they replace the studio sun.
    pub lights: Option<Vec<SceneLight>>,
    /// Procedural SDF surfaces (`scene_sdfs`). tetopath raymarches them;
    /// Cycles ignores the list and the app reports it.
    pub sdfs: Vec<RenderSdf>,
    /// LP-DM-01: dome lights' even world radiance (`scene_dome`).
    pub dome: [f32; 3],
    /// LP-22: a pass per light group name (`scene_light_groups`).
    pub light_groups: Vec<String>,
    /// Render Output passes to make besides the combined picture
    /// (`output_passes`).
    pub passes: Vec<Pass>,
    /// Material values to write besides the passes (`output_values`).
    pub values: Vec<MaterialValue>,
    /// The Ambient Occlusion pass's ray length in metres.
    pub ao_distance: f32,
    /// Render only this part of the picture.
    pub region: Option<Region>,
    /// Which kinds of light the render traces (the Preview's light path
    /// options); all on for a final render.
    pub light_paths: LightPaths,
    /// Adaptive sampling noise threshold; 0 turns adaptive sampling off.
    pub adaptive_threshold: f32,
    /// Ray depths, clamp and caustics (the Render item).
    pub rays: Rays,
    /// Stop after this many seconds, keeping what is done; 0 is no limit
    /// (the Preview's Max Render Time; final renders never set it).
    pub time_limit: f32,
    /// CPU render threads; 0 uses every core. GPU devices ignore it.
    pub threads: u32,
    /// Transparent film: the world still lights the scene but leaves alpha
    /// 0, so alpha is coverage.
    pub transparent: bool,
    /// Displaced surfaces are diced into pieces about this many pixels
    /// across (provisional fixed rate, ST-Q20).
    pub dicing_rate: f32,
    /// The world lights diffuse surfaces (on for every render; off only
    /// for calibration renders that isolate reflection).
    pub world_lights_diffuse: bool,
    /// Group D: the light group the world counts toward (Light Path
    /// Expressions `C.*B`); `None` for none.
    pub world_lightgroup: Option<String>,
    /// Group D: only light items light the scene, glowing surfaces light
    /// nothing (the Illumination (Unshadowed) helper render, RO-Q19).
    pub lamps_only: bool,
    /// tetopath's internal film scale (1, 2 or 4), box-resolved to the
    /// picture size. Cycles renders at 1.
    pub film_scale: u32,
    /// How tetopath picks lights (design/43 §4 S1): Uniform keeps the
    /// power CDF; Ai folds observed per-light luminance into it. Below
    /// 16 lights the two produce the same picture.
    pub light_sampling: operandi_core::render_settings::LightSampling,
    /// Whether the AI vote CDF keeps rebuilding per batch. Inert under
    /// Uniform.
    pub light_ai_update: bool,
    /// EMA weight of one batch's light observations (0.01..=1).
    pub light_ai_update_strength: f64,
    /// Absolute linear luminance ceiling per path sample (0 off). Unlike
    /// `max_radiance` it clamps direct light too.
    pub clamp_firefly: f64,
}

/// Kinds of light a render traces. Off means: no light casts shadows, or
/// that kind of indirect bounce is cut to 0.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct LightPaths {
    pub shadows: bool,
    /// Diffuse bounces (global illumination).
    pub diffuse: bool,
    /// Glossy bounces (reflections).
    pub glossy: bool,
    /// Transmission bounces (refractions).
    pub transmission: bool,
}

impl Default for LightPaths {
    fn default() -> Self {
        Self {
            shadows: true,
            diffuse: true,
            glossy: true,
            transmission: true,
        }
    }
}

impl LightPaths {
    /// Bounce limits for Cycles (diffuse, glossy, transmission): `depths`
    /// for the kinds that are on, 0 for those turned off.
    pub fn bounce_limits(&self, depths: [u32; 3]) -> [i32; 3] {
        let on = [self.diffuse, self.glossy, self.transmission];
        std::array::from_fn(|i| if on[i] { depths[i] as i32 } else { 0 })
    }
}

/// The Render item's ray settings (render item spec v1, RI-S06..S11).
/// The defaults are Cycles' own, so a render that doesn't set them is as
/// before.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Rays {
    /// Diffuse, glossy (Reflection) and transmission (Refraction) depth.
    /// Transparent bounces follow Refraction Depth.
    pub depths: [u32; 3],
    /// The total bounce limit.
    pub max_bounces: u32,
    /// Maximum Radiance: Cycles' indirect sample clamp; 0 is off.
    pub max_radiance: f32,
    /// Reflective and refractive caustics.
    pub caustics: [bool; 2],
    /// Direct Caustics: caustics-only lights (`SceneLight::caustics_only`)
    /// cast caustics through see-through Glass onto the other meshes.
    pub direct_caustics: bool,
    /// tetopath's path termination power; 0 leaves its estimator's own
    /// Russian roulette on.
    pub path_termination_power: f32,
    /// Fewest samples tetopath's adaptive gate takes.
    pub adaptive_min_samples: u32,
    /// tetopath's ray-cone texture filtering (Metal only).
    pub ray_cone_filtering: bool,
}

impl Default for Rays {
    fn default() -> Self {
        Self::from_render(&operandi_core::render_settings::RenderSettings::default())
    }
}

impl Rays {
    /// A scene's Render item rows.
    pub fn from_render(r: &operandi_core::render_settings::RenderSettings) -> Self {
        Self {
            depths: [r.diffuse_depth, r.reflection_depth, r.refraction_depth],
            max_bounces: r.max_bounces(),
            max_radiance: r.max_radiance as f32,
            caustics: [r.caustics.reflective(), r.caustics.refractive()],
            direct_caustics: r.direct_caustics.enabled,
            path_termination_power: r.path_termination_power as f32,
            adaptive_min_samples: r.adaptive_min_samples,
            ray_cone_filtering: r.ray_cone_filtering,
        }
    }
}

/// A rectangle of the picture in pixels, from its top-left corner.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Region {
    pub x: u32,
    pub y: u32,
    pub width: u32,
    pub height: u32,
}

impl Region {
    /// True when the region is at least one pixel and lies inside a
    /// `width` × `height` picture.
    pub fn fits(&self, width: u32, height: u32) -> bool {
        self.width > 0
            && self.height > 0
            && self.x < width
            && self.y < height
            && self.width <= width - self.x
            && self.height <= height - self.y
    }

    /// The whole picture.
    pub fn whole(width: u32, height: u32) -> Self {
        Self {
            x: 0,
            y: 0,
            width,
            height,
        }
    }
}

/// What a running render has done so far.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Progress {
    pub samples_done: u32,
    pub samples_total: u32,
    /// True once the render has actually stopped for a pause (it pauses
    /// between sample batches, so this can lag the request a little).
    pub paused: bool,
    /// Goes up each time a newer preview arrives.
    pub preview_generation: u64,
    /// Group D: a render after the main one ("Unshadowed pass"), whose
    /// pictures don't replace the main render's in-progress picture.
    pub step: Option<&'static str>,
}

/// Steers a render from another thread and receives its progress and
/// in-progress picture. Share it (in an `Arc`) between the UI and the
/// thread that renders.
#[derive(Default)]
pub struct RenderControl {
    /// 0 run, 1 pause, 2 finish, 3 cancel (`OC_*` in operandi_render.h).
    command: std::sync::atomic::AtomicU32,
    live: std::sync::Mutex<Live>,
}

#[derive(Default)]
struct Live {
    progress: Progress,
    /// The rendered area so far (the region, or the whole picture), linear
    /// RGBA, top row first.
    preview: Vec<f32>,
    /// A kit renderer's own status line (`status:` lines).
    status: Option<String>,
    /// A kit renderer's notes for the user (`note:` lines and its own).
    notes: Vec<String>,
    /// The areas being rendered now (x, y, width, height in pixels from
    /// the frame's top-left), which the Render window outlines.
    tiles: Vec<[u32; 4]>,
}

const RUN: u32 = 0;
const PAUSE: u32 = 1;
const FINISH: u32 = 2;
const CANCEL: u32 = 3;

impl RenderControl {
    fn command(&self) -> u32 {
        self.command.load(std::sync::atomic::Ordering::Acquire)
    }
    fn set_command(&self, command: u32) {
        self.command
            .store(command, std::sync::atomic::Ordering::Release);
    }
    /// Hold the render between sample batches.
    pub fn pause(&self) {
        if self.command() == RUN {
            self.set_command(PAUSE);
        }
    }
    pub fn resume(&self) {
        if self.command() == PAUSE {
            self.set_command(RUN);
        }
    }
    /// Stop adding samples; the render denoises and delivers what it has.
    pub fn finish(&self) {
        if matches!(self.command(), RUN | PAUSE) {
            self.set_command(FINISH);
        }
    }
    /// Stop without a picture; the render then returns an error.
    pub fn cancel(&self) {
        self.set_command(CANCEL);
    }
    /// True after [`pause`](Self::pause) until resumed or stopped.
    pub fn pause_requested(&self) -> bool {
        self.command() == PAUSE
    }
    pub fn finish_requested(&self) -> bool {
        self.command() == FINISH
    }
    pub fn cancelled(&self) -> bool {
        self.command() == CANCEL
    }
    pub fn progress(&self) -> Progress {
        self.live.lock().map(|l| l.progress).unwrap_or_default()
    }
    /// The newest in-progress picture of the rendered area when it's newer
    /// than `seen` (a `preview_generation`), with its generation.
    pub fn preview_since(&self, seen: u64) -> Option<(u64, Vec<f32>)> {
        let live = self.live.lock().ok()?;
        (live.progress.preview_generation > seen && !live.preview.is_empty())
            .then(|| (live.progress.preview_generation, live.preview.clone()))
    }
    fn report_progress(&self, done: u32, total: u32, paused: bool) {
        if let Ok(mut live) = self.live.lock() {
            live.progress.samples_done = done.min(total);
            live.progress.samples_total = total;
            live.progress.paused = paused;
        }
    }
    /// A renderer's progress: `fraction` (0..1) of `total` samples. The
    /// tetopath loop reports it per pass; kits use it for their own counts.
    pub fn report_fraction(&self, fraction: f32, total: u32) {
        let done = (fraction.clamp(0.0, 1.0) * total as f32).round() as u32;
        self.report_progress(done, total, false);
    }
    /// Whether the renderer is holding between samples, so the window's
    /// status strip and clock know a pause is in effect.
    pub fn report_paused(&self, paused: bool) {
        if let Ok(mut live) = self.live.lock() {
            live.progress.paused = paused;
        }
    }
    /// A kit renderer's status line.
    pub fn set_status(&self, status: Option<String>) {
        if let Ok(mut live) = self.live.lock() {
            live.status = status;
        }
    }
    pub fn status(&self) -> Option<String> {
        self.live.lock().ok().and_then(|l| l.status.clone())
    }
    /// A note for the user, shown with the render's notes when it ends.
    pub fn add_note(&self, note: String) {
        if let Ok(mut live) = self.live.lock()
            && !live.notes.contains(&note)
        {
            live.notes.push(note);
        }
    }
    pub fn notes(&self) -> Vec<String> {
        self.live
            .lock()
            .map(|l| l.notes.clone())
            .unwrap_or_default()
    }
    /// A kit renderer's in-progress picture of the rendered area.
    pub fn show_preview(&self, rgba: &[f32]) {
        self.report_preview(rgba);
    }
    /// The areas being rendered now (a kit renderer's `tiles:` line);
    /// empty when none are, or when the renderer doesn't say.
    pub fn set_tiles(&self, tiles: Vec<[u32; 4]>) {
        if let Ok(mut live) = self.live.lock() {
            live.tiles = tiles;
        }
    }
    pub fn tiles(&self) -> Vec<[u32; 4]> {
        self.live
            .lock()
            .map(|l| l.tiles.clone())
            .unwrap_or_default()
    }
    /// Names the render step that follows the main render (shown with
    /// the progress); `None` back to the main render.
    pub fn set_step(&self, step: Option<&'static str>) {
        if let Ok(mut live) = self.live.lock() {
            live.progress.step = step;
        }
    }
    fn report_preview(&self, rgba: &[f32]) {
        if let Ok(mut live) = self.live.lock() {
            // A later step's own picture isn't the render's.
            if live.progress.step.is_some() {
                return;
            }
            live.preview.clear();
            live.preview.extend_from_slice(rgba);
            live.progress.preview_generation += 1;
        }
    }
}

/// Copies `area` (a `region`-sized RGBA block, top row first) into
/// `picture` (`width` pixels wide) at the region's place.
pub fn paste_region(picture: &mut [f32], width: u32, region: Region, area: &[f32]) {
    let row = region.width as usize * 4;
    if area.len() < row * region.height as usize {
        return;
    }
    for y in 0..region.height as usize {
        let start = ((region.y as usize + y) * width as usize + region.x as usize) * 4;
        if let Some(dst) = picture.get_mut(start..start + row) {
            dst.copy_from_slice(&area[y * row..(y + 1) * row]);
        }
    }
}

impl Settings {
    /// Plain studio look: grey clay, a sun over the camera's shoulder and a
    /// soft grey-blue sky.
    pub fn studio(width: u32, height: u32, view: View) -> Self {
        let sun = (view.forward - view.up * 0.8 + view.right * 0.5).normalize_or_zero();
        Self {
            width,
            height,
            samples: 16,
            view,
            film_width_m: 0.036,
            lens_distortion: 0.0,
            lens: LensShape::default(),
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
            warp_ripple_period: operandi_core::post_effects::WARP_DEFAULT_RIPPLE_PERIOD,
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
            sun_direction: if sun == DVec3::ZERO { -DVec3::Y } else { sun },
            sun_strength: 3.0,
            world: vec![EnvironmentLayer::flat(
                STUDIO_WORLD_COLOR,
                STUDIO_WORLD_STRENGTH,
            )],
            base_color: [0.8, 0.8, 0.8],
            roughness: 0.5,
            gpu: true,
            denoise: true,
            denoise_method: "auto".into(),
            denoise_strength: 0.5,
            denoise_quality: "fast".into(),
            denoise_device: "auto".into(),
            denoise_guides: "auto".into(),
            lights: None,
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

    /// Render the scene's environments instead of the studio sky (ENV §6;
    /// none is black).
    pub fn with_scene_world(mut self, scene: &Scene) -> Self {
        self.world = scene_world(scene);
        self
    }

    /// Light with the scene's lights when it has any light item;
    /// otherwise keep the studio sun (CL-1).
    pub fn with_scene_lights(mut self, scene: &Scene) -> Self {
        if scene.items.iter().any(|i| i.light.is_some()) {
            self.lights = Some(scene_lights(scene));
            self.dome = scene_dome(scene);
            self.light_groups = scene_light_groups(scene);
        }
        self
    }

    /// Light with the scene's lights only, even when it has none (render
    /// fix F3): the final render and the Preview never add a light the
    /// user didn't, so an environment-only scene is lit by the
    /// environment (and glowing surfaces) alone. Thumbnails and tests
    /// keep the studio sun through `with_scene_lights`.
    pub fn with_only_scene_lights(mut self, scene: &Scene) -> Self {
        self.lights = Some(scene_lights(scene));
        self.dome = scene_dome(scene);
        self.light_groups = scene_light_groups(scene);
        self
    }

    /// Whether this render asks for the MetalFX temporal denoiser.
    pub fn metalfx_denoise(&self) -> bool {
        self.denoise && self.denoise_method == "metalfx"
    }

    /// Cycles takes the field of view across the image's shorter side.
    pub fn cycles_fov(&self) -> f64 {
        let aspect = self.width as f64 / self.height.max(1) as f64;
        let half = if aspect >= 1.0 {
            self.view.half_height_tan
        } else {
            self.view.half_height_tan * aspect
        };
        2.0 * half.atan()
    }
}

/// A final render's settings for `scene` at `width` × `height` through
/// `view`, making `outputs`: the scene's lights and world only (render
/// fix F3) and its Render item rows. F9, Render Range and render
/// snapshots all start from this; callers then set threads, overrides and
/// the outputs' extras (`prepare_outputs`).
pub fn final_settings(
    scene: &Scene,
    width: u32,
    height: u32,
    view: View,
    outputs: &[operandi_core::render_outputs::RenderOutput],
) -> Settings {
    let mut settings = Settings::studio(width, height, view)
        .with_only_scene_lights(scene)
        .with_scene_world(scene);
    // The Preview carries the scene's SDF surfaces the same way
    // (`Request::settings`); without this a final render drops every
    // procedural field and shows only the environment.
    settings.sdfs = scene_sdfs(scene);
    settings.passes = output_passes(outputs);
    settings.values = output_values(outputs);
    settings.ao_distance = ao_distance(outputs);
    let r = &scene.render;
    settings.samples = r.samples;
    // RI-Q05 / PFX-1: the Final Color output's Denoising row, denoise
    // knobs and every post layer travel through the same mapping as the
    // Preview (apply_scene_post).
    settings.denoise = scene.render_denoise();
    settings.adaptive_threshold = r.adaptive_threshold as f32;
    settings.rays = Rays::from_render(r);
    apply_scene_post(scene, &mut settings);
    settings
}

/// The scene's render camera as a Cycles view for a picture of `aspect`
/// (width / height), or `None` when the scene has no camera. Film Fit picks
/// which side the film spans (`CameraSettings::half_tangents`); Cycles
/// itself then takes the field of view across the shorter side.
pub fn scene_camera_view(scene: &Scene, aspect: f64) -> Option<View> {
    camera_view(scene, scene.render_camera()?, aspect)
}

/// Like [`scene_camera_view`], through camera item `id` (the Preview's
/// Camera popup); `None` when `id` is not a camera.
pub fn camera_view(scene: &Scene, id: u64, aspect: f64) -> Option<View> {
    let item = scene.items.iter().find(|i| i.id == id)?;
    let camera = item.camera.as_ref()?;
    let frame = operandi_core::camera_light::item_frame(scene, id)?;
    let (_, half_h) = camera.half_tangents(aspect);
    Some(View {
        position: frame.position,
        right: frame.right,
        up: frame.up,
        forward: frame.forward,
        half_height_tan: half_h,
        orthographic: (camera.projection == Projection::Orthographic)
            .then(|| camera.orthographic_half_size(aspect).1),
        shift: camera.film_shift(aspect),
        clip: if camera.clipping {
            (camera.clip_near, camera.clip_far)
        } else {
            DEFAULT_CLIP
        },
        panorama: match camera.projection {
            Projection::Cylindrical => Some(Panorama {
                cylindrical: true,
                vr: false,
            }),
            Projection::CylindricalVr => Some(Panorama {
                cylindrical: true,
                vr: true,
            }),
            Projection::Spherical => Some(Panorama {
                cylindrical: false,
                vr: false,
            }),
            Projection::SphericalVr => Some(Panorama {
                cylindrical: false,
                vr: true,
            }),
            Projection::Perspective | Projection::Orthographic => None,
        },
        dof: camera.dof.enable.then(|| Dof {
            aperture_radius: camera.dof.aperture_radius(camera.focal_length),
            focus_distance: scene
                .camera_focus_distance(id)
                .unwrap_or(camera.focus_distance),
            blades: camera.dof.iris_blades,
            blades_rotation: camera.dof.iris_rotation,
        }),
    })
}

/// Light power conversions (CL-Q14, all provisional): a point or spot of
/// radiant intensity I (W/sr) emits I·4π W; an area light of radiance L
/// (W/sr/m²) emits L·area·π W; a sun's strength is its exitance in W/m².
pub fn light_power(light: &LightSettings, area: f64) -> f64 {
    match light.kind {
        LightKind::Directional => {
            light.intensity
                * operandi_core::camera_light_defaults::CYCLES_SUN_STRENGTH_PER_INTENSITY
        }
        LightKind::Point | LightKind::Spot => light.intensity * 4.0 * std::f64::consts::PI,
        LightKind::Area => light.intensity * area * std::f64::consts::PI,
        // Without a file a photometric light is a point light of its
        // Radiant Intensity.
        LightKind::Photometric => light.intensity * 4.0 * std::f64::consts::PI,
        // Cylinder and mesh lights render as glowing surfaces
        // (`light_meshes`); a portal makes no light.
        LightKind::Portal | LightKind::Cylinder | LightKind::Mesh | LightKind::Dome => 0.0,
    }
}

/// Cycles emission strength for a glowing surface of radiance `radiance`
/// (W/sr/m²): an Emission closure of strength L renders pixel L seen head
/// on, so the strength is L itself, no π (LXP-B02a; a radiant exitance E
/// would be E/π). Pixel-tested in `emission_units_tests`.
pub fn emission_strength(radiance: f64) -> f64 {
    radiance
}

/// The scene's lights for Cycles (CL-1, CL-2; provisional): strength =
/// colour × power × (1 − Dissolve) (`light_power`), Shadow Type None turns
/// shadows off. Directional → sun (angle = Spread Angle); Point → point
/// (radius); Spot → spot (size = the full cone, blend = Soft Edge over half
/// the cone); Area → rectangle or ellipse sized Width/Height × item scale.
/// Render Off, or Render Default on a hidden item, leaves a light out; so
/// does a light that affects neither diffuse nor specular. LightFalloff other
/// than inverse square and partial Affect Diffuse/Specular are not passed
/// on (`light_notes` says so); any Affect above 0 % counts as on (LPQ-07).
/// Portal → a portal area light sized like an area light; it ignores
/// strength, colour, Dissolve and the visibility rows (LP-PO).
///
/// Tier 2: Physical Sun sets a directional light's strength (`PhysicalSun::
/// strength`; below the horizon it's left out). Photometric → point (no
/// cone limit) or spot with its IES file: strength = Intensity ÷ the file's
/// own Radiant Intensity, so a just-loaded light matches the file. Cylinder
/// and mesh lights come from `light_meshes` instead.
pub fn scene_lights(scene: &Scene) -> Vec<SceneLight> {
    let links = link_sets(scene);
    scene
        .items
        .iter()
        .filter_map(|item| {
            let light = item.light.as_ref()?;
            if !light.renders(scene.shows(item))
                || matches!(
                    light.kind,
                    LightKind::Cylinder | LightKind::Mesh | LightKind::Dome
                )
            {
                return None;
            }
            let world = scene.world_matrix(item.id).ok()?;
            let frame = operandi_core::camera_light::Frame::from_matrix(world)?;
            // The item's scale stretches an area light.
            let size = [
                light.width * world.transform_vector3(DVec3::X).length(),
                light.height * world.transform_vector3(DVec3::Y).length(),
            ];
            let area = match light.shape {
                AreaShape::Rectangular => size[0] * size[1],
                AreaShape::Elliptical => std::f64::consts::FRAC_PI_4 * size[0] * size[1],
            };
            if light.kind == LightKind::Portal {
                return Some((
                    item.id,
                    SceneLight {
                        shape: LightShape::Portal {
                            size: size.map(|v| v as f32),
                            ellipse: light.shape == AreaShape::Elliptical,
                        },
                        position: frame.position,
                        right: frame.right,
                        up: frame.up,
                        direction: frame.forward,
                        strength: [1.0; 3],
                        cast_shadow: false,
                        visible_to_camera: false,
                        affects_diffuse: true,
                        affects_specular: true,
                        shadow_samples: 1,
                        shadow_softness: 0.0,
                        shadow_bias: 0.0,
                        two_sided: false,
                        bounce_card: false,
                        role: operandi_core::camera_light::LightRole::Other,
                        visible_to_reflection: false,
                        visible_to_refraction: false,
                        ies: None,
                        lightgroup: None,
                        layers: Vec::new(),
                        gobo_tan_half: 0.0,
                        light_membership: None,
                        shadow_membership: None,
                        caustics_only: false,
                    },
                    true,
                    0.0,
                ));
            }
            // LP-11: Dissolve dims the light, 100 % is off.
            let mut scale = light_power(light, area) * (1.0 - light.dissolve);
            if light.kind == LightKind::Directional && light.sun.enabled {
                scale = light.sun.strength(light.intensity) * (1.0 - light.dissolve);
            }
            let ies = (light.kind == LightKind::Photometric && !light.photometry_file.is_empty())
                .then(|| {
                    let text = std::fs::read_to_string(&light.photometry_file).ok()?;
                    let file = operandi_core::photometry::Photometry::parse(&text).ok()?;
                    Some((std::sync::Arc::<str>::from(text), file.radiant_intensity()))
                })
                .flatten();
            if let Some((_, file_intensity)) = &ies {
                scale = if *file_intensity > 0.0 {
                    light.intensity / file_intensity * (1.0 - light.dissolve)
                } else {
                    0.0
                };
            }
            // Emission exposure (2^EV), the same scale tetopath's light
            // `exposure` channel applies; Cycles receives the exposed
            // strength so the two engines agree.
            scale *= 2.0f64.powf(light.exposure);
            // LM-01 / LM-04.
            scale *= material_factor(light);
            let affects_diffuse = light.affect_diffuse > 0.0;
            let affects_specular = light.affect_specular > 0.0;
            // Direct Caustics: Affect Caustics' share goes to a copy that
            // only casts caustics, so it is independent of Affect Diffuse
            // and Specular (DC-01..03).
            let caustics = if scene.render.direct_caustics.enabled {
                light.stored.affect_caustics.clamp(0.0, 1.0)
            } else {
                0.0
            };
            let lights_surfaces = affects_diffuse || affects_specular;
            if scale <= 0.0 || !(lights_surfaces || caustics > 0.0) {
                return None;
            }
            let shape = light_shape(light, size);
            Some((
                item.id,
                SceneLight {
                    shape,
                    position: frame.position,
                    right: frame.right,
                    up: frame.up,
                    direction: frame.forward,
                    strength: light.color.map(|c| (c * scale) as f32),
                    cast_shadow: light.shadow != ShadowType::None,
                    visible_to_camera: light.visible_to_camera,
                    affects_diffuse,
                    affects_specular,
                    shadow_samples: light.shadow_samples,
                    shadow_softness: light.shadow_softness,
                    shadow_bias: light.shadow_bias,
                    two_sided: light.two_sided,
                    bounce_card: light.bounce_card,
                    role: light.role,
                    visible_to_reflection: light.stored.visible_to_reflection,
                    visible_to_refraction: light.stored.visible_to_refraction,
                    ies: ies.map(|(text, _)| text),
                    lightgroup: (!light.lpe_label.is_empty()).then(|| light.lpe_label.clone()),
                    layers: if matches!(shape, LightShape::Spot { .. }) {
                        light
                            .layers
                            .iter()
                            .filter(|l| l.enabled && !l.image.is_empty())
                            .map(|l| (l.image.clone(), mix_type(l.blend), l.opacity as f32))
                            .collect()
                    } else {
                        Vec::new()
                    },
                    gobo_tan_half: if matches!(shape, LightShape::Spot { .. }) {
                        (light.cone_angle / 2.0).min(1.5).tan() as f32
                    } else {
                        0.0
                    },
                    light_membership: links.membership.get(&item.id).copied(),
                    shadow_membership: links.shadow.get(&item.id).copied(),
                    caustics_only: false,
                },
                lights_surfaces,
                caustics,
            ))
        })
        .flat_map(|(id, light, lights_surfaces, caustics)| {
            // The caustics-only copy: it reaches surfaces only through
            // glass, has no shape for rays to hit and is never seen.
            let caustic = (caustics > 0.0).then(|| SceneLight {
                strength: light.strength.map(|c| c * caustics as f32),
                cast_shadow: true,
                visible_to_camera: false,
                affects_diffuse: true,
                affects_specular: true,
                visible_to_reflection: false,
                visible_to_refraction: false,
                caustics_only: true,
                ..light.clone()
            });
            if !lights_surfaces {
                return caustic.into_iter().collect::<Vec<_>>();
            }
            // Shader item v1: copies for surfaces that scale direct light
            // or ignore shadows.
            let copies: Vec<SceneLight> = links
                .variants
                .iter()
                .filter(|v| v.light == id)
                .map(|v| SceneLight {
                    strength: light.strength.map(|c| c * v.direct as f32),
                    light_membership: Some(v.membership),
                    shadow_membership: Some(if v.receive_shadows {
                        light
                            .shadow_membership
                            .or(light.light_membership)
                            .unwrap_or(u64::MAX)
                    } else {
                        0
                    }),
                    ..light.clone()
                })
                .collect();
            std::iter::once(light)
                .chain(copies)
                .chain(caustic)
                .collect::<Vec<_>>()
        })
        .collect()
}

/// The Cycles shape of a light, from its kind, size and cone knobs. Area
/// size is the stretched Width/Height in metres.
fn light_shape(light: &LightSettings, size: [f64; 2]) -> LightShape {
    match light.kind {
        LightKind::Directional => LightShape::Sun {
            angle: light.spread_angle as f32,
        },
        LightKind::Point => LightShape::Point {
            radius: light.radius as f32,
        },
        LightKind::Spot => LightShape::Spot {
            radius: light.radius as f32,
            size: light.cone_angle as f32,
            blend: light.spot_blend() as f32,
        },
        LightKind::Area => LightShape::Area {
            size: size.map(|v| v as f32),
            ellipse: light.shape == AreaShape::Elliptical,
        },
        // LP-PH-03/04: the glowing part's size softens it; a cone under
        // 180° limits it like a spot (Cycles spots stop at 180°), wider is
        // a point light.
        LightKind::Photometric => {
            let radius = (0.5 * light.width.max(light.height)) as f32;
            if light.cone_angle < std::f64::consts::PI - 1e-6 {
                LightShape::Spot {
                    radius,
                    size: light.cone_angle as f32,
                    blend: light.spot_blend() as f32,
                }
            } else {
                LightShape::Point { radius }
            }
        }
        LightKind::Portal | LightKind::Cylinder | LightKind::Mesh | LightKind::Dome => {
            unreachable!("handled above")
        }
    }
}

/// Mesh-light prototypes that render as a light, so their mesh doesn't
/// also render as itself (LP-MS-01).
pub fn mesh_light_prototypes(scene: &Scene) -> std::collections::BTreeSet<u64> {
    scene
        .items
        .iter()
        .filter_map(|i| {
            let l = i.light.as_ref()?;
            (l.kind == LightKind::Mesh && l.renders(scene.shows(i)))
                .then_some(l.prototype)
                .flatten()
        })
        .collect()
}

/// The emission-only surface a cylinder or mesh light renders with.
fn emitter_shader(light: &LightSettings) -> Option<RenderShader> {
    let strength = emission_strength(light.intensity)
        * material_factor(light)
        * (1.0 - light.dissolve)
        * 2.0f64.powf(light.exposure);
    let diffuse = light.affect_diffuse > 0.0;
    let glossy = light.affect_specular > 0.0;
    if strength <= 0.0 || !(diffuse || glossy) {
        return None;
    }
    let constant = |v: [f64; 3]| ShaderOp {
        op: ShaderOp::CONST,
        mode: 0,
        a: -1,
        b: -1,
        fac: -1,
        value: v.map(|c| c as f32),
        image: -1,
        xform: [0.0; 12],
    };
    let ops = vec![
        constant([0.0; 3]),
        constant(light.color),
        constant([strength; 3]),
        constant([1.0; 3]),
    ];
    let mut inputs = [-1; Input::COUNT];
    inputs[Input::BaseColor as usize] = 0;
    inputs[Input::SpecularIorLevel as usize] = 0;
    inputs[Input::EmissionColor as usize] = 1;
    inputs[Input::EmissionStrength as usize] = 2;
    inputs[Input::Roughness as usize] = 3;
    Some(RenderShader {
        ops,
        inputs,
        images: Vec::new(),
        image_filters: Vec::new(),
        image_raw: Vec::new(),
        image_vectors: Vec::new(),
        image_extensions: Vec::new(),
        ramps: Vec::new(),
        attributes: Vec::new(),
        uv_map: None,
        // A light's emitter has no bump, normal map or displacement.
        bump: -1,
        normal_map: -1,
        displacement: -1,
        coat_bump: 0.0,
        // Nor a see-through part.
        transparency_mode: 0,
        transparency_amount: -1,
        transparency_color: -1,
        refraction_ior: -1,
        refraction_roughness: -1,
        visible_to_camera: light.visible_to_camera,
        visible_to_diffuse: diffuse,
        visible_to_glossy: glossy,
        visible_to_transmission: true,
        // A light's own shape doesn't block other lights.
        cast_shadows: false,
        shadow_catcher: false,
        volume: None,
        lightgroup: (!light.lpe_label.is_empty()).then(|| light.lpe_label.clone()),
        look: SurfaceLook::default(),
        rounded_edge: 0.0,
        rounded_edge_roundness: 1.0,
        coat_darkening: 1.0,
        absorption: ([1.0; 3], 0.0),
        scatter: ([1.0; 3], 0.0, 0.0),
        thin_wall: false,
        glass_principled: false,
        output_groups: 0,
        node_graph: None,
        tetograph: None,
        values: [-1; MaterialValue::COUNT],
        osl: None,
    })
}

/// Segments round a cylinder light's tube.
const CYLINDER_SEGMENTS: usize = 32;

/// The cylinder light's open tube along local X (LPQ-02: ends dark) in
/// world space: positions and outward-facing triangles.
pub fn cylinder_tube(world: DMat4, radius: f64, length: f64) -> (Vec<[f32; 3]>, Vec<[u32; 3]>) {
    let h = length / 2.0;
    let mut positions = Vec::new();
    for k in 0..CYLINDER_SEGMENTS {
        let a = k as f64 / CYLINDER_SEGMENTS as f64 * std::f64::consts::TAU;
        for x in [-h, h] {
            let p = world.transform_point3(DVec3::new(x, radius * a.cos(), radius * a.sin()));
            positions.push(p.as_vec3().to_array());
        }
    }
    let n = CYLINDER_SEGMENTS as u32;
    let mut triangles = Vec::new();
    for k in 0..n {
        let (a0, a1) = (2 * k, 2 * k + 1);
        let (b0, b1) = (2 * ((k + 1) % n), 2 * ((k + 1) % n) + 1);
        triangles.push([a0, b0, b1]);
        triangles.push([a0, b1, a1]);
    }
    (positions, triangles)
}

/// Cylinder lights (LP-CY, tube along local X with dark ends, LPQ-02) and
/// mesh lights (LP-MS) as glowing surfaces: emission = colour × Radiance
/// × (1 − Dissolve) (`emission_strength`, LXP-B02a), seen by camera rays
/// only with Visible to Camera, by diffuse / glossy rays with Affect Diffuse / Specular, casting no
/// shadows. Falloff is ignored as for every light (LPROP-Q17).
pub fn light_meshes(scene: &Scene, render_level: bool) -> Result<Vec<RenderMesh>> {
    let mut out = Vec::new();
    let links = link_sets(scene);
    for item in &scene.items {
        let first = out.len();
        let Some(light) = item.light.as_ref() else {
            continue;
        };
        if !light.renders(scene.shows(item)) {
            continue;
        }
        let Some(shader) = emitter_shader(light) else {
            continue;
        };
        match light.kind {
            LightKind::Cylinder if light.radius > 0.0 => {
                let world = scene.world_matrix(item.id)?;
                let (positions, triangles) = cylinder_tube(world, light.radius, light.length);
                let smooth = vec![1; triangles.len()];
                out.push(RenderMesh {
                    positions,
                    triangles,
                    smooth,
                    uvs: Vec::new(),
                    shader: Some(shader),
                    light_set: 0,
                    light_membership: None,
                    attributes: Vec::new(),
                    normals: Vec::new(),
                    transform: None,
                    name: item.name.clone(),
                    asset_name: item.name.clone(),
                    material_name: item.name.clone(),
                    segment_color: operandi_core::render_outputs::segment_color(item.id, ""),
                    item_id: item.id,
                    principled: None,
                });
            }
            LightKind::Mesh => {
                let Some(proto) = light
                    .prototype
                    .and_then(|p| scene.items.iter().find(|i| i.id == p && i.is_mesh()))
                else {
                    continue;
                };
                // The prototype alone, visible, through the ordinary mesh
                // path; then placed by the light when it doesn't use the
                // prototype's transform.
                let mut only = scene.clone();
                for i in &mut only.items {
                    i.visible = i.id == proto.id;
                }
                let move_to = if light.use_prototype_transform {
                    None
                } else {
                    let proto_world = scene.world_matrix(proto.id)?;
                    if proto_world.determinant().abs() < 1e-12 {
                        continue;
                    }
                    Some(scene.world_matrix(item.id)? * proto_world.inverse())
                };
                for mut mesh in scene_meshes_of(&only, render_level, false)? {
                    if let Some(m) = move_to {
                        let placed = mesh.transform.map_or(DMat4::IDENTITY, rows_matrix);
                        mesh.transform = Some(transform_rows(m * placed));
                    }
                    mesh.shader = Some(shader.clone());
                    mesh.principled = None;
                    mesh.item_id = item.id;
                    mesh.uvs.clear();
                    out.push(mesh);
                }
            }
            _ => {}
        }
        // A glowing light surface lights only the sets its rule allows (at
        // full strength for shader light copies' sets too: no copies).
        let membership = links
            .shadow
            .get(&item.id)
            .or(links.membership.get(&item.id))
            .copied();
        for m in &mut out[first..] {
            m.light_membership = membership;
        }
    }
    Ok(out)
}

/// What a render can't carry over from the scene's lights (CL-Q14, CL-Q15),
/// one line per kind of problem, for the status bar.
pub fn light_notes(scene: &Scene) -> Vec<String> {
    let lights: Vec<&LightSettings> = scene
        .items
        .iter()
        .filter_map(|i| {
            i.light
                .as_ref()
                .filter(|l| l.kind.emits() && l.renders(scene.shows(i)))
        })
        .collect();
    let mut notes = Vec::new();
    if lights.iter().any(|l| {
        l.kind == LightKind::Photometric
            && !l.photometry_file.is_empty()
            && std::fs::read_to_string(&l.photometry_file)
                .ok()
                .and_then(|t| operandi_core::photometry::Photometry::parse(&t).ok())
                .is_none()
    }) {
        notes.push(
            "A photometric light's file can't be read; it renders as a plain point light"
                .to_string(),
        );
    }
    if lights.iter().any(|l| {
        l.kind != LightKind::Directional && l.falloff != LightFalloff::InverseDistanceSquared
    }) {
        notes.push("Cycles uses inverse-square falloff for every light".to_string());
    }
    let partial = |v: f64| v > 0.0 && (v - 1.0).abs() > 1e-9;
    if lights
        .iter()
        .any(|l| partial(l.affect_diffuse) || partial(l.affect_specular))
    {
        notes
            .push("Affect Diffuse/Specular between 0 % and 100 % render as on (100 %)".to_string());
    }
    notes
}

/// What a render can't show from the shader tree, one line per kind of
/// problem, for the status bar: a Texture U/V Gradient reads 0 on a mesh
/// without UVs (GR-Q04).
pub fn shading_notes(scene: &Scene) -> Vec<String> {
    use operandi_core::gradient::GradientInput as I;
    use operandi_core::shader_tree::TextureSource;
    let reads_uvs = scene.shader_tree.nodes.iter().any(|n| {
        n.layer.enable
            && matches!(&n.kind, NodeKind::Texture(t) if matches!(
                &t.source,
                TextureSource::Gradient(g) if matches!(g.input, I::TextureU | I::TextureV)
            ))
    });
    let bare_mesh = scene.items.iter().any(|i| {
        scene.shows(i)
            && i.light.is_none()
            && !i.mesh.faces.is_empty()
            && i.mesh.faces.iter().all(|f| f.uv.is_none())
            && i.mesh
                .uv_maps
                .values()
                .flatten()
                .flatten()
                .all(Option::is_none)
    });
    if reads_uvs && bare_mesh {
        vec!["A Texture U/V gradient reads 0 on a mesh without UVs".to_string()]
    } else {
        Vec::new()
    }
}

/// Visible, non-empty items of `scene`, triangulated, in each item's own
/// space with its world matrix as the transform, one mesh per item and
/// shader tree surface. Polylines and polygons
/// that can't be triangulated are skipped.
/// Everything a tagged surface needs that does not change per polygon.
struct SurfaceQuery<'a> {
    scene: &'a Scene,
    tree: &'a ShaderTree,
    /// The item whose surface is evaluated; its ancestors, locators and
    /// material masks apply.
    item: u64,
    ancestors: &'a [u64],
    locators: &'a [operandi_core::texture_locator::LocatorFrame],
    material_values: &'a [MaterialValue],
    any_material_value_output: bool,
    clay: &'a [Principled],
}

/// What one material tag renders as: the shader compiled from the tree
/// surface (with the tag's OSL program). `None` means the studio clay.
struct TaggedSurface {
    shader: Option<RenderShader>,
}

/// Evaluates `tag` (plus its part and selection sets) through the shader
/// tree. Meshes and SDF items share this, so one tag means one surface.
fn tagged_surface(
    query: &SurfaceQuery<'_>,
    tag: &str,
    part: Option<&str>,
    sets: &[&str],
    has_uvs: bool,
) -> TaggedSurface {
    // OSL lives on the material tag, not on the tree surface: the tag is
    // the stable name the tetopath packet links by.
    let osl = query.scene.material(tag).and_then(|m| m.osl.clone());
    let ctx = Context {
        item: query.item,
        ancestors: query.ancestors,
        material: tag,
        part,
        sets,
        locators: query.locators,
    };
    let mut surface = query
        .tree
        .evaluate(&ctx)
        .principled_with_values(query.material_values);
    if !has_uvs {
        surface = surface.without_uvs();
    }
    // RO-Q03 v2: which grouped outputs this context fills.
    let bits = query.tree.output_group_bits(&ctx);
    // MV-Q07: with material-value outputs no surface is swapped for the
    // clay, whose shader writes no values.
    let principled = (!query.clay.contains(&surface.normalized())
        || bits != 0
        || query.any_material_value_output
        || osl.is_some())
    .then_some(surface);
    let shader = principled.as_ref().map(|p| {
        let mut shader = RenderShader::compile_through_graph(p, query.scene);
        shader.output_groups = bits;
        shader.osl = osl;
        shader
    });
    TaggedSurface { shader }
}

/// The scene's procedural SDF surfaces (sdf.rs), placed in world space.
///
/// The shared `SdfItem::world_placement` gives the effective field scale
/// (`Field Scale ×` item uniform scale), world bounds, world-unit epsilon
/// and max distance, and the single placement refusal reason. A refused
/// placement keeps finite fallback values and carries `placement_problem`
/// so the packet reports it instead of drawing a different shape.
pub fn scene_sdfs(scene: &Scene) -> Vec<RenderSdf> {
    let mut out = Vec::new();
    let tree = scene.shading_tree();
    // LP-30..32: SDF items are receivers like meshes; the packet needs the
    // set to translate a linked light's include/exclude list to names. Only
    // build the sets when a field actually exists (this function runs for
    // every preview, even a scene with no SDFs).
    let mut links = None;
    let plain = ShaderLightRule::default();
    // The same surface setup a mesh uses, so a tag shades a fractal exactly
    // as it shades a polygon.
    let clay = Principled::clay_surfaces();
    let wanted_values = outputs::output_values(&tree.render_outputs());
    let material_values: Vec<MaterialValue> = wanted_values
        .iter()
        .copied()
        .filter(|v| !v.is_geometry())
        .collect();
    let any_material_value_output = !wanted_values.is_empty();
    for item in scene.items.iter().filter(|i| scene.shows(i)) {
        let Some(sdf) = &item.sdf else {
            continue;
        };
        let Ok(world) = scene.world_matrix(item.id) else {
            continue;
        };
        // One shared placement definition (sdf.rs) drives the Properties
        // note, the viewport box, picking and this renderer record.
        let placement = sdf.world_placement(world);
        let center = placement.center;
        let field_scale = placement.field_scale;
        // A fractal has no UVs and no polygon part or selection-set tags.
        let ancestors = scene.item_ancestors(item.id);
        let locators = scene.locator_frames(item.id);
        let query = SurfaceQuery {
            scene,
            tree: &tree,
            item: item.id,
            ancestors: &ancestors,
            locators: &locators,
            material_values: &material_values,
            any_material_value_output,
            clay: &clay,
        };
        let surface = tagged_surface(&query, &sdf.material, None, &[], false);
        out.push(RenderSdf {
            program: sdf.program.number(),
            light_set: links
                .get_or_insert_with(|| link_sets(scene))
                .set_for(item.id, &plain),
            power: sdf.power,
            iterations: sdf.iterations,
            center: center.to_array(),
            scale: field_scale,
            bounds_min: placement.bounds_min.to_array(),
            bounds_max: placement.bounds_max.to_array(),
            epsilon: placement.epsilon,
            max_steps: sdf.max_steps,
            max_distance: placement.max_distance,
            step_scale: sdf.step_scale,
            bailout: sdf.bailout,
            julia_c: {
                // The Menger sponge's fold period rides the plan's
                // `julia_c[0]`; the item keeps it in its own field so an
                // older scene's default julia_c stays untouched.
                let mut c = sdf.julia_c;
                if sdf.program == SdfProgram::MengerSponge {
                    c[0] = sdf.menger_fold;
                }
                c
            },
            fold_scale: sdf.fold_scale,
            min_radius: sdf.min_radius,
            fixed_radius: if sdf.program == SdfProgram::BicomplexJulia {
                // The bicomplex Julia's slice rides this unused slot in the
                // plan (see `bicomplex_julia_distance`).
                sdf.slice_w
            } else {
                sdf.fixed_radius
            },
            box_limit: sdf.box_limit,
            variant: sdf.variant.tetopath_number(),
            polyhedron: sdf.polyhedron.tetopath_number(),
            // Program 17's kind; the packet emits it as `surfaceKind` and
            // tetopath reads it from the same `meta2.x` lane as the variant.
            surface: sdf.periodic_surface.tetopath_number(),
            // Program 18's set; the packet emits it as `planarKind`.
            planar_kind: sdf.planar_relief.tetopath_number(),
            rotate: sdf.rotate,
            rotation_axis: sdf.rotation_axis,
            rotation_angle: sdf.rotation_angle,
            inversion_radius: sdf.inversion_radius,
            similarity_scale: sdf.similarity_scale,
            name: item.name.clone(),
            material: sdf.material.clone(),
            shader: surface.shader,
            warps: sdf.warps.clone(),
            placement_problem: placement.problem,
        });
    }
    out
}

pub fn scene_meshes(scene: &Scene) -> Result<Vec<RenderMesh>> {
    scene_meshes_at(scene, true)
}

/// [`scene_meshes`] with subdivision surfaces at their render level
/// (`render_level`) or their viewport level (the Preview below Final Render
/// Quality).
pub fn scene_meshes_at(scene: &Scene, render_level: bool) -> Result<Vec<RenderMesh>> {
    scene_meshes_of(scene, render_level, true)
}

/// `scene_meshes_at`; `with_lights` adds the glowing cylinder and mesh
/// lights and leaves out the mesh lights' prototypes.
fn scene_meshes_of(
    scene: &Scene,
    render_level: bool,
    with_lights: bool,
) -> Result<Vec<RenderMesh>> {
    let mut out = Vec::new();
    let tree = scene.shading_tree();
    // Material-value outputs (material_values.rs), read once: the material
    // values go into every surface; dPdu/dPdv need the mesh's UVs.
    let wanted_values = outputs::output_values(&tree.render_outputs());
    let material_values: Vec<MaterialValue> = wanted_values
        .iter()
        .copied()
        .filter(|v| !v.is_geometry())
        .collect();
    let uv_tangents = wanted_values.iter().any(|v| v.is_geometry());
    // A UV Coordinates output needs every mesh's UVs, not only those of
    // surfaces that read images.
    let uv_output = tree
        .render_outputs()
        .iter()
        .any(|o| o.effect == operandi_core::shader_tree::OutputEffect::UvCoordinates);
    let export = surface_export::SurfaceExport {
        scene,
        tree,
        // Surfaces that render as the studio clay (ST-Q11).
        clay: Principled::clay_surfaces(),
        wanted_values,
        material_values,
        uv_tangents,
        uv_output,
        render_level,
    };
    let prototypes = if with_lights {
        mesh_light_prototypes(scene)
    } else {
        Default::default()
    };
    let links = link_sets(scene);
    if with_lights {
        out.extend(light_meshes(scene, render_level)?);
        out.extend(light_volumes(scene)?);
    }
    let lights_done = out.len();
    // G8 RP-4: a Replicator's copies (Mesh Instances in the evaluated
    // scene) are built once per prototype mesh and placed by their own
    // matrix; equal geometry keys then make the Cycles session instance
    // one mesh. Keyed by (mesh content stamp, prototype): the range of
    // `out` the first copy made.
    let mut replicas: std::collections::HashMap<(u64, u64), std::ops::Range<usize>> =
        Default::default();
    for item in scene
        .items
        .iter()
        .filter(|i| scene.shows(i) && i.is_mesh() && !prototypes.contains(&i.id))
    {
        // MU-41: a muscle stays out of renders unless its step says
        // Show in Renders.
        if item.mesh.faces.is_empty() || operandi_core::muscle::hidden_in_render(item) {
            continue;
        }
        let world: DMat4 = scene.world_matrix(item.id)?;
        let replica = operandi_core::replicator::copy_replicator(item.id).is_some();
        // A copy shades as its prototype (its item masks and materials).
        let shade_id = if replica {
            item.instance_of.unwrap_or(item.id)
        } else {
            item.id
        };
        let replica_key = (item.mesh.stamp(), shade_id);
        if replica && let Some(range) = replicas.get(&replica_key).cloned() {
            for n in range {
                let mut r = out[n].clone();
                r.transform = Some(transform_rows(world));
                r.name = item.name.clone();
                r.asset_name = item.name.clone();
                r.segment_color =
                    operandi_core::render_outputs::segment_color(item.id, &r.material_name);
                r.item_id = item.id;
                out.push(r);
            }
            continue;
        }
        let first = out.len();
        let groups = export.item_surfaces(item, world, shade_id);
        // LP-30..32: the receiver light set of the item, or of its
        // surfaces whose shader links lights of its own (shader item v1).
        out.extend(
            groups
                .into_iter()
                .map(|(p, mut r)| {
                    let rule = p
                        .as_ref()
                        .map(|p| ShaderLightRule::of(&p.shader, scene))
                        .unwrap_or_default();
                    r.light_set = links.set_for(item.id, &rule);
                    r
                })
                .filter(|r| !r.triangles.is_empty()),
        );
        if replica {
            replicas.insert(replica_key, first..out.len());
        }
    }
    let _ = lights_done;
    Ok(out)
}

/// The polygons an item renders: its cage, with subdivision-surface
/// polygons replaced by their smooth surface at the mesh's render levels
/// (SDV-03), plus each polygon's corner normals.
struct RenderSurface<'a> {
    mesh: std::borrow::Cow<'a, operandi_core::Mesh>,
    normals: Vec<Vec<DVec3>>,
    /// Per polygon: a piece of a smooth surface. Those are smooth whatever
    /// the scene's Smoothing says, as in the viewport.
    subdivided: Vec<bool>,
    /// Per polygon: the cage polygon it comes from (`None`: the cage).
    sources: Option<Vec<usize>>,
    /// The subdivision settings the surface was made with (`None`: the
    /// cage).
    settings: Option<operandi_core::subdivision::SubdivisionSettings>,
}
impl RenderSurface<'_> {
    fn source(&self, polygon: usize) -> Option<usize> {
        match &self.sources {
            Some(s) => s.get(polygon).copied(),
            None => Some(polygon),
        }
    }
}

/// The cage when the item has no smooth polygons or its surface can't be
/// evaluated (the viewport then draws the cage too).
fn render_surface<'a>(
    item: &'a operandi_core::Item,
    smoothing: &operandi_core::shading::SmoothingSettings,
    render_level: bool,
) -> RenderSurface<'a> {
    use operandi_core::subdivision;
    let cage: &operandi_core::Mesh = &item.mesh;
    let evaluated = subdivision::has_smooth(cage)
        .then(|| {
            let mut settings = item.subdivision.clone().unwrap_or_default();
            if render_level {
                settings.subdivision_level = settings.subdivision_render_level;
                settings.catmull_clark_level = settings.catmull_clark_render_level;
            }
            // With the cage's UV maps: image maps and normal maps read
            // them on the subdivided surface too (a Sub-D mesh imported
            // from USD rendered every map at UV 0 and lost its normal map).
            subdivision::display_surface_edges(cage, &settings)
                .ok()
                .map(|(mesh, sources, _)| (mesh, sources, settings))
        })
        .flatten();
    let Some((mesh, sources, settings)) = evaluated else {
        return RenderSurface {
            normals: operandi_core::shading::mesh_corner_normals(cage, smoothing),
            subdivided: vec![false; cage.faces.len()],
            mesh: std::borrow::Cow::Borrowed(cage),
            sources: None,
            settings: None,
        };
    };
    let subdivided: Vec<bool> = sources
        .iter()
        .map(|&s| subdivision::is_smooth_polygon(cage, s))
        .collect();
    let mut normals = operandi_core::shading::mesh_corner_normals(&mesh, smoothing);
    // A smooth piece's corner takes the average normal of every piece
    // around its point, like the viewport, so the surface shades without
    // creases at any Smoothing angle.
    let face_normals: Vec<DVec3> = (0..mesh.faces.len())
        .map(|f| mesh.normal(f).normalize_or_zero())
        .collect();
    let around = mesh.point_faces();
    for (f, face) in mesh.faces.iter().enumerate() {
        if !subdivided[f] {
            continue;
        }
        for (corner, &v) in face.vertices.iter().enumerate() {
            let n = around
                .of(v)
                .iter()
                .map(|&g| face_normals[g as usize])
                .sum::<DVec3>()
                .normalize_or_zero();
            normals[f][corner] = if n == DVec3::ZERO { face_normals[f] } else { n };
        }
    }
    RenderSurface {
        mesh: std::borrow::Cow::Owned(mesh),
        normals,
        subdivided,
        sources: Some(sources),
        settings: Some(settings),
    }
}

/// A finished render: linear RGBA floats, top row first.
#[derive(Debug)]
pub struct Image {
    pub width: u32,
    pub height: u32,
    pub rgba: Vec<f32>,
    /// The device that rendered it, e.g. "Apple M1 Max (Metal)" or "CPU".
    pub device: String,
    pub used_gpu: bool,
    pub denoised: bool,
    /// Samples per pixel actually rendered (fewer than asked when the
    /// render was finished early).
    pub samples: u32,
    /// LP-22: one picture per light group (Settings::light_groups), laid
    /// out like `rgba`.
    pub light_groups: Vec<(String, Vec<f32>)>,
    /// One picture per `Settings::passes` entry, laid out like `rgba`.
    pub passes: Vec<(Pass, Vec<f32>)>,
    /// One picture per `Settings::values` entry, laid out like `rgba`.
    pub values: Vec<(MaterialValue, Vec<f32>)>,
    /// Cycles' Cryptomatte manifest (JSON: name to hex hash) per type the
    /// passes asked for.
    pub cryptomatte_manifests: Vec<(CryptomatteType, String)>,
}

/// A Cycles pass a Render Output reads (`OC_PASS_*`).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Pass {
    Depth = 0,
    Normal = 1,
    DiffuseDirect = 2,
    DiffuseIndirect = 3,
    DiffuseColor = 4,
    GlossyDirect = 5,
    GlossyIndirect = 6,
    GlossyColor = 7,
    TransmissionDirect = 8,
    TransmissionIndirect = 9,
    TransmissionColor = 10,
    Emission = 11,
    Ao = 12,
    /// Written by every surface: incidence 0 facing to 1 edge-on.
    Incidence = 13,
    /// Written by every surface: object-space position.
    ObjectCoordinates = 14,
    /// Written by every surface: 1 where the k-th grouped output's
    /// Material Group applies (RO-Q03 v2), so its coverage.
    Group0 = 15,
    Group1 = 16,
    Group2 = 17,
    Group3 = 18,
    Group4 = 19,
    Group5 = 20,
    Group6 = 21,
    Group7 = 22,
    /// Written by every surface: the mesh UVs (u, v, 0).
    Uv = 23,
    /// Written by every surface: its Segment ID colour.
    Segment = 24,
    /// Cycles' cryptomatte passes, two ranked (id, coverage) pairs each:
    /// levels 0-1 in the first, 2-3 in the second, ...
    CryptoObject0 = 25,
    CryptoObject1 = 26,
    CryptoObject2 = 27,
    CryptoObject3 = 28,
    CryptoObject4 = 29,
    CryptoObject5 = 30,
    CryptoObject6 = 31,
    CryptoObject7 = 32,
    CryptoMaterial0 = 33,
    CryptoMaterial1 = 34,
    CryptoMaterial2 = 35,
    CryptoMaterial3 = 36,
    CryptoMaterial4 = 37,
    CryptoMaterial5 = 38,
    CryptoMaterial6 = 39,
    CryptoMaterial7 = 40,
    CryptoAsset0 = 41,
    CryptoAsset1 = 42,
    CryptoAsset2 = 43,
    CryptoAsset3 = 44,
    CryptoAsset4 = 45,
    CryptoAsset5 = 46,
    CryptoAsset6 = 47,
    CryptoAsset7 = 48,
    /// Group D: each pixel's samples over the samples rendered (0..1);
    /// filled only with adaptive sampling on (Shaded AA Samples).
    SampleCount = 49,
    /// Light scattered in volumes, first hit and later (Light Path
    /// Expressions).
    VolumeDirect = 50,
    VolumeIndirect = 51,
    /// The background seen directly (Light Path Expressions `CB`).
    Background = 52,
    /// Never sent to Cycles: the lamps-only, shadowless helper render's
    /// Diffuse Direct (Illumination (Unshadowed), RO-Q19), added to the
    /// main render's passes by `outputs::attach_unshadowed`.
    UnshadowedDirect = 1000,
}
impl Pass {
    /// The k-th cryptomatte pass (levels 2k, 2k+1) of `kind` (k < 8).
    pub fn crypto(kind: CryptomatteType, k: usize) -> Option<Pass> {
        use Pass::*;
        let all: [Pass; 8] = match kind {
            CryptomatteType::Object => [
                CryptoObject0,
                CryptoObject1,
                CryptoObject2,
                CryptoObject3,
                CryptoObject4,
                CryptoObject5,
                CryptoObject6,
                CryptoObject7,
            ],
            CryptomatteType::Material => [
                CryptoMaterial0,
                CryptoMaterial1,
                CryptoMaterial2,
                CryptoMaterial3,
                CryptoMaterial4,
                CryptoMaterial5,
                CryptoMaterial6,
                CryptoMaterial7,
            ],
            CryptomatteType::Asset => [
                CryptoAsset0,
                CryptoAsset1,
                CryptoAsset2,
                CryptoAsset3,
                CryptoAsset4,
                CryptoAsset5,
                CryptoAsset6,
                CryptoAsset7,
            ],
        };
        all.get(k).copied()
    }
    /// Which cryptomatte type a pass belongs to.
    pub fn crypto_kind(self) -> Option<CryptomatteType> {
        match self as u32 {
            25..=32 => Some(CryptomatteType::Object),
            33..=40 => Some(CryptomatteType::Material),
            41..=48 => Some(CryptomatteType::Asset),
            _ => None,
        }
    }
    /// The coverage pass of the k-th grouped output (k < 8).
    pub fn group(k: usize) -> Option<Pass> {
        use Pass::*;
        [
            Group0, Group1, Group2, Group3, Group4, Group5, Group6, Group7,
        ]
        .get(k)
        .copied()
    }
}

impl Image {
    /// 8-bit sRGB RGBA for saving as PNG or showing on screen.
    pub fn to_srgb8(&self) -> Vec<u8> {
        srgb8(&self.rgba)
    }
}

/// Linear RGBA floats to 8-bit sRGB RGBA.
pub fn srgb8(rgba: &[f32]) -> Vec<u8> {
    rgba.as_chunks::<4>()
        .0
        .iter()
        .flat_map(|p| {
            let c = |v: f32| {
                let v = v.clamp(0.0, 1.0);
                let s = if v <= 0.003_130_8 {
                    v * 12.92
                } else {
                    1.055 * v.powf(1.0 / 2.4) - 0.055
                };
                (s * 255.0 + 0.5) as u8
            };
            [
                c(p[0]),
                c(p[1]),
                c(p[2]),
                (p[3].clamp(0.0, 1.0) * 255.0 + 0.5) as u8,
            ]
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;
    use operandi_core::mesh::Mesh;

    fn view() -> View {
        View::perspective(
            DVec3::new(0., 0., 5.),
            DVec3::X,
            DVec3::Y,
            -DVec3::Z,
            1.0 / 1.8,
        )
    }

    #[test]
    fn camera_dof_and_panoramas_reach_the_view() {
        let mut scene = camera_light_scene();
        let id = scene.render_camera().unwrap();
        fn cam(s: &mut Scene, id: u64) -> &mut operandi_core::camera_light::CameraSettings {
            s.items
                .iter_mut()
                .find(|i| i.id == id)
                .unwrap()
                .camera
                .as_mut()
                .unwrap()
        }
        let view = scene_camera_view(&scene, 16.0 / 9.0).unwrap();
        assert!(view.dof.is_none() && view.panorama.is_none());
        cam(&mut scene, id).dof.enable = true;
        cam(&mut scene, id).dof.iris_blades = 6;
        let dof = scene_camera_view(&scene, 16.0 / 9.0).unwrap().dof.unwrap();
        // 50 mm at f/4: 6.25 mm radius; the new scene focuses at 4 m.
        assert!((dof.aperture_radius - 0.00625).abs() < 1e-12);
        assert_eq!(dof.focus_distance, 4.0);
        assert_eq!(dof.blades, 6);
        cam(&mut scene, id).projection = Projection::SphericalVr;
        let p = scene_camera_view(&scene, 2.0).unwrap().panorama.unwrap();
        assert!(!p.cylindrical && p.vr);
        use std::f64::consts::{FRAC_PI_2, PI};
        assert_eq!(p.range(2000, 1000), [-PI, PI, -FRAC_PI_2, FRAC_PI_2]);
        // Not VR: the camera's back at the centre.
        let back = Panorama { vr: false, ..p };
        assert_eq!(back.range(2000, 1000)[..2], [-2.0 * PI, 0.0]);
        // Cylindrical: square pixels, 2π around over the width.
        let cyl = Panorama {
            cylindrical: true,
            vr: true,
        };
        let r = cyl.range(2000, 1000);
        assert!((r[3] - r[2] - 2.0 * PI * 0.5).abs() < 1e-12);
    }

    fn camera_light_scene() -> Scene {
        let mut scene = Scene::default();
        scene.new_mesh().unwrap();
        scene.active_mut().unwrap().mesh =
            Mesh::box_mesh(DVec3::ZERO, DVec3::ONE, 1).unwrap().into();
        scene.add_default_camera_and_light().unwrap();
        scene
    }

    #[test]
    fn scene_camera_maps_film_and_fit() {
        use operandi_core::camera_light::{FilmFit, Projection};
        let mut scene = camera_light_scene();
        // No camera: no scene view (the viewport camera is used).
        assert!(scene_camera_view(&Scene::default(), 1.5).is_none());
        let view = scene_camera_view(&scene, 1.5).unwrap();
        // 36 mm film, 50 mm lens, Horizontal fit: half width tan 0.36.
        assert!((view.half_height_tan * 1.5 - 0.36).abs() < 1e-9);
        let settings = Settings::studio(720, 480, view);
        // Cycles' fov spans the shorter side (height): 2·atan(0.24).
        assert!((settings.cycles_fov() - 2.0 * 0.24f64.atan()).abs() < 1e-9);
        // The new-scene camera (spec v1) sits at (0, 0.75, 4).
        assert!((view.position - DVec3::new(0.0, 0.75, 4.0)).length() < 1e-12);
        assert!(view.orthographic.is_none());
        // Film Fit Fill at the 1920 × 1080 render frame: the 3:2 gate covers
        // the wider frame, so widths match (half width 0.36) and the gate
        // overhangs top and bottom.
        let [w, h] = operandi_core::camera_light_defaults::RENDER_FRAME;
        assert_eq!([w, h], [1920, 1080]);
        let aspect = f64::from(w) / f64::from(h);
        let view = scene_camera_view(&scene, aspect).unwrap();
        assert!((view.half_height_tan * aspect - 0.36).abs() < 1e-9);
        assert!(view.half_height_tan < 0.24);
        // A frame taller than the gate matches heights instead.
        let tall = scene_camera_view(&scene, 1.0).unwrap();
        assert!((tall.half_height_tan - 0.24).abs() < 1e-9);
        let camera_id = scene.render_camera().unwrap();
        let camera = scene
            .items
            .iter_mut()
            .find(|i| i.id == camera_id)
            .unwrap()
            .camera
            .as_mut()
            .unwrap();
        camera.film_fit = FilmFit::Vertical;
        camera.projection = Projection::Orthographic;
        camera.clipping = true;
        let view = scene_camera_view(&scene, 2.0).unwrap();
        assert!((view.half_height_tan - 0.24).abs() < 1e-9);
        // Orthographic: the frame at the 4 m Target Distance.
        assert!((view.orthographic.unwrap() - 0.96).abs() < 1e-9);
        assert_eq!(view.clip, (4.0, 1.0e5));
    }

    #[test]
    fn directional_lights_become_suns() {
        use operandi_core::camera_light::{LightRender, ShadowType};
        let mut scene = camera_light_scene();
        let id = scene.items.iter().find(|i| i.light.is_some()).unwrap().id;
        let suns = scene_lights(&scene);
        assert_eq!(suns.len(), 1);
        let sun = suns[0].clone();
        assert_eq!(sun.strength, [3.0, 3.0, 3.0]);
        assert_eq!(sun.shape, LightShape::Sun { angle: 0.0 });
        // Visible to Camera is off by default (spec v1).
        assert!(sun.cast_shadow && !sun.visible_to_camera);
        // Travels along the light's -Z: downward for the default light.
        assert!(sun.direction.y < 0.0);
        let item = || scene.items.iter().position(|i| i.id == id).unwrap();
        let at = item();
        {
            let light = scene.items[at].light.as_mut().unwrap();
            light.color = [1.0, 0.5, 0.0];
            light.dissolve = 0.5;
            light.spread_angle = 0.1;
            light.shadow = ShadowType::None;
        }
        let sun = scene_lights(&scene)[0].clone();
        assert_eq!(sun.strength, [1.5, 0.75, 0.0]);
        assert_eq!(sun.shape, LightShape::Sun { angle: 0.1 });
        assert!(!sun.cast_shadow);
        // Render Default follows visibility; Off never renders; On always.
        scene.items[at].visible = false;
        assert!(scene_lights(&scene).is_empty());
        scene.items[at].light.as_mut().unwrap().render = LightRender::On;
        assert_eq!(scene_lights(&scene).len(), 1);
        scene.items[at].visible = true;
        scene.items[at].light.as_mut().unwrap().render = LightRender::Off;
        assert!(scene_lights(&scene).is_empty());
        // A scene with light items uses them (even none rendering); one
        // without keeps the studio sun.
        let s = Settings::studio(32, 24, view()).with_scene_lights(&scene);
        assert_eq!(s.lights, Some(vec![]));
        let s = Settings::studio(32, 24, view()).with_scene_lights(&Scene::default());
        assert!(s.lights.is_none());
        // Render fix F3: final renders and the Preview add no light.
        let s = Settings::studio(32, 24, view()).with_only_scene_lights(&Scene::default());
        assert_eq!(s.lights, Some(vec![]));
    }

    /// A scene with one light of `kind` at `transform`.
    fn one_light(kind: LightKind, transform: operandi_core::scene::Transform) -> (Scene, u64) {
        let mut scene = Scene::default();
        let id = scene
            .add_light(LightSettings::new(kind), transform)
            .unwrap();
        (scene, id)
    }
    fn light_mut(scene: &mut Scene, id: u64) -> &mut LightSettings {
        scene
            .items
            .iter_mut()
            .find(|i| i.id == id)
            .unwrap()
            .light
            .as_mut()
            .unwrap()
    }
    fn close(a: f32, b: f64) -> bool {
        (f64::from(a) - b).abs() < 1e-4 * b.abs().max(1.0)
    }

    const IES_FIXTURE: &str = concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../fixtures/photometry/operandi-downlight.ies"
    );

    /// LP-CY: an open tube along local X, outward-facing, glowing L.
    #[test]
    fn cylinder_lights_become_glowing_tubes() {
        let (mut scene, id) = one_light(LightKind::Cylinder, Default::default());
        assert!(scene_lights(&scene).is_empty(), "not a Cycles lamp");
        let meshes = light_meshes(&scene, true).unwrap();
        assert_eq!(meshes.len(), 1);
        let m = &meshes[0];
        // Every point sits on the 0.2 m tube, within ±0.5 m along X.
        for p in &m.positions {
            assert!((f64::from(p[1]).hypot(f64::from(p[2])) - 0.2).abs() < 1e-6);
            assert!((f64::from(p[0].abs()) - 0.5).abs() < 1e-6);
        }
        // Outward: each triangle's normal points away from the axis.
        for t in &m.triangles {
            let v = |i: u32| DVec3::from(m.positions[i as usize].map(f64::from));
            let n = (v(t[1]) - v(t[0])).cross(v(t[2]) - v(t[0]));
            let c = (v(t[0]) + v(t[1]) + v(t[2])) / 3.0;
            assert!(n.dot(DVec3::new(0.0, c.y, c.z)) > 0.0);
        }
        let shader = m.shader.as_ref().unwrap();
        let strength = shader.ops[shader.inputs[Input::EmissionStrength as usize] as usize].value;
        assert!(close(strength[0], 3.0));
        assert!(!shader.visible_to_camera && !shader.cast_shadows);
        // Dissolve, Affect and Render rules as for any light.
        light_mut(&mut scene, id).visible_to_camera = true;
        assert!(
            light_meshes(&scene, true).unwrap()[0]
                .shader
                .as_ref()
                .unwrap()
                .visible_to_camera
        );
        light_mut(&mut scene, id).dissolve = 1.0;
        assert!(light_meshes(&scene, true).unwrap().is_empty());
        // The whole scene's meshes include it.
        light_mut(&mut scene, id).dissolve = 0.0;
        assert_eq!(scene_meshes(&scene).unwrap().len(), 1);
    }

    /// LP-MS: the prototype glows instead of rendering as itself; off Use
    /// Prototype Transform, it's placed by the light.
    #[test]
    fn mesh_lights_glow_with_their_prototype() {
        let mut scene = Scene::default();
        scene.new_mesh().unwrap();
        scene.active_mut().unwrap().mesh =
            Mesh::box_mesh(DVec3::ZERO, DVec3::ONE, 1).unwrap().into();
        let proto = scene.items[0].id;
        let id = scene
            .add_light(
                LightSettings::new(LightKind::Mesh),
                operandi_core::scene::Transform {
                    translation: DVec3::new(10.0, 0.0, 0.0),
                    ..Default::default()
                },
            )
            .unwrap();
        // No prototype: the box renders as itself, nothing glows.
        let plain = scene_meshes(&scene).unwrap();
        assert!(plain.iter().all(|m| m.shader.is_none()));
        light_mut(&mut scene, id).prototype = Some(proto);
        let meshes = scene_meshes(&scene).unwrap();
        assert!(!meshes.is_empty());
        assert!(
            meshes.iter().all(|m| m.shader.is_some()),
            "prototype hidden"
        );
        let centre = |ms: &[RenderMesh]| {
            let ps: Vec<_> = ms.iter().flat_map(|m| m.world_positions()).collect();
            ps.iter()
                .map(|p| DVec3::from(p.map(f64::from)))
                .sum::<DVec3>()
                / ps.len() as f64
        };
        assert!(centre(&meshes).length() < 1e-6, "where the mesh is");
        light_mut(&mut scene, id).use_prototype_transform = false;
        let moved = scene_meshes(&scene).unwrap();
        assert!((centre(&moved) - DVec3::new(10.0, 0.0, 0.0)).length() < 1e-6);
        // Hidden mesh light: the box is back.
        light_mut(&mut scene, id).render = operandi_core::camera_light::LightRender::Off;
        assert!(
            scene_meshes(&scene)
                .unwrap()
                .iter()
                .all(|m| m.shader.is_none())
        );
    }

    /// LP-PH: a photometric light carries its IES text; strength is
    /// Intensity over the file's own; no file = a point light.
    #[test]
    fn photometric_lights_carry_their_file() {
        let (mut scene, id) = one_light(LightKind::Photometric, Default::default());
        let plain = scene_lights(&scene)[0].clone();
        assert!(plain.ies.is_none());
        assert_eq!(plain.shape, LightShape::Point { radius: 0.0 });
        assert!(close(plain.strength[0], 3.0 * 4.0 * std::f64::consts::PI));
        let file =
            operandi_core::photometry::Photometry::load(std::path::Path::new(IES_FIXTURE)).unwrap();
        {
            let l = light_mut(&mut scene, id);
            l.photometry_file = IES_FIXTURE.into();
            l.intensity = 2.0 * file.radiant_intensity();
            l.width = 0.3;
            l.cone_angle = 1.0;
        }
        let lit = scene_lights(&scene)[0].clone();
        assert!(lit.ies.as_deref().unwrap().contains("TILT=NONE"));
        assert!(close(lit.strength[0], 2.0));
        assert!(
            matches!(lit.shape, LightShape::Spot { radius, .. } if (radius - 0.15).abs() < 1e-6)
        );
        assert!(light_notes(&scene).is_empty());
        light_mut(&mut scene, id).photometry_file = "/nonexistent.ies".into();
        assert!(scene_lights(&scene)[0].ies.is_none());
        assert_eq!(light_notes(&scene).len(), 1);
    }

    /// LP-SUN-06: Physical Sun sets the sun's strength; at night it's out.
    #[test]
    fn physical_sun_sets_strength() {
        let mut scene = camera_light_scene();
        let id = scene.items.iter().find(|i| i.light.is_some()).unwrap().id;
        light_mut(&mut scene, id).sun.enabled = true;
        let s = scene_lights(&scene)[0].strength[0];
        let want = light_mut(&mut scene, id).sun.strength(3.0);
        assert!(close(s, want) && s > 0.0 && s <= 3.0);
        light_mut(&mut scene, id).sun.time = 1.0;
        assert!(scene_lights(&scene).is_empty());
    }

    /// LP-DM-01: domes add even world light; Render, Dissolve, Enable and
    /// Opacity count; they aren't Cycles lamps.
    #[test]
    fn dome_lights_add_world_light() {
        let (mut scene, id) = one_light(LightKind::Dome, Default::default());
        assert!(scene_lights(&scene).is_empty());
        assert_eq!(scene_dome(&scene), [3.0; 3]);
        {
            let l = light_mut(&mut scene, id);
            l.color = [1.0, 0.5, 0.0];
            l.dissolve = 0.5;
            l.stored.opacity = 0.5;
        }
        assert_eq!(scene_dome(&scene), [0.75, 0.375, 0.0]);
        light_mut(&mut scene, id).stored.material_enabled = false;
        assert_eq!(scene_dome(&scene), [0.0; 3]);
        let s = Settings::studio(8, 8, view()).with_scene_lights(&scene);
        assert_eq!(s.dome, [0.0; 3]);
    }

    /// LM-01 / LM-04 scale a lamp; LP-22 names its light group.
    #[test]
    fn material_and_light_groups_reach_lamps() {
        let (mut scene, id) = one_light(LightKind::Point, Default::default());
        let full = scene_lights(&scene)[0].strength[0];
        light_mut(&mut scene, id).stored.opacity = 0.25;
        assert!(close(
            scene_lights(&scene)[0].strength[0],
            f64::from(full) * 0.25
        ));
        light_mut(&mut scene, id).stored.material_enabled = false;
        assert!(scene_lights(&scene).is_empty());
        light_mut(&mut scene, id).stored.material_enabled = true;
        light_mut(&mut scene, id).lpe_label = "Key".into();
        assert_eq!(scene_lights(&scene)[0].lightgroup.as_deref(), Some("Key"));
        let second = scene
            .add_light(LightSettings::new(LightKind::Cylinder), Default::default())
            .unwrap();
        light_mut(&mut scene, second).lpe_label = "Key".into();
        let third = scene
            .add_light(LightSettings::new(LightKind::Spot), Default::default())
            .unwrap();
        light_mut(&mut scene, third).lpe_label = "Rim".into();
        assert_eq!(scene_light_groups(&scene), ["Key", "Rim"]);
        // The cylinder's glowing tube counts toward its group too.
        let tube = &light_meshes(&scene, true).unwrap()[0];
        assert_eq!(
            tube.shader.as_ref().unwrap().lightgroup.as_deref(),
            Some("Key")
        );
        let s = Settings::studio(8, 8, view()).with_scene_lights(&scene);
        assert_eq!(s.light_groups, ["Key", "Rim"]);
    }

    /// Gobo layers go to spot lamps only, enabled ones with a picture.
    #[test]
    fn layers_project_through_spots_only() {
        use operandi_core::camera_light::{LightBlend, LightLayer};
        let layer = |image: &str, enabled| LightLayer {
            image: image.into(),
            enabled,
            blend: LightBlend::Screen,
            opacity: 0.5,
        };
        let (mut scene, id) = one_light(LightKind::Spot, Default::default());
        light_mut(&mut scene, id).layers = vec![
            layer("/a.png", true),
            layer("/b.png", false),
            layer("", true),
        ];
        let l = scene_lights(&scene)[0].clone();
        assert_eq!(l.layers, [("/a.png".to_string(), 4, 0.5)]);
        let half = (LightSettings::new(LightKind::Spot).cone_angle / 2.0).tan();
        assert!(close(l.gobo_tan_half, half));
        let (mut point, pid) = one_light(LightKind::Point, Default::default());
        light_mut(&mut point, pid).layers = vec![layer("/a.png", true)];
        assert!(scene_lights(&point)[0].layers.is_empty());
    }

    /// LP-40..44: closed beam volumes of the right size per kind.
    #[test]
    fn volumetric_beams_by_kind() {
        use operandi_core::camera_light::Volumetrics;
        let beam = |kind: LightKind| {
            let (mut scene, id) = one_light(kind, Default::default());
            assert!(light_volumes(&scene).unwrap().is_empty(), "off by default");
            let mut v = Volumetrics::new(kind);
            v.enabled = true;
            v.height = 4.0;
            light_mut(&mut scene, id).volumetrics = Some(v);
            let meshes = light_volumes(&scene).unwrap();
            assert_eq!(meshes.len(), 1);
            let m = meshes[0].clone();
            // Closed: every edge is shared by exactly two triangles.
            let mut edges = std::collections::HashMap::new();
            for t in &m.triangles {
                for k in 0..3 {
                    let (a, b) = (t[k].min(t[(k + 1) % 3]), t[k].max(t[(k + 1) % 3]));
                    *edges.entry((a, b)).or_insert(0) += 1;
                }
            }
            assert!(edges.values().all(|n| *n == 2), "{kind:?} not closed");
            let shader = m.shader.as_ref().unwrap();
            let b = shader.volume.unwrap();
            assert_eq!((b.density, b.attenuation), (0.5, 0.1));
            m
        };
        let span = |m: &RenderMesh, axis: usize| {
            let v: Vec<f32> = m.positions.iter().map(|p| p[axis]).collect();
            (
                v.iter().cloned().fold(f32::MAX, f32::min),
                v.iter().cloned().fold(f32::MIN, f32::max),
            )
        };
        // Directional: 0.5 m radius, 4 m down −Z.
        let d = beam(LightKind::Directional);
        assert!(close(span(&d, 2).0, -4.0) && close(span(&d, 2).1, 0.0));
        assert!(close(span(&d, 0).1, 0.5));
        // Spot: widens by the 45° cone over 4 m from a point base.
        let s = beam(LightKind::Spot);
        let r = 4.0 * (22.5f64).to_radians().tan();
        assert!(close(span(&s, 0).1, r));
        // Point: a 1 m sphere.
        let p = beam(LightKind::Point);
        assert!(close(span(&p, 1).1, 1.0) && close(span(&p, 1).0, -1.0));
        beam(LightKind::Photometric);
        // A volume needs density.
        let (mut scene, id) = one_light(LightKind::Point, Default::default());
        let mut v = Volumetrics::new(LightKind::Point);
        v.enabled = true;
        v.density = 0.0;
        light_mut(&mut scene, id).volumetrics = Some(v);
        assert!(light_volumes(&scene).unwrap().is_empty());
    }

    /// Two boxes (left and right) under one point light, its linking set to
    /// `link` with a group holding the left box.
    fn linked_scene(
        link: Option<(operandi_core::camera_light::LinkMode, bool)>,
    ) -> (Scene, u64, u64) {
        use operandi_core::camera_light::LightLinking;
        let mut scene = Scene::default();
        let mut boxes = Vec::new();
        for x in [-0.75, 0.75] {
            scene.new_mesh().unwrap();
            let item = scene.items.last_mut().unwrap();
            item.mesh = Mesh::box_mesh(DVec3::new(x, 0.0, 0.0), DVec3::new(1.0, 1.0, 1.0), 1)
                .unwrap()
                .into();
            boxes.push(item.id);
        }
        let group = scene.new_group(Some("Left"), &[boxes[0]]).unwrap();
        let mut light = LightSettings::new(LightKind::Point);
        light.intensity = 10.0;
        if let Some((mode, with_group)) = link {
            light.linking = Some(LightLinking {
                control: true,
                group: with_group.then_some(group),
                mode,
            });
        }
        scene
            .add_light(
                light,
                operandi_core::scene::Transform {
                    translation: DVec3::new(0.0, 0.0, 3.0),
                    ..Default::default()
                },
            )
            .unwrap();
        (scene, boxes[0], boxes[1])
    }

    #[test]
    fn link_sets_give_receivers_and_memberships() {
        use operandi_core::camera_light::LinkMode;
        let (scene, left, right) = linked_scene(None);
        assert_eq!(link_sets(&scene), LinkSets::default(), "no rules, no sets");
        let (scene, left2, right2) = linked_scene(Some((LinkMode::Include, true)));
        let sets = link_sets(&scene);
        let light = scene.items.iter().find(|i| i.light.is_some()).unwrap().id;
        let (l, r) = (sets.receiver[&left2], sets.receiver[&right2]);
        assert_eq!(l, 0, "lit by every light");
        assert_ne!(r, 0);
        let m = sets.membership[&light];
        assert!(m & (1 << l) != 0 && m & (1 << r) == 0);
        // Meshes carry their set; the lamp its membership.
        let meshes = scene_meshes(&scene).unwrap();
        assert!(meshes.iter().any(|x| x.light_set == r));
        assert_eq!(scene_lights(&scene)[0].light_membership, Some(m));
        let _ = (left, right);
        // Include with no group lights nothing: no set has its bit.
        let (scene, ..) = linked_scene(Some((LinkMode::Include, false)));
        let sets = link_sets(&scene);
        let light = scene.items.iter().find(|i| i.light.is_some()).unwrap().id;
        let m = sets.membership[&light];
        assert!(
            scene
                .items
                .iter()
                .all(|i| m & (1 << sets.receiver[&i.id]) == 0)
        );
        // Exclude with no group lights everything.
        let (scene, ..) = linked_scene(Some((LinkMode::Exclude, false)));
        let sets = link_sets(&scene);
        let light = scene.items.iter().find(|i| i.light.is_some()).unwrap().id;
        let m = sets.membership[&light];
        assert!(
            scene
                .items
                .iter()
                .all(|i| m & (1 << sets.receiver[&i.id]) != 0)
        );
    }

    /// LP-11: strength × (1 − Dissolve); 100 % leaves the light out.
    #[test]
    fn dissolve_scales_strength() {
        let (mut scene, id) = one_light(LightKind::Point, Default::default());
        let full = scene_lights(&scene)[0].strength[0];
        light_mut(&mut scene, id).dissolve = 0.25;
        assert!(close(
            scene_lights(&scene)[0].strength[0],
            f64::from(full) * 0.75
        ));
        light_mut(&mut scene, id).dissolve = 1.0;
        assert!(scene_lights(&scene).is_empty());
    }

    /// LP-19..21 and LM-12/13 reach the Cycles light; a partial Affect
    /// counts as on and is noted (LPQ-07).
    #[test]
    fn visibility_rows_and_affect_switches_map_to_cycles() {
        let (mut scene, id) = one_light(LightKind::Area, Default::default());
        let l = scene_lights(&scene)[0].clone();
        assert!(!l.visible_to_camera && !l.visible_to_reflection && !l.visible_to_refraction);
        assert!(l.affects_diffuse && l.affects_specular);
        {
            let light = light_mut(&mut scene, id);
            light.visible_to_camera = true;
            light.stored.visible_to_reflection = true;
            light.affect_specular = 0.0;
        }
        let l = scene_lights(&scene)[0].clone();
        assert!(l.visible_to_camera && l.visible_to_reflection && !l.visible_to_refraction);
        assert!(l.affects_diffuse && !l.affects_specular);
        assert!(light_notes(&scene).is_empty());
        light_mut(&mut scene, id).affect_diffuse = 0.4;
        assert!(scene_lights(&scene)[0].affects_diffuse);
        assert_eq!(light_notes(&scene).len(), 1);
        // Neither switch on: the light is left out.
        light_mut(&mut scene, id).affect_diffuse = 0.0;
        assert!(scene_lights(&scene).is_empty());
    }

    /// LP-PO: a portal becomes a Cycles portal sized like an area light
    /// (× item scale), whatever its colour, Dissolve or Affect rows say.
    #[test]
    fn portals_become_cycles_portals() {
        let t = operandi_core::scene::Transform {
            scale: DVec3::new(2.0, 3.0, 1.0),
            ..Default::default()
        };
        let (mut scene, id) = one_light(LightKind::Portal, t);
        {
            let p = light_mut(&mut scene, id);
            p.dissolve = 1.0;
            p.affect_diffuse = 0.0;
            p.affect_specular = 0.0;
            p.falloff = LightFalloff::None;
            p.shape = AreaShape::Elliptical;
        }
        let lights = scene_lights(&scene);
        assert_eq!(lights.len(), 1);
        assert_eq!(
            lights[0].shape,
            LightShape::Portal {
                size: [2.0, 3.0],
                ellipse: true
            }
        );
        assert!(!lights[0].cast_shadow && !lights[0].visible_to_camera);
        // No notes about a portal's unused rows.
        assert!(light_notes(&scene).is_empty());
        // Render No leaves it out like any light.
        light_mut(&mut scene, id).render = operandi_core::camera_light::LightRender::Off;
        assert!(scene_lights(&scene).is_empty());
        assert_eq!(
            light_power(&LightSettings::new(LightKind::Portal), 1.0),
            0.0
        );
    }

    #[test]
    fn point_light_power_is_intensity_times_four_pi() {
        let t = operandi_core::scene::Transform {
            translation: DVec3::new(1.0, 2.0, 3.0),
            ..Default::default()
        };
        let (mut scene, id) = one_light(LightKind::Point, t);
        light_mut(&mut scene, id).radius = 0.25;
        let l = scene_lights(&scene)[0].clone();
        assert_eq!(l.shape, LightShape::Point { radius: 0.25 });
        assert_eq!(l.position, DVec3::new(1.0, 2.0, 3.0));
        let w = 3.0 * 4.0 * std::f64::consts::PI;
        assert!(l.strength.iter().all(|&c| close(c, w)), "{:?}", l.strength);
        // Inverse-square is the only falloff Cycles has.
        assert!(light_notes(&scene).is_empty());
        light_mut(&mut scene, id).falloff = LightFalloff::InverseDistance;
        assert_eq!(light_notes(&scene).len(), 1);
    }

    #[test]
    fn spot_cone_and_soft_edge_map_to_size_and_blend() {
        let (mut scene, id) = one_light(LightKind::Spot, Default::default());
        let l = scene_lights(&scene)[0].clone();
        // 45° full cone, 5° soft edge: blend = (cos 17.5° − cos 22.5°) /
        // (1 − cos 22.5°) (spec v2).
        let LightShape::Spot {
            radius,
            size,
            blend,
        } = l.shape
        else {
            panic!("{:?}", l.shape)
        };
        assert_eq!(radius, 0.0);
        let (h, e) = (22.5f64.to_radians(), 5f64.to_radians());
        let want = ((h - e).cos() - h.cos()) / (1.0 - h.cos());
        assert!(close(size, 45f64.to_radians()) && close(blend, want));
        assert!(
            l.strength
                .iter()
                .all(|&c| close(c, 12.0 * std::f64::consts::PI))
        );
        // Shines down local -Z.
        assert_eq!(l.direction, -DVec3::Z);
        // An edge wider than half the cone is all soft.
        light_mut(&mut scene, id).soft_edge = 1.0;
        let LightShape::Spot { blend, .. } = scene_lights(&scene)[0].shape else {
            panic!()
        };
        assert_eq!(blend, 1.0);
        let l = light_mut(&mut scene, id);
        assert!((l.spot_full_angle() - 0.0).abs() < 1e-12);
    }

    #[test]
    fn area_light_size_follows_item_scale_and_power_its_area() {
        use operandi_core::camera_light::AreaShape;
        let t = operandi_core::scene::Transform {
            scale: DVec3::new(2.0, 3.0, 1.0),
            ..Default::default()
        };
        let (mut scene, id) = one_light(LightKind::Area, t);
        let l = scene_lights(&scene)[0].clone();
        assert_eq!(
            l.shape,
            LightShape::Area {
                size: [2.0, 3.0],
                ellipse: false
            }
        );
        // Radiance 3 × 6 m² × π.
        assert!(
            l.strength
                .iter()
                .all(|&c| close(c, 18.0 * std::f64::consts::PI))
        );
        light_mut(&mut scene, id).shape = AreaShape::Elliptical;
        let l = scene_lights(&scene)[0].clone();
        assert!(matches!(l.shape, LightShape::Area { ellipse: true, .. }));
        assert!(
            l.strength
                .iter()
                .all(|&c| close(c, 18.0 * std::f64::consts::FRAC_PI_4 * std::f64::consts::PI))
        );
        // Partial Affect Specular is noted, 0 % turns specular off.
        light_mut(&mut scene, id).affect_specular = 0.5;
        assert_eq!(light_notes(&scene).len(), 1);
        light_mut(&mut scene, id).affect_specular = 0.0;
        assert!(!scene_lights(&scene)[0].affects_specular);
        assert!(light_notes(&scene).is_empty());
    }

    /// Regression (patchy renders, 2026-11-05): a smooth sphere keeps one
    /// render point per mesh point; corner normals that differ only by
    /// rounding used to split every point and shade each polygon apart.
    #[test]
    fn smooth_sphere_points_stay_shared() {
        use operandi_core::{Command, Editor, RadialParameters, Tool};
        let mut e = Editor::default();
        e.scene.new_mesh().unwrap();
        e.dispatch(Command::Activate(Tool::Sphere)).unwrap();
        let mut p = e.session.live.as_ref().unwrap().params.clone();
        p.radial = Some(RadialParameters {
            radius: DVec3::splat(0.5),
            sides: 24,
            segments: 12,
        });
        e.dispatch(Command::Preview(p)).unwrap();
        e.dispatch(Command::Apply).unwrap();
        e.dispatch(Command::Drop).unwrap();
        let points = e.scene.items[0].mesh.vertices.len();
        let m = &scene_meshes(&e.scene).unwrap()[0];
        assert_eq!(m.positions.len(), points);
    }

    #[test]
    fn cameras_and_lights_are_not_render_meshes() {
        let scene = camera_light_scene();
        assert_eq!(scene_meshes(&scene).unwrap().len(), 1);
    }

    #[test]
    fn box_becomes_twelve_triangles_placed_by_its_transform() {
        let mut scene = Scene::default();
        scene.new_mesh().unwrap();
        let item = scene.active_mut().unwrap();
        item.mesh = Mesh::box_mesh(DVec3::ZERO, DVec3::ONE, 1).unwrap().into();
        item.transform.translation = DVec3::new(10., 0., 0.);
        let meshes = scene_meshes(&scene).unwrap();
        assert_eq!(meshes.len(), 1);
        assert_eq!(meshes[0].triangles.len(), 12);
        // The points stay in the item's space; the transform moves them.
        assert!(meshes[0].positions.iter().all(|p| p[0].abs() <= 0.5));
        assert!(
            meshes[0]
                .world_positions()
                .iter()
                .all(|p| p[0] >= 9.5 && p[0] <= 10.5)
        );
    }

    #[test]
    fn creases_come_from_corner_normals_on_shared_points() {
        let mut scene = Scene::default();
        scene.new_mesh().unwrap();
        scene.active_mut().unwrap().mesh =
            Mesh::box_mesh(DVec3::ZERO, DVec3::ONE, 1).unwrap().into();
        // 40°: every cube corner is a crease on all three sides, so each
        // corner's normal is its side's; the 8 points stay shared.
        let m = &scene_meshes(&scene).unwrap()[0];
        assert_eq!(m.positions.len(), 8);
        assert_eq!(m.normals.len(), m.triangles.len() * 3);
        assert!(m.smooth.iter().all(|&s| s == 1));
        let axis_aligned = |n: &[f32; 3]| n.iter().filter(|c| c.abs() > 0.999).count() == 1;
        assert!(m.normals.iter().all(axis_aligned));
        // 100°: the sides blend, each corner leans out along the diagonal.
        scene.smoothing.angle = 100.;
        let m = &scene_meshes(&scene).unwrap()[0];
        assert_eq!(m.positions.len(), 8);
        assert!(
            m.normals
                .iter()
                .all(|n| n.iter().all(|c| (c.abs() - 1.0 / 3f32.sqrt()).abs() < 1e-4))
        );
        // 0 %: flat triangles.
        scene.smoothing.amount = 0.;
        assert!(
            scene_meshes(&scene).unwrap()[0]
                .smooth
                .iter()
                .all(|&s| s == 0)
        );
    }

    #[test]
    fn each_material_becomes_its_own_mesh() {
        let mut scene = Scene::default();
        scene.new_mesh().unwrap();
        let item = scene.active_mut().unwrap();
        item.mesh = Mesh::box_mesh(DVec3::ZERO, DVec3::ONE, 1).unwrap().into();
        let mesh = &mut item.mesh;
        mesh.faces[0].material = "Red".into();
        mesh.faces[1].material = "Unstored".into();
        // No stored materials: one default mesh.
        let meshes = scene_meshes(&scene).unwrap();
        assert_eq!(meshes.len(), 1);
        assert_eq!(meshes[0].shader, None);
        let red = operandi_core::Material {
            color: [1.0, 0.0, 0.0],
            diffuse: 0.5,
            smoothing: false,
            ..Default::default()
        };
        scene.materials.insert("Red".into(), red);
        let meshes = scene_meshes(&scene).unwrap();
        assert_eq!(meshes.len(), 2);
        let red_mesh = meshes.iter().find(|m| m.shader.is_some()).unwrap();
        assert_eq!(red_mesh.triangles.len(), 2);
        assert!(red_mesh.smooth.iter().all(|&s| s == 0));
        let sh = red_mesh.shader.as_ref().unwrap();
        // Base Color is the Diffuse Color; Diffuse Amount (50 %) is ignored
        // by the Principled model.
        assert_eq!(sh.constant(Input::BaseColor), Some([1.0, 0.0, 0.0]));
        // Specular 50 % is the usual IOR 1.5 (F0 0.04).
        assert!((sh.constant(Input::Ior).unwrap()[0] - 1.5).abs() < 1e-4);
        let other = meshes.iter().find(|m| m.shader.is_none()).unwrap();
        assert_eq!(other.triangles.len(), 10);
    }

    /// The shader tree drives renders: a Constant texture over the Base
    /// Material, a masked group, and shader visibility (ST-4).
    #[test]
    fn shader_tree_layers_reach_the_render() {
        use operandi_core::shader_tree::{NewLayer, NodeKind, TagMask, TextureSource};
        let mut scene = Scene::default();
        scene.new_mesh().unwrap();
        let item = scene.active_mut().unwrap();
        item.mesh = Mesh::box_mesh(DVec3::ZERO, DVec3::ONE, 1).unwrap().into();
        item.mesh.faces[0].material = "Glow".into();
        let tree = &mut scene.shader_tree;
        // A group for "Glow" holding a blue Constant at 50 %, and a shader
        // that hides it from the camera.
        let group = tree.add(NewLayer::Group, Some(4)).unwrap();
        let mut g = tree.get(group).unwrap().clone();
        if let NodeKind::Group(m) = &mut g.kind {
            m.tag = TagMask::Name("Glow".into());
        }
        tree.replace(g).unwrap();
        let tex = tree.add(NewLayer::Constant, Some(group)).unwrap();
        let mut t = tree.get(tex).unwrap().clone();
        t.layer.opacity = 0.5;
        if let NodeKind::Texture(x) = &mut t.kind {
            x.source = TextureSource::Constant {
                color: [0., 0., 1.],
                value: 0.,
            };
        }
        tree.replace(t).unwrap();
        let shader = tree.add(NewLayer::Shader, Some(group)).unwrap();
        let mut sh = tree.get(shader).unwrap().clone();
        if let NodeKind::Shader(x) = &mut sh.kind {
            x.visible_to_camera = false;
        }
        tree.replace(sh).unwrap();
        // The group sits below the Base Shader: its shader loses.
        let meshes = scene_meshes(&scene).unwrap();
        assert_eq!(meshes.len(), 2);
        let glow = meshes.iter().find_map(|m| m.shader.as_ref()).unwrap();
        // Base 0.6 grey (Diffuse Amount ignored); colour halfway to blue.
        let base = glow.constant(Input::BaseColor).unwrap();
        assert!(
            (base[0] - 0.3).abs() < 1e-5 && (base[2] - 0.8).abs() < 1e-5,
            "{base:?}"
        );
        assert!(glow.visible_to_camera);
        // On top of Render, the group's shader wins.
        tree_to_top(&mut scene, group);
        let meshes = scene_meshes(&scene).unwrap();
        let glow = meshes.iter().find_map(|m| m.shader.as_ref()).unwrap();
        assert!(!glow.visible_to_camera);
    }

    fn tree_to_top(scene: &mut Scene, id: operandi_core::shader_tree::NodeId) {
        use operandi_core::shader_tree::Drop;
        scene
            .shader_tree
            .move_to(
                &[id],
                Drop {
                    parent: None,
                    index: 0,
                },
            )
            .unwrap();
    }

    #[test]
    fn image_maps_carry_uvs_and_a_node_program() {
        use operandi_core::shader_tree::{NewLayer, NodeKind, TextureSource};
        let mut scene = Scene::default();
        scene.new_mesh().unwrap();
        scene.active_mut().unwrap().mesh =
            Mesh::box_mesh(DVec3::ZERO, DVec3::ONE, 1).unwrap().into();
        scene.images.push(operandi_core::backdrop::SceneImage {
            id: 7,
            name: "grid".into(),
            path: "/tmp/grid.png".into(),
            width: 4,
            height: 4,
        });
        let tex = scene.shader_tree.add(NewLayer::ImageMap, Some(4)).unwrap();
        let mut t = scene.shader_tree.get(tex).unwrap().clone();
        if let NodeKind::Texture(x) = &mut t.kind
            && let TextureSource::ImageMap { image, .. } = &mut x.source
        {
            *image = Some(7);
        }
        scene.shader_tree.replace(t).unwrap();
        let meshes = scene_meshes(&scene).unwrap();
        assert_eq!(meshes.len(), 1);
        let m = &meshes[0];
        let sh = m.shader.as_ref().unwrap();
        assert_eq!(sh.images, vec!["/tmp/grid.png".to_string()]);
        assert!(sh.is_valid());
        assert_eq!(sh.constant(Input::BaseColor), None);
        assert_eq!(m.uvs.len(), m.triangles.len() * 3);
    }

    /// A 4 m plane at z = 0 facing +Z, with UVs, whose Base Material glows
    /// blue (diffuse black), and an Image Map layer driving Luminous Color
    /// with picture `path` (Nearest filtering), made through the editor so
    /// it has its Texture Locator. Returns the editor, layer and locator.
    fn locator_scene(path: &str) -> (operandi_core::Editor, u64, u64) {
        use operandi_core::Command;
        use operandi_core::shader_tree::{
            Filtering, NewLayer, NodeKind, ShaderTreeEdit, TextureEffect, TextureSource,
        };
        let mut e = operandi_core::Editor::default();
        e.scene.new_mesh().unwrap();
        let mut plane =
            Mesh::box_mesh(DVec3::ZERO, DVec3::new(4.0, 4.0, 0.0), 2).unwrap_or_else(|_| {
                Mesh::box_mesh(DVec3::ZERO, DVec3::new(4.0, 4.0, 1e-3), 2).unwrap()
            });
        for f in &mut plane.faces {
            let n = f.vertices.len();
            f.uv = Some(
                (0..n)
                    .map(|k| glam::DVec2::new(k as f64 / n as f64, 0.5))
                    .collect(),
            );
        }
        e.scene.active_mut().unwrap().mesh = plane.into();
        let mut base = e.scene.shader_tree.get(4).unwrap().clone();
        if let NodeKind::Material(m) = &mut base.kind {
            m.diffuse_color = [0.0; 3];
            m.specular_amount = 0.0;
            m.luminous_color = [0.0, 0.0, 1.0];
            m.luminous_intensity = 1.0;
            m.double_sided = true;
        }
        e.scene.shader_tree.replace(base).unwrap();
        let layer = e.scene.shader_tree.next_id;
        e.dispatch(Command::ShaderTree(ShaderTreeEdit::Add {
            layer: NewLayer::ImageMap,
            selected: Some(4),
        }))
        .unwrap();
        e.dispatch(Command::ShaderTree(ShaderTreeEdit::SetImage {
            node: layer,
            image: Some((path.into(), 2, 2)),
        }))
        .unwrap();
        let mut node = e.scene.shader_tree.get(layer).unwrap().clone();
        let NodeKind::Texture(t) = &mut node.kind else {
            panic!()
        };
        t.effect = TextureEffect::LuminousColor;
        if let TextureSource::ImageMap { settings, .. } = &mut t.source {
            settings.filtering = Filtering::Nearest;
        }
        let locator = t.locator.unwrap();
        e.dispatch(Command::ShaderTree(ShaderTreeEdit::Replace {
            node,
            continuing: false,
        }))
        .unwrap();
        (e, layer, locator)
    }

    fn set_projection(
        e: &mut operandi_core::Editor,
        locator: u64,
        f: impl FnOnce(&mut operandi_core::texture_locator::TextureLocator),
    ) {
        let item = e.scene.items.iter().find(|i| i.id == locator).unwrap();
        let mut settings = item.texture_locator().unwrap().clone();
        f(&mut settings);
        let transform = item.transform.clone();
        e.dispatch(operandi_core::Command::ShaderTree(
            operandi_core::shader_tree::ShaderTreeEdit::SetLocator {
                locator,
                settings: Box::new(settings),
                transform,
                continuing: false,
            },
        ))
        .unwrap();
    }

    #[test]
    fn locator_projections_compile_to_the_op_list() {
        use operandi_core::shader_tree::Projection;
        use operandi_core::texture_locator::Tiling;
        let (mut e, _, locator) = locator_scene("/tmp/quads.png");
        // UV Map (starting): one UV op, the image reads it, the mesh
        // exports UVs.
        let m = &scene_meshes(&e.scene).unwrap()[0];
        let sh = m.shader.as_ref().unwrap();
        assert!(sh.is_valid());
        let uv = sh.ops.iter().position(|o| o.op == ShaderOp::UV).unwrap();
        assert_eq!(sh.image_vectors, vec![uv as i32]);
        assert_eq!(sh.image_extensions, vec![tile_code(Tiling::Repeat)]);
        assert!(sh.needs_uvs() && !m.uvs.is_empty());
        // Planar Z with Reset: locator point, planar coordinates, a clip
        // extension and the coverage mask; no UVs needed.
        set_projection(&mut e, locator, |l| {
            l.projection = Projection::Planar;
            l.axis = 2;
            l.repeat = [2.0, 3.0];
            l.tiling = [Tiling::Reset; 2];
        });
        let m = &scene_meshes(&e.scene).unwrap()[0];
        let sh = m.shader.as_ref().unwrap();
        assert!(sh.is_valid());
        let loc = sh
            .ops
            .iter()
            .position(|o| o.op == ShaderOp::LOCATOR)
            .unwrap();
        let planar = sh
            .ops
            .iter()
            .position(|o| o.op == ShaderOp::PLANAR)
            .unwrap();
        assert_eq!(sh.ops[planar].a, loc as i32);
        assert_eq!(sh.ops[planar].mode, 2);
        assert_eq!(sh.ops[planar].value, [0.5, 2.0, 3.0]);
        // A 1 m locator at the origin on an unmoved item: the identity.
        assert_eq!(
            sh.ops[loc].xform,
            [1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0]
        );
        assert_eq!(sh.image_vectors, vec![planar as i32]);
        assert_eq!(sh.image_extensions, vec![tile_code(Tiling::Reset)]);
        assert!(
            sh.ops
                .iter()
                .any(|o| o.op == ShaderOp::INSIDE && o.mode == 3)
        );
        assert!(!sh.needs_uvs() && m.uvs.is_empty());
        // Mixed tiling tiles the vector first.
        set_projection(&mut e, locator, |l| {
            l.tiling = [Tiling::Mirror, Tiling::Edge]
        });
        let sh = scene_meshes(&e.scene).unwrap()[0].shader.clone().unwrap();
        let tile = sh.ops.iter().position(|o| o.op == ShaderOp::TILE).unwrap();
        assert_eq!(
            sh.ops[tile].mode,
            tile_code(Tiling::Mirror) | tile_code(Tiling::Edge) << 2
        );
        assert_eq!(sh.image_vectors, vec![tile as i32]);
        assert_eq!(sh.image_extensions, vec![tile_code(Tiling::Edge)]);
        // Solid: an image shows nothing, so the plane renders its base.
        set_projection(&mut e, locator, |l| l.projection = Projection::Solid);
        let sh = scene_meshes(&e.scene).unwrap()[0].shader.clone().unwrap();
        assert!(sh.images.is_empty());
        // A named UV map is the one the mesh exports.
        set_projection(&mut e, locator, |l| {
            l.projection = Projection::UvMap;
            l.uv_map = Some("Second".into());
        });
        let item = e.scene.selection.item.unwrap();
        let mesh = &mut e
            .scene
            .items
            .iter_mut()
            .find(|i| i.id == item)
            .unwrap()
            .mesh;
        let faces: Vec<Vec<Option<glam::DVec2>>> = mesh
            .faces
            .iter()
            .map(|f| vec![Some(glam::DVec2::new(0.25, 0.75)); f.vertices.len()])
            .collect();
        let mut owned: Mesh = (**mesh).clone();
        owned.uv_maps.insert("Second".into(), faces);
        *mesh = owned.into();
        let m = &scene_meshes(&e.scene).unwrap()[0];
        assert_eq!(m.shader.as_ref().unwrap().uv_map.as_deref(), Some("Second"));
        assert!(m.uvs.iter().all(|uv| *uv == [0.25, 0.75]));
    }

    /// A plane (as `locator_scene`) whose Base Material glows blue, with a
    /// procedural layer driving Luminous Color: zone 1 red, zone 2 green,
    /// locator Solid on axis Z. Returns the editor and layer.
    fn procedural_scene(
        kind: operandi_core::procedural::ProceduralKind,
        f: impl FnOnce(&mut operandi_core::procedural::Procedural),
    ) -> (operandi_core::Editor, u64) {
        use operandi_core::Command;
        use operandi_core::shader_tree::{
            NewLayer, NodeKind, ShaderTreeEdit, TextureEffect, TextureSource,
        };
        let (mut e, image_layer, _) = locator_scene("/tmp/unused.png");
        e.dispatch(Command::ShaderTree(ShaderTreeEdit::Remove(vec![
            image_layer,
        ])))
        .unwrap();
        let layer = e.scene.shader_tree.next_id;
        e.dispatch(Command::ShaderTree(ShaderTreeEdit::Add {
            layer: NewLayer::Procedural(kind),
            selected: None,
        }))
        .unwrap();
        let mut node = e.scene.shader_tree.get(layer).unwrap().clone();
        let NodeKind::Texture(t) = &mut node.kind else {
            panic!()
        };
        t.effect = TextureEffect::LuminousColor;
        let TextureSource::Procedural(p) = &mut t.source else {
            panic!()
        };
        p.zones.zone1_color = [1.0, 0.0, 0.0];
        p.zones.zone2_color = [0.0, 1.0, 0.0];
        f(p);
        let locator = t.locator.unwrap();
        e.dispatch(Command::ShaderTree(ShaderTreeEdit::Replace {
            node,
            continuing: false,
        }))
        .unwrap();
        set_projection(&mut e, locator, |l| l.axis = 2);
        (e, layer)
    }

    #[test]
    fn procedurals_compile_to_pattern_ops() {
        use operandi_core::procedural::{Pattern, ProceduralKind};
        let (_, _) = procedural_scene(ProceduralKind::Checker, |_| {});
        for kind in ProceduralKind::ALL {
            let (e, _) = procedural_scene(*kind, |p| p.zones.bias = 0.7);
            let sh = scene_meshes(&e.scene).unwrap()[0].shader.clone().unwrap();
            assert!(sh.is_valid());
            let pattern = sh
                .ops
                .iter()
                .position(|o| o.op == ShaderOp::PATTERN)
                .unwrap();
            let loc = sh.ops[pattern].a as usize;
            assert_eq!(sh.ops[loc].op, ShaderOp::LOCATOR);
            assert_eq!(sh.ops[pattern].xform[1], 2.0, "axis Z");
            // Gabor and Poisson use Brightness/Contrast instead.
            let bias = operandi_core::procedural::Procedural::new(*kind)
                .brightness_contrast()
                .is_none();
            assert_eq!(
                sh.ops
                    .iter()
                    .any(|o| o.op == ShaderOp::BIAS_GAIN && o.value[0] == 0.7),
                bias,
                "{kind:?}"
            );
            // Solid needs no UVs and reads no image.
            assert!(!sh.needs_uvs() && sh.images.is_empty());
        }
        let (e, _) = procedural_scene(ProceduralKind::Noise, |p| {
            if let Pattern::Noise(n) = &mut p.pattern {
                n.frequencies = 6;
            }
        });
        let sh = scene_meshes(&e.scene).unwrap()[0].shader.clone().unwrap();
        let pattern = sh.ops.iter().find(|o| o.op == ShaderOp::PATTERN).unwrap();
        assert_eq!((pattern.mode, pattern.xform[2]), (3, 6.0));
    }

    /// Materials stage 3: every procedural over a locator-projected image
    /// renders through the tree's MaterialX graph with the same Cycles
    /// nodes as compiling the layer stack straight.
    #[test]
    fn tree_materials_render_through_their_materialx_graph() {
        use operandi_core::materialx::tree;
        use operandi_core::procedural::ProceduralKind;
        let (e, _, _) = locator_scene("/tmp/unused.png");
        let mut scenes = vec![e.scene];
        for kind in ProceduralKind::ALL {
            scenes.push(procedural_scene(*kind, |_| {}).0.scene);
        }
        for scene in &scenes {
            let tree_ = &scene.shader_tree;
            let item = scene
                .items
                .iter()
                .find(|i| !i.mesh.faces.is_empty())
                .unwrap();
            let ctx = Context {
                item: item.id,
                ancestors: &[item.id],
                material: &item.mesh.faces[0].material,
                part: None,
                sets: &[],
                locators: &scene.locator_frames(item.id),
            };
            let p = tree_.evaluate(&ctx).principled();
            let text = tree::write(&p, scene, "Surface");
            assert!(text.contains("<operandi_surface "), "{text}");
            assert_eq!(tree::read(&text).as_ref(), Ok(&p), "{text}");
            assert_eq!(
                RenderShader::compile_through_graph(&p, scene),
                RenderShader::compile(&p, scene)
            );
        }
        // The render path itself goes through the graph (its debug check
        // compares the graph with the surface it came from).
        for scene in &scenes {
            assert!(
                scene_meshes(scene)
                    .unwrap()
                    .iter()
                    .any(|m| m.shader.is_some())
            );
        }
    }

    #[test]
    fn subdivision_surfaces_render_smooth_at_the_render_level() {
        use operandi_core::subdivision::{SubdivisionSettings, Toggle, toggle};
        let mut scene = Scene::default();
        scene.new_mesh().unwrap();
        let cube: Mesh = Mesh::box_mesh(DVec3::ZERO, DVec3::ONE, 1).unwrap();
        let all: Vec<u32> = (0..cube.faces.len() as u32).collect();
        scene.active_mut().unwrap().mesh =
            toggle(&cube, &all, Toggle::CatmullClark).unwrap().into();
        // Flat Smoothing everywhere else; the surface still shades smooth.
        scene.smoothing.amount = 0.;
        // Render level 2: each side becomes 16 quads, 32 triangles.
        let m = &scene_meshes(&scene).unwrap()[0];
        assert_eq!(m.triangles.len(), 6 * 32);
        assert!(m.smooth.iter().all(|&s| s == 1));
        // One shared point per surface point: no crease splits it, even at
        // the cube's old corners.
        assert_eq!(m.positions.len(), 6 * 16 + 2);
        // The surface pulls in from the cage's corners.
        assert!(m.positions.iter().all(|p| p.iter().all(|c| c.abs() < 0.5)));
        // The render level, not the display level, decides.
        scene.active_mut().unwrap().subdivision = Some(SubdivisionSettings {
            catmull_clark_level: 3,
            catmull_clark_render_level: 1,
            ..Default::default()
        });
        assert_eq!(scene_meshes(&scene).unwrap()[0].triangles.len(), 6 * 8);
    }

    #[test]
    fn hidden_and_empty_items_are_left_out() {
        let mut scene = Scene::default();
        scene.new_mesh().unwrap();
        scene.new_mesh().unwrap();
        scene.active_mut().unwrap().mesh =
            Mesh::box_mesh(DVec3::ZERO, DVec3::ONE, 1).unwrap().into();
        scene.active_mut().unwrap().visible = false;
        assert!(scene_meshes(&scene).unwrap().is_empty());
    }

    #[test]
    fn fov_spans_the_shorter_side() {
        let wide = Settings::studio(1600, 900, view());
        let tall = Settings::studio(900, 1600, view());
        assert!((wide.cycles_fov() - 2.0 * (1.0f64 / 1.8).atan()).abs() < 1e-12);
        assert!(tall.cycles_fov() < wide.cycles_fov());
    }

    #[test]
    fn srgb_conversion_hits_the_ends() {
        let image = Image {
            width: 2,
            height: 1,
            rgba: vec![0., 0., 0., 1., 1., 1., 1., 1.],
            device: "CPU".into(),
            used_gpu: false,
            denoised: false,
            samples: 1,
            light_groups: Vec::new(),
            passes: Vec::new(),
            values: Vec::new(),
            cryptomatte_manifests: Vec::new(),
        };
        assert_eq!(image.to_srgb8(), vec![0, 0, 0, 255, 255, 255, 255, 255]);
    }

    #[test]
    fn render_commands_follow_run_pause_finish_cancel() {
        let c = RenderControl::default();
        c.resume(); // nothing to resume
        assert!(!c.pause_requested());
        c.pause();
        assert!(c.pause_requested());
        c.resume();
        assert!(!c.pause_requested());
        c.pause();
        c.finish(); // finishing a paused render lets it go on to finish
        assert!(c.finish_requested() && !c.pause_requested());
        c.pause(); // too late to pause
        assert!(c.finish_requested());
        c.cancel();
        assert!(c.cancelled());
        c.finish();
        assert!(c.cancelled());
    }

    #[test]
    fn previews_arrive_newest_first_and_only_once() {
        let c = RenderControl::default();
        assert_eq!(c.preview_since(0), None);
        c.report_preview(&[1.0; 8]);
        c.report_preview(&[2.0; 8]);
        let (generation, area) = c.preview_since(0).unwrap();
        assert_eq!((generation, area[0]), (2, 2.0));
        assert_eq!(c.preview_since(generation), None);
        c.report_progress(40, 16, true);
        let p = c.progress();
        assert_eq!((p.samples_done, p.samples_total, p.paused), (16, 16, true));
    }

    #[test]
    fn pasting_a_region_writes_only_its_rows() {
        let mut picture = vec![0.0; 4 * 3 * 4];
        let r = Region {
            x: 1,
            y: 1,
            width: 2,
            height: 2,
        };
        paste_region(&mut picture, 4, r, &[1.0; 16]);
        let lit: Vec<usize> = (0..12).filter(|&i| picture[i * 4] == 1.0).collect();
        assert_eq!(lit, vec![5, 6, 9, 10]);
        // Too little data: left alone.
        paste_region(&mut picture, 4, Region::whole(4, 3), &[2.0; 4]);
        assert!(!picture.contains(&2.0));
    }

    #[test]
    fn light_paths_map_to_bounce_limits() {
        let all = LightPaths::default();
        assert!(all.shadows && all.diffuse && all.glossy && all.transmission);
        assert_eq!(all.bounce_limits([4, 8, 8]), [4, 8, 8]);
        let some = LightPaths {
            diffuse: false,
            transmission: false,
            ..all
        };
        assert_eq!(some.bounce_limits([4, 8, 8]), [0, 8, 0]);
        // A render that doesn't set the Render item rows keeps Cycles' own
        // limits (7 each), clamp (10) and caustics (old scenes, RI-05).
        let rays = Rays::default();
        assert_eq!(rays.depths, [7, 7, 7]);
        assert_eq!(rays.max_bounces, 7);
        assert_eq!(rays.max_radiance, 10.0);
        assert_eq!(rays.caustics, [true, true]);
        // A final render keeps every light path, no adaptive sampling and
        // all threads.
        let s = Settings::studio(8, 8, view());
        assert_eq!(s.light_paths, all);
        assert_eq!(
            (s.adaptive_threshold, s.threads, s.transparent),
            (0.0, 0, false)
        );
    }

    /// Colour maps are read as sRGB; roughness, metal and height maps as
    /// plain data (Blender's Non-Color), so an 8-bit roughness map isn't
    /// darkened by the sRGB curve.
    #[test]
    fn data_maps_are_read_without_the_colour_conversion() {
        use operandi_core::shader_tree::{NewLayer, NodeKind, TextureEffect, TextureSource};
        let mut scene = Scene::default();
        scene.new_mesh().unwrap();
        scene.active_mut().unwrap().mesh =
            Mesh::box_mesh(DVec3::ZERO, DVec3::ONE, 1).unwrap().into();
        let effects = [
            ("colour.png", TextureEffect::DiffuseColor),
            ("rough.png", TextureEffect::Roughness),
            ("metal.png", TextureEffect::Metallic),
            ("height.png", TextureEffect::Displacement),
        ];
        for (k, (name, effect)) in effects.iter().enumerate() {
            let id = k as u64 + 1;
            scene.images.push(operandi_core::backdrop::SceneImage {
                id,
                name: (*name).into(),
                path: format!("/maps/{name}"),
                width: 2,
                height: 2,
            });
            let tex = scene.shader_tree.add(NewLayer::ImageMap, Some(4)).unwrap();
            let mut t = scene.shader_tree.get(tex).unwrap().clone();
            if let NodeKind::Texture(x) = &mut t.kind {
                x.effect = *effect;
                if let TextureSource::ImageMap { image, .. } = &mut x.source {
                    *image = Some(id);
                }
            }
            scene.shader_tree.replace(t).unwrap();
        }
        if let Some(n) = scene
            .shader_tree
            .nodes
            .iter_mut()
            .find(|n| matches!(n.kind, NodeKind::Material(_)))
            && let NodeKind::Material(m) = &mut n.kind
        {
            m.displacement_distance = 0.01;
        }
        let meshes = scene_meshes(&scene).unwrap();
        let shader = meshes[0].shader.as_ref().unwrap();
        let raw = |name: &str| {
            let i = shader
                .images
                .iter()
                .position(|p| p.ends_with(name))
                .unwrap_or_else(|| panic!("{name} not in {:?}", shader.images));
            shader.image_raw[i]
        };
        assert_eq!(raw("colour.png"), 0);
        assert_eq!(raw("rough.png"), 1);
        assert_eq!(raw("metal.png"), 1);
        assert_eq!(raw("height.png"), 1);
    }

    /// A unit box at the origin, its UVs (when `uvs`) laid flat from x
    /// and y, with one texture layer of `effect` set by `f` on top of the
    /// Base Material.
    fn relief_scene(
        uvs: bool,
        effect: operandi_core::shader_tree::TextureEffect,
        f: impl FnOnce(&mut operandi_core::shader_tree::TextureLayer),
    ) -> Scene {
        use operandi_core::shader_tree::{NewLayer, NodeKind};
        let mut scene = Scene::default();
        scene.new_mesh().unwrap();
        let mut mesh = Mesh::box_mesh(DVec3::ZERO, DVec3::ONE, 1).unwrap();
        if uvs {
            let points = mesh.vertices.clone();
            for face in &mut mesh.faces {
                face.uv = Some(
                    face.vertices
                        .iter()
                        .map(|&v| {
                            let p = points[v as usize];
                            glam::DVec2::new(p.x + 0.5, p.y + 0.5)
                        })
                        .collect(),
                );
            }
        }
        scene.active_mut().unwrap().mesh = mesh.into();
        let id = scene.shader_tree.add(NewLayer::Constant, Some(4)).unwrap();
        let mut node = scene.shader_tree.get(id).unwrap().clone();
        if let NodeKind::Texture(t) = &mut node.kind {
            t.effect = effect;
            f(t);
        }
        scene.shader_tree.replace(node).unwrap();
        scene
    }

    #[test]
    fn relief_compiles_to_its_own_nodes() {
        use operandi_core::shader_tree::{TextureEffect, TextureSource};
        // Displacement: a node; the surface still renders its colours.
        let scene = relief_scene(false, TextureEffect::Displacement, |t| {
            t.source = TextureSource::Constant {
                color: [0.; 3],
                value: 0.5,
            };
        });
        let meshes = scene_meshes(&scene).unwrap();
        let sh = meshes[0].shader.as_ref().unwrap();
        assert!(sh.is_valid() && sh.displaces());
        assert_eq!(sh.ops[sh.displacement as usize].value[0], 0.01);
        assert_eq!((sh.bump, sh.normal_map), (-1, -1));
        // A normal map on a mesh without UVs does nothing: studio clay.
        let normal = |t: &mut operandi_core::shader_tree::TextureLayer| {
            t.source = TextureSource::Constant {
                color: [0.9, 0.5, 0.6],
                value: 0.,
            };
        };
        let bare = scene_meshes(&relief_scene(false, TextureEffect::Normal, normal)).unwrap();
        assert_eq!(bare[0].shader, None);
        // With UVs it compiles, and the mesh carries them.
        let mapped = scene_meshes(&relief_scene(true, TextureEffect::Normal, normal)).unwrap();
        let sh = mapped[0].shader.as_ref().unwrap();
        assert!(sh.is_valid() && sh.normal_map >= 0 && !sh.displaces());
        assert_eq!(mapped[0].uvs.len(), mapped[0].triangles.len() * 3);
    }

    #[test]
    fn a_normal_map_reads_uvs_kept_in_a_named_map() {
        // Apple's toy biplane (.usdz) rendered without its normal map in
        // Cycles and Storm: imported meshes keep their UVs in named maps
        // (primvars:st becomes "Texture"), and only the polygons' own
        // UVs counted as "the mesh has UVs".
        use operandi_core::shader_tree::{TextureEffect, TextureSource};
        let mut scene = relief_scene(false, TextureEffect::Normal, |t| {
            t.source = TextureSource::Constant {
                color: [0.9, 0.5, 0.6],
                value: 0.,
            };
        });
        let item = scene.active_mut().unwrap();
        let mut mesh = (*item.mesh).clone();
        let corners: Vec<Vec<Option<glam::DVec2>>> = mesh
            .faces
            .iter()
            .map(|f| {
                f.vertices
                    .iter()
                    .map(|&v| {
                        let p = mesh.vertices[v as usize];
                        Some(glam::DVec2::new(p.x + 0.5, p.y + 0.5))
                    })
                    .collect()
            })
            .collect();
        mesh.uv_maps.insert("Texture".into(), corners);
        item.mesh = mesh.into();
        let meshes = scene_meshes(&scene).unwrap();
        let sh = meshes[0].shader.as_ref().expect("the normal map compiles");
        assert!(sh.is_valid() && sh.normal_map >= 0);
        assert_eq!(meshes[0].uvs.len(), meshes[0].triangles.len() * 3);
    }

    #[test]
    fn selection_set_groups_split_render_meshes() {
        // G-01: a group masked by selection set "Top" colours only the
        // polygons in that set, also once the cage is subdivided.
        use operandi_core::shader_tree::{NewLayer, NodeKind, TagMask, TagType, TextureSource};
        let mut scene = Scene::default();
        scene.new_mesh().unwrap();
        let item = scene.active_mut().unwrap();
        item.mesh = Mesh::box_mesh(DVec3::ZERO, DVec3::ONE, 1).unwrap().into();
        item.mesh
            .attributes
            .polygon_sets
            .insert("Top".into(), [0u32, 1].into_iter().collect());
        let tree = &mut scene.shader_tree;
        let group = tree.add(NewLayer::Group, Some(4)).unwrap();
        let mut g = tree.get(group).unwrap().clone();
        if let NodeKind::Group(m) = &mut g.kind {
            m.tag_type = TagType::SelectionSet;
            m.tag = TagMask::Name("Top".into());
        }
        tree.replace(g).unwrap();
        let tex = tree.add(NewLayer::Constant, Some(group)).unwrap();
        let mut t = tree.get(tex).unwrap().clone();
        if let NodeKind::Texture(x) = &mut t.kind {
            x.source = TextureSource::Constant {
                color: [1., 0., 0.],
                value: 0.,
            };
        }
        tree.replace(t).unwrap();
        let meshes = scene_meshes(&scene).unwrap();
        assert_eq!(meshes.len(), 2);
        let red = meshes.iter().find(|m| m.shader.is_some()).unwrap();
        assert_eq!(red.triangles.len(), 4);
        let base = red
            .shader
            .as_ref()
            .unwrap()
            .constant(Input::BaseColor)
            .unwrap();
        assert!((base[0] - 1.0).abs() < 1e-6 && base[1].abs() < 1e-6);
        // Subdivided (render level 2, 32 triangles a side): every piece of
        // the two set polygons stays red.
        use operandi_core::subdivision::{Toggle, toggle};
        let item = scene.active_mut().unwrap();
        let all: Vec<u32> = (0..item.mesh.faces.len() as u32).collect();
        item.mesh = toggle(&item.mesh, &all, Toggle::CatmullClark)
            .unwrap()
            .into();
        assert!(item.mesh.attributes.polygon_sets.contains_key("Top"));
        let meshes = scene_meshes(&scene).unwrap();
        let red = meshes.iter().find(|m| m.shader.is_some()).unwrap();
        assert_eq!(red.triangles.len(), 2 * 32);
    }

    #[test]
    fn image_adjustments_compile_to_channel_gamma_and_filters() {
        use operandi_core::shader_tree::{
            Filtering, NewLayer, NodeKind, Swizzle, TextureEffect, TextureSource,
        };
        let mut scene = Scene::default();
        scene.new_mesh().unwrap();
        let item = scene.active_mut().unwrap();
        item.mesh = Mesh::box_mesh(DVec3::ZERO, DVec3::ONE, 1).unwrap().into();
        scene.images.push(operandi_core::backdrop::SceneImage {
            id: 7,
            name: "grid".into(),
            path: "/tmp/grid.png".into(),
            width: 4,
            height: 4,
        });
        // Two layers read the same picture with different filtering.
        for (filter, effect) in [
            (Filtering::Nearest, TextureEffect::DiffuseColor),
            (Filtering::Bicubic, TextureEffect::Roughness),
        ] {
            let tex = scene.shader_tree.add(NewLayer::ImageMap, Some(4)).unwrap();
            let mut t = scene.shader_tree.get(tex).unwrap().clone();
            if let NodeKind::Texture(x) = &mut t.kind {
                x.effect = effect;
                if let TextureSource::ImageMap { image, settings } = &mut x.source {
                    *image = Some(7);
                    settings.filtering = filter;
                    settings.swizzle = Swizzle::Green;
                    settings.gamma = 2.2;
                }
            }
            scene.shader_tree.replace(t).unwrap();
        }
        let meshes = scene_meshes(&scene).unwrap();
        let sh = meshes[0].shader.as_ref().unwrap();
        assert!(sh.is_valid());
        assert_eq!(sh.images, vec!["/tmp/grid.png".to_owned(); 2]);
        let mut filters = sh.image_filters.clone();
        filters.sort();
        assert_eq!(filters, vec![0, 2]);
        assert!(
            sh.ops
                .iter()
                .any(|o| o.op == ShaderOp::CHANNEL && o.mode == 1)
        );
        assert!(
            sh.ops
                .iter()
                .any(|o| o.op == ShaderOp::GAMMA && (o.value[0] - 1. / 2.2).abs() < 1e-6)
        );
    }

    /// The see-through part and the new specular reach the compiled surface.
    #[test]
    fn transparency_compiles_to_a_mix_with_its_own_nodes() {
        use operandi_core::shader_tree::{NodeKind, ShaderTree};
        let surface = |f: &dyn Fn(&mut operandi_core::shader_tree::MaterialChannels)| {
            let mut tree = ShaderTree::default();
            let mut base = tree.get(4).unwrap().clone();
            if let NodeKind::Material(m) = &mut base.kind {
                f(m);
            }
            tree.replace(base).unwrap();
            let p = tree.evaluate(&calibration_ctx()).principled();
            RenderShader::compile(&p, &Scene::default())
        };
        let sh = surface(&|_| {});
        assert!(sh.is_valid());
        assert_eq!(sh.transparency_mode, 0);
        assert_eq!(sh.constant(Input::Ior), Some([1.5; 3]));
        assert_eq!(sh.constant(Input::SpecularIorLevel), Some([0.5; 3]));
        assert_eq!(sh.constant(Input::TransmissionWeight), None);
        let sh = surface(&|m| {
            m.transparent_amount = 0.5;
            m.transparent_color = [0.2, 0.4, 0.6];
            m.refractive_index = 1.5;
            m.refraction_roughness = 0.3;
        });
        assert!(sh.is_valid());
        assert_eq!(sh.transparency_mode, 2);
        let value = |i: i32| sh.ops[i as usize].value;
        assert_eq!(value(sh.transparency_amount), [0.5; 3]);
        // Render fix F4: a solid at Absorption Distance 0 passes the
        // square root at each crossing.
        assert_eq!(
            value(sh.transparency_color),
            [0.2f32, 0.4, 0.6].map(|v| (v as f64).sqrt() as f32)
        );
        assert_eq!(value(sh.refraction_ior), [1.5; 3]);
        assert_eq!(value(sh.refraction_roughness), [0.3; 3]);
        assert_eq!(sh.constant(Input::TransmissionWeight), None);
        let sh = surface(&|m| m.transparent_amount = 1.0);
        assert_eq!(sh.transparency_mode, 1);
        assert_eq!(sh.refraction_ior, -1);
        let mut broken = sh.clone();
        broken.transparency_color = -1;
        assert!(!broken.is_valid());
    }

    fn calibration_ctx() -> Context<'static> {
        Context {
            item: 1,
            ancestors: &[],
            material: "Default",
            part: None,
            sets: &[],
            locators: &[],
        }
    }

    #[test]
    fn scene_sdfs_places_a_mandelbulb_in_world_space() {
        let mut scene = Scene::default();
        let id = scene.add_mandelbulb(None).unwrap();
        let item = scene.item_mut(id).unwrap();
        item.transform.translation = DVec3::new(3.0, 0.0, 0.0);
        item.transform.scale = DVec3::splat(2.0);
        let sdfs = scene_sdfs(&scene);
        assert_eq!(sdfs.len(), 1);
        let sdf = &sdfs[0];
        assert_eq!(sdf.program, 0);
        assert_eq!(sdf.power, 8.0);
        assert_eq!(sdf.iterations, 10);
        assert_eq!(sdf.max_steps, 128);
        assert_eq!(sdf.step_scale, 0.9);
        assert_eq!(sdf.center, [3.0, 0.0, 0.0]);
        assert_eq!(sdf.scale, 2.0, "base scale 1 times the item scale 2");
        assert_eq!(sdf.bounds_min, [0.0, -3.0, -3.0]);
        assert_eq!(sdf.bounds_max, [6.0, 3.0, 3.0]);
        assert_eq!(sdf.placement_problem, None);
        sdf.validate().unwrap();
    }

    #[test]
    fn scene_sdfs_scales_bounds_epsilon_and_reach_by_the_field_scale() {
        // `sdf.scale` inside the item: the march box, stop distance and
        // longest march are world values, so they take the same factor
        // as `scale` itself (field scale 2 times item scale 3).
        let mut scene = Scene::default();
        let id = scene.add_mandelbulb(None).unwrap();
        let item = scene.item_mut(id).unwrap();
        item.transform.scale = DVec3::splat(3.0);
        item.sdf.as_mut().unwrap().scale = 2.0;
        let sdf = &scene_sdfs(&scene)[0];
        assert_eq!(sdf.scale, 6.0);
        assert_eq!(sdf.bounds_min, [-9.0; 3]);
        assert_eq!(sdf.bounds_max, [9.0; 3]);
        assert_eq!(sdf.epsilon, 0.001 * 6.0);
        assert_eq!(sdf.max_distance, 100.0 * 6.0);
        sdf.validate().unwrap();
    }

    #[test]
    fn scene_sdfs_scale_contract_matrix() {
        // SDF-SC-0: Field Scale only (grow and shrink), uniform Item Scale
        // only, both multiplied, and refused placements. Every case uses one
        // shared placement definition, so center, world bounds, epsilon and
        // max distance all agree with the effective field scale.
        let mut scene = Scene::default();
        let id = scene.add_mandelbulb(None).unwrap();
        scene.item_mut(id).unwrap().transform.translation = DVec3::new(3.0, 0.0, 0.0);
        let mut check = |sdf_scale: f64, item_scale: f64| {
            let item = scene.item_mut(id).unwrap();
            item.transform.scale = DVec3::splat(item_scale);
            item.sdf.as_mut().unwrap().scale = sdf_scale;
            let sdf = scene_sdfs(&scene).remove(0);
            sdf.validate().unwrap();
            let f = sdf_scale * item_scale;
            assert_eq!(sdf.center, [3.0, 0.0, 0.0]);
            assert_eq!(sdf.scale, f);
            assert_eq!(sdf.bounds_min, [3.0 - 1.5 * f, -1.5 * f, -1.5 * f]);
            assert_eq!(sdf.bounds_max, [3.0 + 1.5 * f, 1.5 * f, 1.5 * f]);
            assert_eq!(sdf.epsilon, 0.001 * f);
            assert_eq!(sdf.max_distance, 100.0 * f);
            assert_eq!(sdf.placement_problem, None);
        };
        check(1.0, 1.0);
        check(2.0, 1.0); // Field Scale grow
        check(0.5, 1.0); // Field Scale shrink
        check(1.0, 3.0); // Item Transform uniform scale
        check(2.0, 3.0); // both: 2 x 3 = 6

        let cases: [(&str, DVec3, DVec3); 4] = [
            ("rotation", DVec3::new(0.0, 0.5, 0.0), DVec3::ONE),
            ("non-uniform", DVec3::ZERO, DVec3::new(1.0, 2.0, 1.0)),
            ("zero or negative", DVec3::ZERO, DVec3::ZERO),
            ("zero or negative", DVec3::ZERO, DVec3::splat(-1.0)),
        ];
        for (want, rotation, scale) in cases {
            let item = scene.item_mut(id).unwrap();
            item.transform.scale = scale;
            item.transform.rotation = rotation;
            item.sdf.as_mut().unwrap().scale = 1.0;
            let sdf = scene_sdfs(&scene).remove(0);
            sdf.validate().unwrap();
            let why = sdf.placement_problem.as_deref().expect("refused");
            assert!(why.contains(want), "{why} should contain {want}");
        }
    }

    #[test]
    fn scene_sdfs_refuses_a_non_finite_field_scale_product_cleanly() {
        let mut scene = Scene::default();
        let id = scene.add_mandelbulb(None).unwrap();
        let item = scene.item_mut(id).unwrap();
        item.transform.scale = DVec3::splat(1e200);
        item.sdf.as_mut().unwrap().scale = 1e200;
        let sdf = scene_sdfs(&scene).remove(0);
        sdf.validate().unwrap();
        assert!(sdf.scale.is_finite() && sdf.scale > 0.0);
        assert!(sdf.bounds_min.iter().all(|v| v.is_finite()));
        assert!(sdf.bounds_max.iter().all(|v| v.is_finite()));
        assert!(sdf.epsilon.is_finite() && sdf.max_distance.is_finite());
        assert!(
            sdf.placement_problem
                .as_deref()
                .is_some_and(|why| why.contains("not a finite positive")),
            "{:?}",
            sdf.placement_problem
        );
    }

    #[test]
    fn render_sdf_validation_refuses_non_finite_common_fields() {
        let mut scene = Scene::default();
        scene.add_mandelbulb(None).unwrap();
        let sdf = scene_sdfs(&scene).remove(0);
        let mut bad = sdf.clone();
        bad.scale = f64::INFINITY;
        assert!(bad.validate().is_err());
        let mut bad = sdf.clone();
        bad.bounds_max = [1.5, f64::INFINITY, 1.5];
        assert!(bad.validate().is_err());
        let mut bad = sdf.clone();
        bad.center = [f64::NAN, 0.0, 0.0];
        assert!(bad.validate().is_err());
        let mut bad = sdf.clone();
        bad.epsilon = f64::INFINITY;
        assert!(bad.validate().is_err());
        let mut bad = sdf.clone();
        bad.max_distance = f64::INFINITY;
        assert!(bad.validate().is_err());
        let mut bad = sdf.clone();
        bad.power = f64::INFINITY;
        assert!(bad.validate().is_err());
    }

    #[test]
    fn final_settings_carries_the_scene_sdfs() {
        // A final render dropped every SDF surface: `final_settings`
        // never filled `sdfs`, so only the Preview (which sets it in
        // `Request::settings`) could draw a field.
        let mut scene = Scene::default();
        scene.add_mandelbulb(None).unwrap();
        let outputs = scene.shading_tree().render_outputs();
        let settings = final_settings(
            &scene,
            8,
            8,
            View::perspective(
                DVec3::new(0.0, 0.0, 5.0),
                DVec3::X,
                DVec3::Y,
                -DVec3::Z,
                0.5,
            ),
            &outputs,
        );
        assert_eq!(settings.sdfs.len(), 1);
        assert_eq!(settings.sdfs[0].program, 0);
    }

    #[test]
    fn scene_sdfs_carries_the_material_tag() {
        let mut scene = Scene::default();
        let id = scene.add_mandelbulb(None).unwrap();
        // The empty tag is the scene's Default material.
        assert_eq!(scene_sdfs(&scene)[0].material, "");
        scene.item_mut(id).unwrap().sdf.as_mut().unwrap().material = "Wax".into();
        assert_eq!(scene_sdfs(&scene)[0].material, "Wax");
    }

    #[test]
    fn scene_sdfs_reports_a_transform_it_cannot_represent() {
        let mut scene = Scene::default();
        let id = scene.add_mandelbulb(None).unwrap();
        scene.item_mut(id).unwrap().transform.rotation.y = 0.5;
        let sdf = &scene_sdfs(&scene)[0];
        assert!(
            sdf.placement_problem
                .as_deref()
                .unwrap()
                .contains("rotation")
        );

        scene.item_mut(id).unwrap().transform.rotation = DVec3::ZERO;
        scene.item_mut(id).unwrap().transform.scale = DVec3::new(1.0, 2.0, 1.0);
        let sdf = &scene_sdfs(&scene)[0];
        assert!(
            sdf.placement_problem
                .as_deref()
                .unwrap()
                .contains("non-uniform")
        );
    }

    #[test]
    fn scene_sdfs_carries_the_receiver_light_set() {
        use operandi_core::camera_light::{LightKind, LightLinking, LinkMode};
        let mut scene = Scene::default();
        let id = scene.add_mandelbulb(None).unwrap();
        let group = scene.new_group(Some("Fractal"), &[id]).unwrap();
        let mut light = LightSettings::new(LightKind::Point);
        light.linking = Some(LightLinking {
            control: true,
            group: Some(group),
            mode: LinkMode::Include,
        });
        scene.add_light(light, Default::default()).unwrap();
        let sets = link_sets(&scene);
        let sdf = &scene_sdfs(&scene)[0];
        assert_eq!(sdf.light_set, sets.receiver[&id]);
        // The light's mask names the SDF's set, which is what the packet
        // turns back into an include list.
        let lamp = scene_lights(&scene)[0].light_membership.unwrap();
        assert_ne!(lamp & (1u64 << sdf.light_set), 0);
    }

    #[test]
    fn scene_sdfs_carries_the_menger_program_number() {
        let mut scene = Scene::default();
        scene.add_menger_sponge(None).unwrap();
        let sdf = &scene_sdfs(&scene)[0];
        assert_eq!(sdf.program, 1);
        assert_eq!(sdf.iterations, 5);
        // The item's fold period rides julia_c[0]; the classic 2 is default.
        assert_eq!(sdf.julia_c[0], 2.0);
        assert_eq!(sdf.placement_problem, None);
        sdf.validate().unwrap();
        let mut folded = sdf.clone();
        folded.julia_c[0] = 1.8;
        folded.validate().unwrap();
        folded.julia_c[0] = 1.5;
        assert_eq!(
            folded.validate().unwrap_err(),
            "foldOffset must be 1.6..2.4"
        );
    }

    #[test]
    fn scene_sdfs_carries_the_kleinian_rows() {
        let mut scene = Scene::default();
        scene.add_kleinian(None).unwrap();
        let sdf = &scene_sdfs(&scene)[0];
        assert_eq!(sdf.program, 11);
        assert_eq!(sdf.inversion_radius, 1.0);
        assert_eq!(sdf.similarity_scale, 2.0);
        assert_eq!(sdf.julia_c, [0.5, 0.5, 0.5, 0.0]);
        assert_eq!(sdf.min_radius, 0.01);
        sdf.validate().unwrap();
    }

    #[test]
    fn scene_sdfs_carries_the_apollonian_rows() {
        let mut scene = Scene::default();
        scene.add_apollonian(None).unwrap();
        let sdf = &scene_sdfs(&scene)[0];
        assert_eq!(sdf.program, 12);
        assert_eq!(sdf.inversion_radius, 1.0);
        assert_eq!(sdf.similarity_scale, 2.0);
        assert_eq!(sdf.julia_c, [1.0, 1.0, 1.0, 0.0]);
        assert_eq!(sdf.min_radius, 0.01);
        assert_eq!(sdf.bounds_min, [-2.0; 3]);
        sdf.validate().unwrap();
    }

    #[test]
    fn scene_sdfs_carries_the_koch_rows() {
        let mut scene = Scene::default();
        scene.add_koch(None).unwrap();
        let sdf = &scene_sdfs(&scene)[0];
        assert_eq!(sdf.program, 13);
        // The slab half-thickness rides julia_c[0].
        assert_eq!(sdf.julia_c[0], 0.2);
        assert_eq!(sdf.iterations, 12);
        assert_eq!(sdf.bounds_min, [-0.4, -0.4, -0.3]);
        assert_eq!(sdf.bounds_max, [0.4, 0.4, 0.3]);
        sdf.validate().unwrap();
        // A zero slab is refused.
        let bad = RenderSdf {
            julia_c: [0.0, 0.0, 0.0, 0.0],
            ..sdf.clone()
        };
        assert!(bad.validate().is_err());
    }

    #[test]
    fn scene_sdfs_carries_the_koch_surface_rows() {
        let mut scene = Scene::default();
        scene.add_koch_surface(None).unwrap();
        let sdf = &scene_sdfs(&scene)[0];
        assert_eq!(sdf.program, 15);
        // The shell's half-thickness rides julia_c[0].
        assert_eq!(sdf.julia_c[0], 0.05);
        assert_eq!(sdf.iterations, 12);
        assert_eq!(sdf.bounds_min, [-0.8; 3]);
        assert_eq!(sdf.bounds_max, [0.8; 3]);
        sdf.validate().unwrap();
        let bad = RenderSdf {
            julia_c: [0.0, 0.0, 0.0, 0.0],
            ..sdf.clone()
        };
        assert_eq!(
            bad.validate().unwrap_err(),
            "halfThickness must be greater than 0"
        );
        let bad = RenderSdf {
            program: 19,
            ..sdf.clone()
        };
        assert!(
            bad.validate()
                .unwrap_err()
                .contains("not a built-in SDF program")
        );
    }

    #[test]
    fn scene_sdfs_carries_the_periodic_surface_rows() {
        let mut scene = Scene::default();
        scene.add_periodic_surface(None).unwrap();
        let sdf = &scene_sdfs(&scene)[0];
        assert_eq!(sdf.program, 17);
        assert_eq!(sdf.surface, 0);
        // The frequency rides the power slot, the shell half-thickness
        // julia_c[0].
        assert_eq!(sdf.power, 2.0);
        assert_eq!(sdf.julia_c[0], 0.1);
        assert_eq!(sdf.step_scale, 0.5);
        assert_eq!(sdf.bounds_min, [-3.2; 3]);
        assert_eq!(sdf.bounds_max, [3.2; 3]);
        sdf.validate().unwrap();
        // The shell must have thickness; the frequency stays in range; the
        // surface kind is one of the three.
        let bad = RenderSdf {
            julia_c: [0.0, 0.0, 0.0, 0.0],
            ..sdf.clone()
        };
        assert_eq!(
            bad.validate().unwrap_err(),
            "halfThickness must be greater than 0"
        );
        let bad = RenderSdf {
            power: 0.1,
            ..sdf.clone()
        };
        assert!(bad.validate().unwrap_err().contains("frequency"));
        let bad = RenderSdf {
            surface: 3,
            ..sdf.clone()
        };
        assert!(bad.validate().unwrap_err().contains("surface"));
    }

    #[test]
    fn scene_sdfs_carries_the_planar_relief_rows() {
        let mut scene = Scene::default();
        scene.add_planar_relief(None).unwrap();
        let sdf = &scene_sdfs(&scene)[0];
        assert_eq!(sdf.program, 18);
        assert_eq!(sdf.planar_kind, 0);
        // The slab half-thickness rides julia_c[0]; the set's own rows are
        // iterations and the escape radius.
        assert_eq!(sdf.iterations, 32);
        assert_eq!(sdf.bailout, 2.0);
        assert_eq!(sdf.julia_c[0], 0.15);
        assert_eq!(sdf.step_scale, 0.5);
        assert_eq!(sdf.bounds_min, [-2.5, -2.0, -0.3]);
        assert_eq!(sdf.bounds_max, [1.5, 1.5, 0.3]);
        sdf.validate().unwrap();
        // The slab must have thickness; the set is one of the five; the
        // escape radius stays positive.
        let bad = RenderSdf {
            julia_c: [0.0, 0.0, 0.0, 0.0],
            ..sdf.clone()
        };
        assert_eq!(
            bad.validate().unwrap_err(),
            "halfThickness must be greater than 0"
        );
        let bad = RenderSdf {
            planar_kind: 5,
            ..sdf.clone()
        };
        assert!(bad.validate().unwrap_err().contains("planarKind"));
        let bad = RenderSdf {
            bailout: 0.0,
            ..sdf.clone()
        };
        assert!(bad.validate().unwrap_err().contains("bailout"));
    }

    #[test]
    fn scene_sdfs_carries_the_bicomplex_julia_rows() {
        let mut scene = Scene::default();
        scene.add_bicomplex_julia(None).unwrap();
        let sdf = &scene_sdfs(&scene)[0];
        assert_eq!(sdf.program, 16);
        assert_eq!(sdf.julia_c, [0.0, 0.4, 0.0, 0.0]);
        // The slice rides the Fixed Radius slot, which program 16 leaves free.
        assert_eq!(sdf.fixed_radius, 0.1);
        assert_eq!(sdf.iterations, 12);
        assert_eq!(sdf.step_scale, 0.6);
        assert_eq!(sdf.bounds_min, [-2.0; 3]);
        assert_eq!(sdf.bounds_max, [2.0; 3]);
        sdf.validate().unwrap();
        let bad = RenderSdf {
            fixed_radius: f64::NAN,
            ..sdf.clone()
        };
        assert_eq!(bad.validate().unwrap_err(), "sliceW must be finite");
        let bad = RenderSdf {
            julia_c: [0.0, f64::NAN, 0.0, 0.0],
            ..sdf.clone()
        };
        assert!(bad.validate().unwrap_err().contains("juliaC"));
    }

    #[test]
    fn scene_sdfs_carries_the_polyhedral_rows() {
        let mut scene = Scene::default();
        scene.add_polyhedral(None).unwrap();
        let sdf = &scene_sdfs(&scene)[0];
        assert_eq!(sdf.program, 14);
        assert_eq!(sdf.polyhedron, 0);
        assert_eq!(sdf.fold_scale, 2.0);
        assert_eq!(&sdf.julia_c[..3], &[-1.8, -0.9, 0.0]);
        assert_eq!(sdf.iterations, 10);
        assert_eq!(sdf.bounds_min, [-2.0; 3]);
        sdf.validate().unwrap();
        let bad = RenderSdf {
            polyhedron: 4,
            ..sdf.clone()
        };
        assert_eq!(bad.validate().unwrap_err(), "polyhedron must be 0..3");
        let bad = RenderSdf {
            fold_scale: 1.0,
            ..sdf.clone()
        };
        assert!(bad.validate().unwrap_err().contains("foldScale"));
    }

    #[test]
    fn scene_sdfs_carries_the_julia_and_mandelbox_rows() {
        let mut scene = Scene::default();
        let julia = scene.add_julia(None).unwrap();
        let mandelbox = scene.add_mandelbox(None).unwrap();
        scene.add_quaternion(None).unwrap();
        let sdfs = scene_sdfs(&scene);
        let j = sdfs.iter().find(|s| s.name == "Julia").unwrap();
        assert_eq!(j.program, 2);
        assert_eq!(j.julia_c, [-0.2, 0.6, 0.2, 0.2]);
        j.validate().unwrap();
        let b = sdfs.iter().find(|s| s.name == "Mandelbox").unwrap();
        assert_eq!(b.program, 3);
        assert_eq!(
            (b.fold_scale, b.min_radius, b.fixed_radius),
            (-1.5, 0.5, 1.0)
        );
        b.validate().unwrap();
        let q = sdfs.iter().find(|s| s.name == "Quaternion").unwrap();
        assert_eq!(q.program, 4);
        assert_eq!(q.power, 2.0);
        assert_eq!(q.julia_c[3], 0.0);
        q.validate().unwrap();
        assert_ne!(julia, mandelbox);
    }

    #[test]
    fn render_sdf_validation_names_the_out_of_range_row() {
        let sdf = RenderSdf {
            program: 0,
            light_set: 0,
            power: 8.0,
            iterations: 10,
            center: [0.0; 3],
            scale: 1.0,
            bounds_min: [-1.5; 3],
            bounds_max: [1.5; 3],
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
        };
        sdf.validate().unwrap();
        let mut bad = sdf.clone();
        bad.iterations = 65;
        assert_eq!(bad.validate().unwrap_err(), "iterations must be 1..64");
        let mut bad = sdf.clone();
        bad.step_scale = 0.05;
        assert_eq!(bad.validate().unwrap_err(), "stepScale must be 0.1..1");
        let mut bad = sdf.clone();
        bad.bounds_max = [-2.0, 1.5, 1.5];
        assert!(bad.validate().unwrap_err().contains("boundsMin"));
        let mut bad = sdf.clone();
        bad.program = 4;
        bad.power = 2.5;
        assert!(bad.validate().unwrap_err().contains("Quaternion"));
        let mut bad = sdf.clone();
        bad.program = 11;
        bad.inversion_radius = 0.0;
        assert!(bad.validate().unwrap_err().contains("inversionRadius"));
        let mut bad = sdf.clone();
        bad.program = 11;
        bad.similarity_scale = 0.0;
        assert!(bad.validate().unwrap_err().contains("similarityScale"));
        let mut bad = sdf.clone();
        bad.program = 11;
        bad.min_radius = 0.0;
        assert!(bad.validate().unwrap_err().contains("minRadius"));
        let mut good = sdf.clone();
        good.program = 10;
        assert!(good.validate().is_ok());
        let mut good = sdf.clone();
        good.program = 14;
        good.fold_scale = 2.0;
        assert!(good.validate().is_ok());
        let mut bad = sdf.clone();
        bad.program = 14;
        bad.polyhedron = 4;
        assert_eq!(bad.validate().unwrap_err(), "polyhedron must be 0..3");
        let mut bad = sdf.clone();
        bad.program = 14;
        bad.fold_scale = 1.0;
        assert!(bad.validate().unwrap_err().contains("foldScale"));
        let mut good = sdf.clone();
        good.program = 15;
        good.julia_c[0] = 0.05;
        assert!(good.validate().is_ok());
        let mut good = sdf.clone();
        good.program = 16;
        good.julia_c = [0.0, 0.4, 0.0, 0.0];
        good.fixed_radius = 0.1;
        assert!(good.validate().is_ok());
        let mut good = sdf.clone();
        good.program = 17;
        good.power = 2.0;
        good.julia_c[0] = 0.1;
        assert!(good.validate().is_ok());
        let mut good = sdf.clone();
        good.program = 18;
        good.julia_c[0] = 0.15;
        assert!(good.validate().is_ok());
        let mut bad = sdf.clone();
        bad.program = 19;
        assert!(
            bad.validate()
                .unwrap_err()
                .contains("not a built-in SDF program")
        );
    }
}

#[cfg(test)]
mod environment_tests;

#[cfg(test)]
mod vertex_map_tests;

#[cfg(test)]
mod material_extras_tests;

#[cfg(test)]
mod caustics_tests;

#[cfg(test)]
mod materialx_graph_tests;

#[cfg(test)]
mod node_editing_tests;

#[cfg(test)]
mod node_graph_tests;

#[cfg(test)]
mod openpbr_tests;

#[cfg(test)]
mod osl_render_tests;

#[cfg(test)]
mod patch_render_tests;

#[cfg(test)]
mod replica_render_tests;
