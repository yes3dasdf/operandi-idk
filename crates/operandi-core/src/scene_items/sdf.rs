//! Procedural SDF items (TET-SDF): a procedural surface, not a mesh.
//!
//! tetopath renders an SDF item as an `OslSdf` and raymarches it from one of
//! its built-in distance estimators (program 0 the Mandelbulb, 1 the Menger
//! sponge, 2 the quaternion Julia set, 3 the Mandelbox, 4 the quaternion
//! Mandelbrot, 5 the Sierpinski tetrahedron, 6 the Mandelbulb Julia, 7 the
//! Burning Ship, 8 the Mandelbar, 9 the Celtic, 10 the bicomplex Mandelbrot
//! and 11 the Kleinian limit set). The item transform places it
//! (position and uniform scale); the shape rows mirror tetopath's `PlanSdf`
//! defaults so the same
//! values render the same shape in both directions.
//!
//! Rotation and non-uniform scale cannot be represented by these isotropic
//! fields. The render adapter reports them instead of silently rendering a
//! different shape; this module keeps the values honest, and the item's
//! construction does not pretend otherwise.

use crate::Result;
use crate::scene::{Item, Scene, Transform};
use glam::DVec3;
use serde::{Deserialize, Serialize};

/// The Mandelbulb item's name and Add Item entry.
pub const MANDELBULB_NAME: &str = "Mandelbulb";
/// The Menger sponge item's name and Add Item entry.
pub const MENGER_NAME: &str = "Menger Sponge";
/// The quaternion Julia item's name and Add Item entry.
pub const JULIA_NAME: &str = "Julia";
/// The Mandelbox item's name and Add Item entry.
pub const MANDELBOX_NAME: &str = "Mandelbox";
/// The quaternion Mandelbrot item's name and Add Item entry.
pub const QUATERNION_NAME: &str = "Quaternion";
/// The Sierpinski tetrahedron item's name and Add Item entry.
pub const SIERPINSKI_NAME: &str = "Sierpinski";
/// The triplex Julia item's name and Add Item entry.
pub const BULB_JULIA_NAME: &str = "Mandelbulb Julia";
/// The triplex Burning Ship item's name and Add Item entry.
pub const BURNING_SHIP_NAME: &str = "Burning Ship";
/// The triplex Mandelbar item's name and Add Item entry.
pub const MANDELBAR_NAME: &str = "Mandelbar";
/// The triplex Celtic item's name and Add Item entry.
pub const CELTIC_NAME: &str = "Celtic";
/// The bicomplex Mandelbrot item's name and Add Item entry.
pub const BICOMPLEX_NAME: &str = "Bicomplex";
/// The Kleinian limit set item's name and Add Item entry.
pub const KLEINIAN_NAME: &str = "Kleinian";

/// The built-in distance estimators tetopath offers. A new program is a
/// renderer-side addition first.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub enum SdfProgram {
    #[default]
    Mandelbulb,
    MengerSponge,
    /// Quaternion Julia set (`julia_c`, power 2..8).
    Julia,
    /// Mandelbox (box fold, sphere fold, scale).
    Mandelbox,
    /// Quaternion Mandelbrot: c is the point, `julia_c[3]` is the w slice.
    Quaternion,
    /// Sierpinski tetrahedron: tetrahedral mirror fold plus a scale-2 step.
    Sierpinski,
    /// Triplex (Mandelbulb) Julia set: the Mandelbulb step with a fixed
    /// `julia_c` instead of the query point.
    BulbJulia,
    /// Triplex Burning Ship: component-wise absolute value before the
    /// triplex step, c is the point.
    BurningShip,
    /// Triplex Mandelbar (Tricorn): conjugate y and z before the step,
    /// c is the point.
    Mandelbar,
    /// Triplex Celtic: absolute value of the power's x component,
    /// c is the point.
    Celtic,
    /// Bicomplex Mandelbrot: the square in the bicomplex algebra, with
    /// `julia_c[3]` as the fixed second-imaginary slice.
    Bicomplex,
    /// Kleinian limit set: abs fold, sphere inversion, then a similarity
    /// (`inversion_radius`, `similarity_scale`, offset in `julia_c.xyz`).
    Kleinian,
}

/// The quaternion step variant on the Julia (2) and Quaternion (4) programs.
/// The standard step keeps every earlier scene's shape.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub enum SdfVariant {
    #[default]
    Standard,
    /// Conjugate before the power (the Tricorn/Mandelbar step).
    Conjugate,
    /// Component-wise absolute value before the power (a Burning Ship
    /// flavour).
    Abs,
    /// Absolute value of the product's real part (Celtic).
    Celtic,
}

impl SdfVariant {
    /// tetopath's `meta2.x` value.
    pub fn tetopath_number(self) -> u32 {
        match self {
            SdfVariant::Standard => 0,
            SdfVariant::Conjugate => 1,
            SdfVariant::Abs => 2,
            SdfVariant::Celtic => 3,
        }
    }

    pub fn label(self) -> &'static str {
        match self {
            SdfVariant::Standard => "Standard",
            SdfVariant::Conjugate => "Conjugate",
            SdfVariant::Abs => "Abs",
            SdfVariant::Celtic => "Celtic",
        }
    }

    /// Every variant, in the choice row's order.
    pub const ALL: [SdfVariant; 4] = [
        SdfVariant::Standard,
        SdfVariant::Conjugate,
        SdfVariant::Abs,
        SdfVariant::Celtic,
    ];
}

/// One row the SDF tab can show and `SdfEdit` can set. A program lists the
/// rows it uses, so the panel, validation and channels cannot drift.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SdfRow {
    Power,
    Iterations,
    Bailout,
    /// The quaternion step variant.
    Variant,
    JuliaC,
    /// The quaternion Mandelbrot's w slice (`julia_c[3]`).
    SliceW,
    FoldScale,
    MinRadius,
    FixedRadius,
    /// Mandelbox box-fold limit.
    BoxLimit,
    /// Mandelbox per-iteration rotation on/off.
    Rotate,
    /// Mandelbox rotation axis.
    RotationAxis,
    /// Mandelbox rotation angle in degrees.
    RotationAngle,
    /// Kleinian sphere-inversion radius.
    InversionRadius,
    /// Kleinian similarity scale.
    SimilarityScale,
    /// Kleinian translation offset (`julia_c.xyz`).
    Offset,
    Epsilon,
    MaxSteps,
    MaxDistance,
    /// March step as a fraction of the distance estimate (0.1..=1).
    StepScale,
    Scale,
    BoundsMin,
    BoundsMax,
    /// The material tag the surface renders with; on every program, because
    /// a surface needs a material whatever its shape.
    Material,
}

impl SdfRow {
    pub fn label(self) -> &'static str {
        match self {
            SdfRow::Power => "Power",
            SdfRow::Iterations => "Iterations",
            SdfRow::Bailout => "Bailout",
            SdfRow::Variant => "Variant",
            SdfRow::JuliaC => "Julia C",
            SdfRow::SliceW => "Slice W",
            SdfRow::FoldScale => "Fold Scale",
            SdfRow::MinRadius => "Min Radius",
            SdfRow::FixedRadius => "Fixed Radius",
            SdfRow::BoxLimit => "Box Limit",
            SdfRow::Rotate => "Rotate",
            SdfRow::RotationAxis => "Rotation Axis",
            SdfRow::RotationAngle => "Rotation Angle",
            SdfRow::InversionRadius => "Inversion Radius",
            SdfRow::SimilarityScale => "Similarity Scale",
            SdfRow::Offset => "Offset",
            SdfRow::Epsilon => "Epsilon",
            SdfRow::MaxSteps => "Max Steps",
            SdfRow::MaxDistance => "Max Distance",
            SdfRow::StepScale => "Step Scale",
            SdfRow::Scale => "Scale",
            SdfRow::BoundsMin => "Bounds Min",
            SdfRow::BoundsMax => "Bounds Max",
            SdfRow::Material => "Material",
        }
    }
}

impl SdfProgram {
    /// tetopath's program number for `.mrx` (`PlanSdf.program`).
    pub fn number(self) -> u32 {
        match self {
            SdfProgram::Mandelbulb => 0,
            SdfProgram::MengerSponge => 1,
            SdfProgram::Julia => 2,
            SdfProgram::Mandelbox => 3,
            SdfProgram::Quaternion => 4,
            SdfProgram::Sierpinski => 5,
            SdfProgram::BulbJulia => 6,
            SdfProgram::BurningShip => 7,
            SdfProgram::Mandelbar => 8,
            SdfProgram::Celtic => 9,
            SdfProgram::Bicomplex => 10,
            SdfProgram::Kleinian => 11,
        }
    }

    /// The Add Item label and the Properties tab name.
    pub fn label(self) -> &'static str {
        match self {
            SdfProgram::Mandelbulb => MANDELBULB_NAME,
            SdfProgram::MengerSponge => MENGER_NAME,
            SdfProgram::Julia => JULIA_NAME,
            SdfProgram::Mandelbox => MANDELBOX_NAME,
            SdfProgram::Quaternion => QUATERNION_NAME,
            SdfProgram::Sierpinski => SIERPINSKI_NAME,
            SdfProgram::BulbJulia => BULB_JULIA_NAME,
            SdfProgram::BurningShip => BURNING_SHIP_NAME,
            SdfProgram::Mandelbar => MANDELBAR_NAME,
            SdfProgram::Celtic => CELTIC_NAME,
            SdfProgram::Bicomplex => BICOMPLEX_NAME,
            SdfProgram::Kleinian => KLEINIAN_NAME,
        }
    }

    /// The rows this program actually uses, in panel order.
    pub fn rows(self) -> &'static [SdfRow] {
        match self {
            SdfProgram::Mandelbulb => &[
                SdfRow::Power,
                SdfRow::Iterations,
                SdfRow::Bailout,
                SdfRow::Epsilon,
                SdfRow::MaxSteps,
                SdfRow::MaxDistance,
                SdfRow::StepScale,
                SdfRow::Scale,
                SdfRow::BoundsMin,
                SdfRow::BoundsMax,
                SdfRow::Material,
            ],
            SdfProgram::MengerSponge => &[
                SdfRow::Iterations,
                SdfRow::Epsilon,
                SdfRow::MaxSteps,
                SdfRow::MaxDistance,
                SdfRow::StepScale,
                SdfRow::Scale,
                SdfRow::BoundsMin,
                SdfRow::BoundsMax,
                SdfRow::Material,
            ],
            SdfProgram::Julia => &[
                SdfRow::Power,
                SdfRow::Iterations,
                SdfRow::Bailout,
                SdfRow::Variant,
                SdfRow::JuliaC,
                SdfRow::Epsilon,
                SdfRow::MaxSteps,
                SdfRow::MaxDistance,
                SdfRow::StepScale,
                SdfRow::Scale,
                SdfRow::BoundsMin,
                SdfRow::BoundsMax,
                SdfRow::Material,
            ],
            SdfProgram::Mandelbox => &[
                SdfRow::Iterations,
                SdfRow::FoldScale,
                SdfRow::MinRadius,
                SdfRow::FixedRadius,
                SdfRow::BoxLimit,
                SdfRow::Rotate,
                SdfRow::RotationAxis,
                SdfRow::RotationAngle,
                SdfRow::Epsilon,
                SdfRow::MaxSteps,
                SdfRow::MaxDistance,
                SdfRow::StepScale,
                SdfRow::Scale,
                SdfRow::BoundsMin,
                SdfRow::BoundsMax,
                SdfRow::Material,
            ],
            SdfProgram::Quaternion => &[
                SdfRow::Power,
                SdfRow::Iterations,
                SdfRow::Bailout,
                SdfRow::Variant,
                SdfRow::SliceW,
                SdfRow::Epsilon,
                SdfRow::MaxSteps,
                SdfRow::MaxDistance,
                SdfRow::StepScale,
                SdfRow::Scale,
                SdfRow::BoundsMin,
                SdfRow::BoundsMax,
                SdfRow::Material,
            ],
            SdfProgram::Sierpinski => &[
                SdfRow::Iterations,
                SdfRow::Epsilon,
                SdfRow::MaxSteps,
                SdfRow::MaxDistance,
                SdfRow::StepScale,
                SdfRow::Scale,
                SdfRow::BoundsMin,
                SdfRow::BoundsMax,
                SdfRow::Material,
            ],
            SdfProgram::BulbJulia => &[
                SdfRow::Power,
                SdfRow::Iterations,
                SdfRow::Bailout,
                SdfRow::JuliaC,
                SdfRow::Epsilon,
                SdfRow::MaxSteps,
                SdfRow::MaxDistance,
                SdfRow::StepScale,
                SdfRow::Scale,
                SdfRow::BoundsMin,
                SdfRow::BoundsMax,
                SdfRow::Material,
            ],
            SdfProgram::BurningShip | SdfProgram::Mandelbar | SdfProgram::Celtic => &[
                SdfRow::Power,
                SdfRow::Iterations,
                SdfRow::Bailout,
                SdfRow::Epsilon,
                SdfRow::MaxSteps,
                SdfRow::MaxDistance,
                SdfRow::StepScale,
                SdfRow::Scale,
                SdfRow::BoundsMin,
                SdfRow::BoundsMax,
                SdfRow::Material,
            ],
            SdfProgram::Bicomplex => &[
                SdfRow::Iterations,
                SdfRow::Bailout,
                SdfRow::SliceW,
                SdfRow::Epsilon,
                SdfRow::MaxSteps,
                SdfRow::MaxDistance,
                SdfRow::StepScale,
                SdfRow::Scale,
                SdfRow::BoundsMin,
                SdfRow::BoundsMax,
                SdfRow::Material,
            ],
            SdfProgram::Kleinian => &[
                SdfRow::Iterations,
                SdfRow::InversionRadius,
                SdfRow::SimilarityScale,
                SdfRow::Offset,
                SdfRow::MinRadius,
                SdfRow::Epsilon,
                SdfRow::MaxSteps,
                SdfRow::MaxDistance,
                SdfRow::StepScale,
                SdfRow::Scale,
                SdfRow::BoundsMin,
                SdfRow::BoundsMax,
                SdfRow::Material,
            ],
        }
    }

    pub fn uses(self, row: SdfRow) -> bool {
        self.rows().contains(&row)
    }
}

/// One SDF item's shape parameters, with tetopath's `PlanSdf` defaults.
///
/// `scale` is the world size of the field before the item's uniform scale;
/// the packet multiplies the two. Bounds are in scene space and are scaled
/// around the item's position with the field. Each program's row table
/// (`SdfProgram::rows`) says which of these it uses; the rest stay at their
/// defaults and are refused as edits.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct SdfItem {
    #[serde(default)]
    pub program: SdfProgram,
    /// Mandelbulb exponent; 8 is the classic bulb. The Julia program uses
    /// the same row as its integer power, 2..8.
    pub power: f64,
    /// Distance-estimator iterations (Mandelbulb steps; Menger fold depth),
    /// 1..=64.
    pub iterations: u32,
    /// Escape radius for the programs with an escape test, > 0.
    pub bailout: f64,
    /// March stop distance, > 0.
    pub epsilon: f64,
    /// Most march steps, 1..=4096.
    pub max_steps: u32,
    /// Longest march, > 0.
    pub max_distance: f64,
    /// March step as a fraction of the distance estimate, 0.1..=1. Lower is
    /// safer where the estimate is not an exact bound, at the cost of more
    /// steps; 0.9 is tetopath's historical step.
    #[serde(default = "default_step_scale")]
    pub step_scale: f64,
    /// World size of the field, > 0.
    pub scale: f64,
    pub bounds_min: [f64; 3],
    pub bounds_max: [f64; 3],
    /// Julia constant (x, y, z, w): the quaternion constant for the Julia
    /// program, the triplex c for Mandelbulb Julia, the w slice for the
    /// quaternion and bicomplex programs, and the translation offset (xyz)
    /// for the Kleinian program.
    #[serde(default = "default_julia_c")]
    pub julia_c: [f64; 4],
    /// Mandelbox box-fold scale; at least 1 in magnitude.
    #[serde(default = "default_fold_scale")]
    pub fold_scale: f64,
    /// Mandelbox sphere-fold inner radius, > 0.
    #[serde(default = "default_min_radius")]
    pub min_radius: f64,
    /// Mandelbox sphere-fold outer radius, greater than `min_radius`.
    #[serde(default = "default_fixed_radius")]
    pub fixed_radius: f64,
    /// Mandelbox box-fold limit, > 0. 1 is the classic box; a smaller limit
    /// folds tighter and looks more crystalline.
    #[serde(default = "default_box_limit")]
    pub box_limit: f64,
    /// Quaternion step variant (the Julia and Quaternion programs). Standard
    /// keeps every earlier scene's shape.
    #[serde(default)]
    pub variant: SdfVariant,
    /// Mandelbox: rotate z once per iteration, before the scale-and-offset
    /// step. Off by default, so an unset axis/angle stays inert.
    #[serde(default)]
    pub rotate: bool,
    /// Mandelbox rotation axis; any nonzero direction.
    #[serde(default = "default_rotation_axis")]
    pub rotation_axis: [f64; 3],
    /// Mandelbox rotation per iteration, in degrees.
    #[serde(default)]
    pub rotation_angle: f64,
    /// Kleinian sphere-inversion radius, > 0.
    #[serde(default = "default_inversion_radius")]
    pub inversion_radius: f64,
    /// Kleinian similarity scale, > 0.
    #[serde(default = "default_similarity_scale")]
    pub similarity_scale: f64,
    /// The material tag the surface renders with. Empty means the scene's
    /// `Default` material (the same rule a polygon tag follows). The render
    /// adapter links the tag's OSL program, so a fractal can be shaded like
    /// any other surface.
    #[serde(default)]
    pub material: String,
}

fn default_julia_c() -> [f64; 4] {
    [-0.2, 0.6, 0.2, 0.2]
}

fn default_fold_scale() -> f64 {
    -1.5
}

fn default_min_radius() -> f64 {
    0.5
}

fn default_fixed_radius() -> f64 {
    1.0
}

fn default_box_limit() -> f64 {
    1.0
}

fn default_rotation_axis() -> [f64; 3] {
    [0.0, 0.0, 1.0]
}

fn default_inversion_radius() -> f64 {
    1.0
}

fn default_similarity_scale() -> f64 {
    2.0
}

fn default_step_scale() -> f64 {
    0.9
}

impl SdfItem {
    /// An item of `program` with that program's defaults. The Menger sponge
    /// starts at fold depth 5 (the classic sponge look), the Julia set at
    /// power 2, and the Sierpinski tetrahedron at depth 12 with the slightly
    /// larger default box; the Mandelbulb keeps its 10 estimator steps. The
    /// escape-time families use power 2 (8 for the Mandelbulb Julia, whose
    /// classic constant is the default `julia_c`), depth 12, and the larger
    /// box their shapes fill.
    pub fn for_program(program: SdfProgram) -> Self {
        match program {
            SdfProgram::Mandelbulb => Self::default(),
            SdfProgram::MengerSponge => Self {
                program,
                iterations: 5,
                ..Self::default()
            },
            SdfProgram::Julia => Self {
                program,
                power: 2.0,
                ..Self::default()
            },
            SdfProgram::Mandelbox => Self {
                program,
                ..Self::default()
            },
            SdfProgram::Quaternion => {
                let mut item = Self {
                    program,
                    power: 2.0,
                    ..Self::default()
                };
                // The w axis is the slice here, and 0 is the usual section.
                item.julia_c[3] = 0.0;
                item
            }
            SdfProgram::Sierpinski => Self {
                program,
                // 12 is the catalogue's fine-detail depth; the shape stays
                // inside the slightly larger default box.
                iterations: 12,
                bounds_min: [-2.0; 3],
                bounds_max: [2.0; 3],
                ..Self::default()
            },
            SdfProgram::BulbJulia => {
                let mut item = Self {
                    program,
                    // The classic bulb power and the default constant: the
                    // triplex Julia set's richest 3D shell.
                    power: 8.0,
                    ..Self::default()
                };
                // The triplex step has no w component.
                item.julia_c[3] = 0.0;
                item
            }
            SdfProgram::BurningShip | SdfProgram::Mandelbar | SdfProgram::Celtic => Self {
                program,
                power: 2.0,
                iterations: 12,
                bounds_min: [-2.0; 3],
                bounds_max: [2.0; 3],
                ..Self::default()
            },
            SdfProgram::Bicomplex => {
                let mut item = Self {
                    program,
                    iterations: 12,
                    bounds_min: [-2.0; 3],
                    bounds_max: [2.0; 3],
                    ..Self::default()
                };
                // A small nonzero slice avoids the cusp on the w=0 axis,
                // where the center view's normal is ill-conditioned.
                item.julia_c[3] = 0.1;
                item
            }
            SdfProgram::Kleinian => {
                let mut item = Self {
                    program,
                    iterations: 12,
                    // The catalogue's offset, which fills the default box
                    // with the symmetric limit-set pattern; a small clamp
                    // radius keeps the inversion's detail.
                    julia_c: [0.5, 0.5, 0.5, 0.0],
                    min_radius: 0.01,
                    ..Self::default()
                };
                item.julia_c[3] = 0.0;
                item
            }
        }
    }
}

impl Default for SdfItem {
    fn default() -> Self {
        Self {
            program: SdfProgram::Mandelbulb,
            power: 8.0,
            iterations: 10,
            bailout: 2.0,
            epsilon: 0.001,
            max_steps: 128,
            max_distance: 100.0,
            step_scale: default_step_scale(),
            scale: 1.0,
            bounds_min: [-1.5; 3],
            bounds_max: [1.5; 3],
            julia_c: default_julia_c(),
            fold_scale: default_fold_scale(),
            min_radius: default_min_radius(),
            fixed_radius: default_fixed_radius(),
            box_limit: default_box_limit(),
            variant: SdfVariant::default(),
            rotate: false,
            rotation_axis: default_rotation_axis(),
            rotation_angle: 0.0,
            inversion_radius: default_inversion_radius(),
            similarity_scale: default_similarity_scale(),
            material: String::new(),
        }
    }
}

/// The stored spelling of a material tag: trimmed, and `Default` (or empty)
/// is the empty tag, exactly as a polygon's tag is stored.
fn normalize_material(name: &str) -> String {
    let name = name.trim();
    if crate::material::is_default_name(name) {
        String::new()
    } else {
        name.to_owned()
    }
}

fn finite(value: f64, name: &str) -> Result<f64> {
    if value.is_finite() {
        Ok(value)
    } else {
        Err(format!("{name} must be a finite number"))
    }
}

fn positive(value: f64, name: &str) -> Result<f64> {
    if finite(value, name)? > 0.0 {
        Ok(value)
    } else {
        Err(format!("{name} must be greater than 0"))
    }
}

impl SdfItem {
    /// Checks every row against tetopath's plan ranges. The message names
    /// the row, so a Properties panel or a script can show it as it is.
    pub fn validate(&self) -> Result<()> {
        if self.program.uses(SdfRow::Power) {
            positive(self.power, "Power")?;
            if matches!(self.program, SdfProgram::Julia | SdfProgram::Quaternion)
                && (self.power.fract().abs() > 1e-9 || !(2.0..=8.0).contains(&self.power))
            {
                return Err("Quaternion Power must be a whole number 2..8".into());
            }
        }
        if !(1..=64).contains(&self.iterations) {
            return Err("Iterations must be 1..64".into());
        }
        if self.program.uses(SdfRow::Bailout) {
            positive(self.bailout, "Bailout")?;
        }
        if self.program.uses(SdfRow::JuliaC) {
            for value in self.julia_c {
                finite(value, "Julia C")?;
            }
        }
        if self.program.uses(SdfRow::SliceW) {
            finite(self.julia_c[3], "Slice W")?;
        }
        if self.program.uses(SdfRow::FoldScale) {
            finite(self.fold_scale, "Fold Scale")?;
            if self.fold_scale.abs() < 1.0 {
                return Err("Fold Scale must be at least 1 in magnitude".into());
            }
        }
        if self.program.uses(SdfRow::MinRadius) {
            positive(self.min_radius, "Min Radius")?;
        }
        if self.program.uses(SdfRow::FixedRadius) {
            positive(self.fixed_radius, "Fixed Radius")?;
            if self.fixed_radius <= self.min_radius {
                return Err("Fixed Radius must be greater than Min Radius".into());
            }
        }
        if self.program.uses(SdfRow::BoxLimit) {
            positive(self.box_limit, "Box Limit")?;
        }
        if self.program.uses(SdfRow::RotationAxis) {
            for value in self.rotation_axis {
                finite(value, "Rotation Axis")?;
            }
            // A zero axis is the identity in the estimator; refuse it only
            // when the rotation is on, where it would silently do nothing.
            if self.rotate && DVec3::from(self.rotation_axis).length() < 1e-9 {
                return Err("Rotation Axis must be nonzero when Rotate is on".into());
            }
        }
        if self.program.uses(SdfRow::RotationAngle) {
            finite(self.rotation_angle, "Rotation Angle")?;
        }
        if self.program.uses(SdfRow::InversionRadius) {
            positive(self.inversion_radius, "Inversion Radius")?;
        }
        if self.program.uses(SdfRow::SimilarityScale) {
            positive(self.similarity_scale, "Similarity Scale")?;
        }
        if self.program.uses(SdfRow::Offset) {
            for value in &self.julia_c[0..3] {
                finite(*value, "Offset")?;
            }
        }
        positive(self.epsilon, "Epsilon")?;
        if !(1..=4096).contains(&self.max_steps) {
            return Err("Max Steps must be 1..4096".into());
        }
        positive(self.max_distance, "Max Distance")?;
        if !(0.1..=1.0).contains(&self.step_scale) {
            return Err("Step Scale must be 0.1..1".into());
        }
        positive(self.scale, "Scale")?;
        for axis in 0..3 {
            let (lo, hi) = (self.bounds_min[axis], self.bounds_max[axis]);
            finite(lo, "Bounds Min")?;
            finite(hi, "Bounds Max")?;
            if lo >= hi {
                return Err("Bounds Min must be less than Bounds Max on every axis".into());
            }
        }
        let material = self.material.trim();
        if material.len() > 1024 || material.chars().any(char::is_control) {
            return Err(
                "Material must be at most 1024 characters with no control characters".into(),
            );
        }
        Ok(())
    }

    /// The eight corners of the march bounds in the item's own space, in
    /// bit order (x, y, z).
    pub fn local_corners(&self) -> [DVec3; 8] {
        let lo = DVec3::from(self.bounds_min);
        let hi = DVec3::from(self.bounds_max);
        std::array::from_fn(|i| {
            DVec3::new(
                if i & 1 == 0 { lo.x } else { hi.x },
                if i & 2 == 0 { lo.y } else { hi.y },
                if i & 4 == 0 { lo.z } else { hi.z },
            )
        })
    }

    /// Why the item's transform cannot place this field honestly, if it
    /// cannot. The built-in SDF fields are isotropic and have no rotation,
    /// so a turned or non-uniformly scaled item would render as a different
    /// shape. `None` means position and uniform positive scale only.
    pub fn placement_problem(&self, transform: &Transform) -> Option<&'static str> {
        const EPS: f64 = 1e-9;
        if transform.rotation.abs().max_element() > EPS {
            return Some("rotation cannot be represented by the isotropic SDF field");
        }
        let s = transform.scale;
        if (s.x - s.y).abs() > EPS || (s.y - s.z).abs() > EPS || (s.x - s.z).abs() > EPS {
            return Some("non-uniform scale cannot be represented by the isotropic SDF field");
        }
        if s.x <= 0.0 {
            return Some("a zero or negative item scale cannot place the SDF field");
        }
        None
    }

    /// The item transform's uniform scale, when [`Self::placement_problem`]
    /// allows the field to be placed.
    pub fn uniform_scale(&self, transform: &Transform) -> Result<f64> {
        match self.placement_problem(transform) {
            Some(why) => Err(why.into()),
            None => Ok(transform.scale.x),
        }
    }

    /// Applies one edit after validating the result, so an invalid row
    /// leaves the item exactly as it was.
    pub fn apply(&mut self, edit: &SdfEdit) -> Result<()> {
        if !self.program.uses(edit.row()) {
            return Err(format!(
                "{} is not a {} row",
                edit.label(),
                self.program.label()
            ));
        }
        let mut next = self.clone();
        match edit {
            SdfEdit::Power(v) => next.power = *v,
            SdfEdit::Iterations(v) => next.iterations = *v,
            SdfEdit::Bailout(v) => next.bailout = *v,
            SdfEdit::JuliaC(v) => next.julia_c = *v,
            SdfEdit::SliceW(v) => next.julia_c[3] = *v,
            SdfEdit::FoldScale(v) => next.fold_scale = *v,
            SdfEdit::MinRadius(v) => next.min_radius = *v,
            SdfEdit::FixedRadius(v) => next.fixed_radius = *v,
            SdfEdit::BoxLimit(v) => next.box_limit = *v,
            SdfEdit::Variant(v) => next.variant = *v,
            SdfEdit::Rotate(v) => next.rotate = *v,
            SdfEdit::RotationAxis(v) => next.rotation_axis = *v,
            SdfEdit::RotationAngle(v) => next.rotation_angle = *v,
            SdfEdit::InversionRadius(v) => next.inversion_radius = *v,
            SdfEdit::SimilarityScale(v) => next.similarity_scale = *v,
            SdfEdit::Offset(v) => next.julia_c[0..3].copy_from_slice(v),
            SdfEdit::Epsilon(v) => next.epsilon = *v,
            SdfEdit::MaxSteps(v) => next.max_steps = *v,
            SdfEdit::MaxDistance(v) => next.max_distance = *v,
            SdfEdit::StepScale(v) => next.step_scale = *v,
            SdfEdit::Scale(v) => next.scale = *v,
            SdfEdit::BoundsMin(v) => next.bounds_min = *v,
            SdfEdit::BoundsMax(v) => next.bounds_max = *v,
            SdfEdit::Material(v) => next.material = normalize_material(v),
        }
        next.validate()?;
        *self = next;
        Ok(())
    }
}

/// One SDF item row (`Command::EditSdf`). Values are validated by
/// [`SdfItem::apply`], and the undo step's name is the row's.
#[derive(Clone, Debug, PartialEq)]
pub enum SdfEdit {
    Power(f64),
    Iterations(u32),
    Bailout(f64),
    /// The quaternion step variant.
    Variant(SdfVariant),
    JuliaC([f64; 4]),
    /// The quaternion Mandelbrot's w slice.
    SliceW(f64),
    FoldScale(f64),
    MinRadius(f64),
    FixedRadius(f64),
    /// Mandelbox box-fold limit.
    BoxLimit(f64),
    /// Mandelbox per-iteration rotation on/off.
    Rotate(bool),
    /// Mandelbox rotation axis.
    RotationAxis([f64; 3]),
    /// Mandelbox rotation angle in degrees.
    RotationAngle(f64),
    /// Kleinian sphere-inversion radius.
    InversionRadius(f64),
    /// Kleinian similarity scale.
    SimilarityScale(f64),
    /// Kleinian translation offset (`julia_c.xyz`).
    Offset([f64; 3]),
    Epsilon(f64),
    MaxSteps(u32),
    MaxDistance(f64),
    /// March step as a fraction of the distance estimate.
    StepScale(f64),
    Scale(f64),
    BoundsMin([f64; 3]),
    BoundsMax([f64; 3]),
    /// The surface's material tag; empty is `Default`.
    Material(String),
}

impl SdfEdit {
    pub fn row(&self) -> SdfRow {
        match self {
            SdfEdit::Power(_) => SdfRow::Power,
            SdfEdit::Iterations(_) => SdfRow::Iterations,
            SdfEdit::Bailout(_) => SdfRow::Bailout,
            SdfEdit::Variant(_) => SdfRow::Variant,
            SdfEdit::JuliaC(_) => SdfRow::JuliaC,
            SdfEdit::SliceW(_) => SdfRow::SliceW,
            SdfEdit::FoldScale(_) => SdfRow::FoldScale,
            SdfEdit::MinRadius(_) => SdfRow::MinRadius,
            SdfEdit::FixedRadius(_) => SdfRow::FixedRadius,
            SdfEdit::BoxLimit(_) => SdfRow::BoxLimit,
            SdfEdit::Rotate(_) => SdfRow::Rotate,
            SdfEdit::RotationAxis(_) => SdfRow::RotationAxis,
            SdfEdit::RotationAngle(_) => SdfRow::RotationAngle,
            SdfEdit::InversionRadius(_) => SdfRow::InversionRadius,
            SdfEdit::SimilarityScale(_) => SdfRow::SimilarityScale,
            SdfEdit::Offset(_) => SdfRow::Offset,
            SdfEdit::Epsilon(_) => SdfRow::Epsilon,
            SdfEdit::MaxSteps(_) => SdfRow::MaxSteps,
            SdfEdit::MaxDistance(_) => SdfRow::MaxDistance,
            SdfEdit::StepScale(_) => SdfRow::StepScale,
            SdfEdit::Scale(_) => SdfRow::Scale,
            SdfEdit::BoundsMin(_) => SdfRow::BoundsMin,
            SdfEdit::BoundsMax(_) => SdfRow::BoundsMax,
            SdfEdit::Material(_) => SdfRow::Material,
        }
    }

    pub fn label(&self) -> &'static str {
        self.row().label()
    }
}

impl Item {
    /// Whether this item is a procedural SDF surface.
    pub fn is_sdf(&self) -> bool {
        self.sdf.is_some()
    }
}

impl Scene {
    /// Adds an SDF item of `program` at the end of the item list, at the
    /// origin with an identity transform. The selection is left alone.
    pub fn add_sdf(&mut self, program: SdfProgram, name: Option<String>) -> Result<u64> {
        if self.next_id >= u64::MAX - 1 || self.items.len() >= crate::MAX_SCENE_ITEMS {
            return Err("Scene item/identity budget exhausted".into());
        }
        let name = name.unwrap_or_else(|| self.free_name(program.label()));
        let id = self.next_id;
        self.next_id += 1;
        let sdf = SdfItem::for_program(program);
        sdf.validate()?;
        self.items.push(Item {
            id,
            name,
            visible: true,
            transform: Transform::default(),
            mesh: crate::Mesh::default().into(),
            parent: None,
            source_id: None,
            source_display_name: None,
            subdivision: None,
            backdrop: None,
            camera: None,
            light: None,
            texture: None,
            locator: None,
            sdf: Some(sdf),
            environment: None,
            common: Default::default(),
            elements: Default::default(),
            hides_children: false,
            mesh_stack: None,
            kit: None,
            instance_of: None,
            replicator: None,
            falloff: None,
            multires: None,
            volume: None,
            splats: None,
            usd_origin: None,
            reference: None,
        });
        Ok(id)
    }

    /// Adds a Mandelbulb at the end of the item list, at the origin with an
    /// identity transform. The selection is left alone.
    pub fn add_mandelbulb(&mut self, name: Option<String>) -> Result<u64> {
        self.add_mandelbulb_named(name)
    }

    /// [`Self::add_mandelbulb`], named `name` as it is (see
    /// `new_mesh_named`).
    pub fn add_mandelbulb_named(&mut self, name: Option<String>) -> Result<u64> {
        self.add_sdf(SdfProgram::Mandelbulb, name)
    }

    /// Adds a Menger sponge at the end of the item list, at the origin with
    /// an identity transform. The selection is left alone.
    pub fn add_menger_sponge(&mut self, name: Option<String>) -> Result<u64> {
        self.add_sdf(SdfProgram::MengerSponge, name)
    }

    /// Adds a quaternion Julia set at the end of the item list, at the origin
    /// with an identity transform. The selection is left alone.
    pub fn add_julia(&mut self, name: Option<String>) -> Result<u64> {
        self.add_sdf(SdfProgram::Julia, name)
    }

    /// Adds a Mandelbox at the end of the item list, at the origin with an
    /// identity transform. The selection is left alone.
    pub fn add_mandelbox(&mut self, name: Option<String>) -> Result<u64> {
        self.add_sdf(SdfProgram::Mandelbox, name)
    }

    /// Adds a quaternion Mandelbrot at the end of the item list, at the
    /// origin with an identity transform. The selection is left alone.
    pub fn add_quaternion(&mut self, name: Option<String>) -> Result<u64> {
        self.add_sdf(SdfProgram::Quaternion, name)
    }

    /// Adds a Sierpinski tetrahedron at the end of the item list, at the
    /// origin with an identity transform. The selection is left alone.
    pub fn add_sierpinski(&mut self, name: Option<String>) -> Result<u64> {
        self.add_sdf(SdfProgram::Sierpinski, name)
    }

    /// Adds a triplex Mandelbulb Julia set at the end of the item list, at
    /// the origin with an identity transform. The selection is left alone.
    pub fn add_bulb_julia(&mut self, name: Option<String>) -> Result<u64> {
        self.add_sdf(SdfProgram::BulbJulia, name)
    }

    /// Adds a triplex Burning Ship at the end of the item list, at the
    /// origin with an identity transform. The selection is left alone.
    pub fn add_burning_ship(&mut self, name: Option<String>) -> Result<u64> {
        self.add_sdf(SdfProgram::BurningShip, name)
    }

    /// Adds a triplex Mandelbar (Tricorn) at the end of the item list, at
    /// the origin with an identity transform. The selection is left alone.
    pub fn add_mandelbar(&mut self, name: Option<String>) -> Result<u64> {
        self.add_sdf(SdfProgram::Mandelbar, name)
    }

    /// Adds a triplex Celtic at the end of the item list, at the origin with
    /// an identity transform. The selection is left alone.
    pub fn add_celtic(&mut self, name: Option<String>) -> Result<u64> {
        self.add_sdf(SdfProgram::Celtic, name)
    }

    /// Adds a bicomplex Mandelbrot at the end of the item list, at the
    /// origin with an identity transform. The selection is left alone.
    pub fn add_bicomplex(&mut self, name: Option<String>) -> Result<u64> {
        self.add_sdf(SdfProgram::Bicomplex, name)
    }

    /// Adds a Kleinian limit set at the end of the item list, at the origin
    /// with an identity transform. The selection is left alone.
    pub fn add_kleinian(&mut self, name: Option<String>) -> Result<u64> {
        self.add_sdf(SdfProgram::Kleinian, name)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn defaults_match_tetopaths_plan() {
        let sdf = SdfItem::default();
        sdf.validate().unwrap();
        assert_eq!(sdf.program, SdfProgram::Mandelbulb);
        assert_eq!(sdf.power, 8.0);
        assert_eq!(sdf.iterations, 10);
        assert_eq!(sdf.bailout, 2.0);
        assert_eq!(sdf.epsilon, 0.001);
        assert_eq!(sdf.max_steps, 128);
        assert_eq!(sdf.max_distance, 100.0);
        assert_eq!(sdf.step_scale, 0.9);
        assert_eq!(sdf.scale, 1.0);
        assert_eq!(sdf.bounds_min, [-1.5; 3]);
        assert_eq!(sdf.bounds_max, [1.5; 3]);
        assert_eq!(sdf.julia_c, [-0.2, 0.6, 0.2, 0.2]);
        assert_eq!(sdf.fold_scale, -1.5);
        assert_eq!(sdf.min_radius, 0.5);
        assert_eq!(sdf.fixed_radius, 1.0);
        assert_eq!(sdf.box_limit, 1.0);
        assert_eq!(sdf.variant, SdfVariant::Standard);
        assert!(!sdf.rotate);
        assert_eq!(sdf.rotation_axis, [0.0, 0.0, 1.0]);
        assert_eq!(sdf.rotation_angle, 0.0);
        assert_eq!(sdf.inversion_radius, 1.0);
        assert_eq!(sdf.similarity_scale, 2.0);
        assert_eq!(sdf.material, "");
        assert_eq!(sdf.program.number(), 0);
    }

    #[test]
    fn a_scene_saved_before_the_new_rows_loads_with_their_defaults() {
        // A Mandelbox scene from before box limit / rotation / variant: the
        // new fields are absent, so serde fills the defaults and the shape
        // renders exactly as it did.
        let json = r#"{
            "program": "mandelbox",
            "power": 2.0,
            "iterations": 10,
            "bailout": 2.0,
            "epsilon": 0.001,
            "max_steps": 128,
            "max_distance": 100.0,
            "scale": 1.0,
            "bounds_min": [-1.5, -1.5, -1.5],
            "bounds_max": [1.5, 1.5, 1.5]
        }"#;
        let item: SdfItem = serde_json::from_str(json).unwrap();
        item.validate().unwrap();
        assert_eq!(item.box_limit, 1.0);
        assert_eq!(item.variant, SdfVariant::Standard);
        assert!(!item.rotate);
        assert_eq!(item.rotation_axis, [0.0, 0.0, 1.0]);
        assert_eq!(item.rotation_angle, 0.0);
    }

    #[test]
    fn out_of_range_rows_are_refused() {
        for edit in [
            SdfEdit::Power(0.0),
            SdfEdit::Power(f64::NAN),
            SdfEdit::Iterations(0),
            SdfEdit::Iterations(65),
            SdfEdit::Bailout(0.0),
            SdfEdit::Epsilon(0.0),
            SdfEdit::MaxSteps(0),
            SdfEdit::MaxSteps(4097),
            SdfEdit::MaxDistance(0.0),
            SdfEdit::StepScale(0.05),
            SdfEdit::StepScale(1.5),
            SdfEdit::StepScale(f64::NAN),
            SdfEdit::Scale(0.0),
            SdfEdit::BoundsMin([2.0, -1.5, -1.5]),
            SdfEdit::BoundsMax([-2.0, 1.5, 1.5]),
        ] {
            let mut sdf = SdfItem::default();
            let before = sdf.clone();
            assert!(sdf.apply(&edit).is_err(), "{edit:?}");
            assert_eq!(sdf, before, "{edit:?} changed the item");
        }
    }

    #[test]
    fn a_menger_item_uses_its_own_defaults_and_refuses_bulb_rows() {
        let sponge = SdfItem::for_program(SdfProgram::MengerSponge);
        sponge.validate().unwrap();
        assert_eq!(sponge.program, SdfProgram::MengerSponge);
        assert_eq!(sponge.program.number(), 1);
        assert_eq!(sponge.program.label(), "Menger Sponge");
        assert_eq!(sponge.iterations, 5);
        assert_eq!(sponge.bounds_min, [-1.5; 3]);

        let mut sponge = sponge;
        assert!(sponge.apply(&SdfEdit::Power(4.0)).is_err());
        assert!(sponge.apply(&SdfEdit::Bailout(4.0)).is_err());
        sponge.apply(&SdfEdit::Iterations(6)).unwrap();
        assert_eq!(sponge.iterations, 6);
    }

    #[test]
    fn adding_a_menger_sets_its_program_and_a_free_name() {
        let mut scene = Scene::default();
        let a = scene.add_menger_sponge(None).unwrap();
        let b = scene.add_menger_sponge(None).unwrap();
        assert_eq!(scene.item(a).unwrap().name, MENGER_NAME);
        assert_eq!(scene.item(b).unwrap().name, "Menger Sponge (2)");
        assert_eq!(
            scene.item(a).unwrap().sdf.as_ref().unwrap().program,
            SdfProgram::MengerSponge
        );
    }

    #[test]
    fn a_julia_item_uses_its_own_defaults_and_rows() {
        let mut julia = SdfItem::for_program(SdfProgram::Julia);
        julia.validate().unwrap();
        assert_eq!(julia.program.number(), 2);
        assert_eq!(julia.program.label(), JULIA_NAME);
        assert_eq!(julia.power, 2.0);
        assert_eq!(julia.julia_c, [-0.2, 0.6, 0.2, 0.2]);

        julia.apply(&SdfEdit::Power(3.0)).unwrap();
        assert!(julia.apply(&SdfEdit::Power(2.5)).is_err());
        assert!(julia.apply(&SdfEdit::FoldScale(2.0)).is_err());
        julia.apply(&SdfEdit::JuliaC([0.1, 0.2, 0.3, 0.4])).unwrap();
        assert_eq!(julia.julia_c, [0.1, 0.2, 0.3, 0.4]);

        // The standard step is the default; each variant is one row edit.
        assert_eq!(julia.variant, SdfVariant::Standard);
        for variant in SdfVariant::ALL {
            julia.apply(&SdfEdit::Variant(variant)).unwrap();
            assert_eq!(julia.variant, variant);
        }
        assert_eq!(SdfVariant::Celtic.tetopath_number(), 3);
    }

    #[test]
    fn a_mandelbox_item_uses_its_own_defaults_and_rows() {
        let mut mandelbox = SdfItem::for_program(SdfProgram::Mandelbox);
        mandelbox.validate().unwrap();
        assert_eq!(mandelbox.program.number(), 3);
        assert_eq!(mandelbox.program.label(), MANDELBOX_NAME);
        assert_eq!(mandelbox.fold_scale, -1.5);
        assert_eq!(mandelbox.min_radius, 0.5);
        assert_eq!(mandelbox.fixed_radius, 1.0);

        assert!(mandelbox.apply(&SdfEdit::Power(4.0)).is_err());
        assert!(mandelbox.apply(&SdfEdit::FoldScale(0.5)).is_err());
        assert!(mandelbox.apply(&SdfEdit::MinRadius(2.0)).is_err());
        mandelbox.apply(&SdfEdit::FoldScale(-2.0)).unwrap();
        mandelbox.apply(&SdfEdit::MinRadius(0.3)).unwrap();
        assert_eq!(mandelbox.fold_scale, -2.0);
        assert_eq!(mandelbox.min_radius, 0.3);

        // The box limit and the optional per-iteration rotation.
        assert_eq!(mandelbox.box_limit, 1.0);
        assert!(!mandelbox.rotate);
        assert_eq!(mandelbox.rotation_axis, [0.0, 0.0, 1.0]);
        assert_eq!(mandelbox.rotation_angle, 0.0);
        assert!(mandelbox.apply(&SdfEdit::BoxLimit(0.0)).is_err());
        mandelbox.apply(&SdfEdit::BoxLimit(0.8)).unwrap();
        mandelbox.apply(&SdfEdit::Rotate(true)).unwrap();
        mandelbox
            .apply(&SdfEdit::RotationAxis([1.0, 0.0, 0.0]))
            .unwrap();
        mandelbox.apply(&SdfEdit::RotationAngle(45.0)).unwrap();
        assert_eq!(mandelbox.box_limit, 0.8);
        assert!(mandelbox.rotate);
        assert_eq!(mandelbox.rotation_axis, [1.0, 0.0, 0.0]);
        assert_eq!(mandelbox.rotation_angle, 45.0);
        // A zero axis with Rotate on would silently do nothing, so it is
        // refused; with Rotate off the axis stays inert.
        assert!(mandelbox.apply(&SdfEdit::RotationAxis([0.0; 3])).is_err());
        mandelbox.apply(&SdfEdit::Rotate(false)).unwrap();
        mandelbox.apply(&SdfEdit::RotationAxis([0.0; 3])).unwrap();
        assert_eq!(mandelbox.rotation_axis, [0.0; 3]);
    }

    #[test]
    fn a_quaternion_item_uses_its_slice_row() {
        let mut quat = SdfItem::for_program(SdfProgram::Quaternion);
        quat.validate().unwrap();
        assert_eq!(quat.program.number(), 4);
        assert_eq!(quat.program.label(), QUATERNION_NAME);
        assert_eq!(quat.power, 2.0);
        assert_eq!(quat.julia_c[3], 0.0);
        quat.apply(&SdfEdit::SliceW(0.3)).unwrap();
        assert_eq!(quat.julia_c[3], 0.3);
        // The other quaternion components are not a row here.
        assert!(quat.apply(&SdfEdit::JuliaC([0.0; 4])).is_err());
        assert!(quat.apply(&SdfEdit::FoldScale(-1.5)).is_err());
        assert!(quat.apply(&SdfEdit::Power(2.5)).is_err());
        quat.apply(&SdfEdit::Power(3.0)).unwrap();
        assert_eq!(quat.power, 3.0);
    }

    #[test]
    fn a_sierpinski_item_uses_its_own_defaults_and_rows() {
        let mut tetra = SdfItem::for_program(SdfProgram::Sierpinski);
        tetra.validate().unwrap();
        assert_eq!(tetra.program.number(), 5);
        assert_eq!(tetra.program.label(), SIERPINSKI_NAME);
        assert_eq!(tetra.iterations, 12);
        assert_eq!(tetra.bounds_min, [-2.0; 3]);
        assert_eq!(tetra.bounds_max, [2.0; 3]);
        assert_eq!(tetra.program.rows(), SdfProgram::MengerSponge.rows());

        // The tetrahedron has no escape or fold rows of its own.
        assert!(tetra.apply(&SdfEdit::Power(4.0)).is_err());
        assert!(tetra.apply(&SdfEdit::Bailout(4.0)).is_err());
        assert!(tetra.apply(&SdfEdit::FoldScale(-1.5)).is_err());
        tetra.apply(&SdfEdit::Iterations(14)).unwrap();
        assert_eq!(tetra.iterations, 14);
        tetra.apply(&SdfEdit::Scale(1.5)).unwrap();
        assert_eq!(tetra.scale, 1.5);
    }

    #[test]
    fn the_new_escape_programs_have_numbers_labels_and_rows() {
        for (program, number, label) in [
            (SdfProgram::BulbJulia, 6, BULB_JULIA_NAME),
            (SdfProgram::BurningShip, 7, BURNING_SHIP_NAME),
            (SdfProgram::Mandelbar, 8, MANDELBAR_NAME),
            (SdfProgram::Celtic, 9, CELTIC_NAME),
            (SdfProgram::Bicomplex, 10, BICOMPLEX_NAME),
            (SdfProgram::Kleinian, 11, KLEINIAN_NAME),
        ] {
            let item = SdfItem::for_program(program);
            item.validate().unwrap();
            assert_eq!(program.number(), number);
            assert_eq!(program.label(), label);
            assert!(program.uses(SdfRow::Iterations));
            assert!(program.uses(SdfRow::Bailout) || program.uses(SdfRow::Offset));
            assert!(!program.uses(SdfRow::FoldScale));
        }

        let bulb = SdfItem::for_program(SdfProgram::BulbJulia);
        assert_eq!(bulb.power, 8.0);
        assert_eq!(bulb.iterations, 10);
        assert!(bulb.program.uses(SdfRow::JuliaC));
        assert_eq!(bulb.julia_c, [-0.2, 0.6, 0.2, 0.0]);

        for program in [
            SdfProgram::BurningShip,
            SdfProgram::Mandelbar,
            SdfProgram::Celtic,
        ] {
            let item = SdfItem::for_program(program);
            assert_eq!(item.power, 2.0);
            assert_eq!(item.iterations, 12);
            assert_eq!(item.bounds_min, [-2.0; 3]);
            assert!(item.program.uses(SdfRow::Power));
            assert!(!item.program.uses(SdfRow::JuliaC));
        }

        let bicomplex = SdfItem::for_program(SdfProgram::Bicomplex);
        assert_eq!(bicomplex.iterations, 12);
        assert_eq!(bicomplex.julia_c[3], 0.1);
        assert!(bicomplex.program.uses(SdfRow::SliceW));
        assert!(!bicomplex.program.uses(SdfRow::Power));
        assert!(!bicomplex.program.uses(SdfRow::JuliaC));

        let kleinian = SdfItem::for_program(SdfProgram::Kleinian);
        assert_eq!(kleinian.iterations, 12);
        assert_eq!(kleinian.inversion_radius, 1.0);
        assert_eq!(kleinian.similarity_scale, 2.0);
        assert_eq!(kleinian.julia_c, [0.5, 0.5, 0.5, 0.0]);
        assert_eq!(kleinian.min_radius, 0.01);
        assert!(kleinian.program.uses(SdfRow::InversionRadius));
        assert!(kleinian.program.uses(SdfRow::SimilarityScale));
        assert!(kleinian.program.uses(SdfRow::Offset));
        assert!(kleinian.program.uses(SdfRow::MinRadius));
        assert!(!kleinian.program.uses(SdfRow::Power));
        assert!(!kleinian.program.uses(SdfRow::Bailout));
        assert!(!kleinian.program.uses(SdfRow::FixedRadius));
        assert!(!kleinian.program.uses(SdfRow::JuliaC));
    }

    #[test]
    fn a_kleinian_item_edits_its_rows_and_refuses_the_others() {
        let mut kleinian = SdfItem::for_program(SdfProgram::Kleinian);
        kleinian.apply(&SdfEdit::InversionRadius(1.2)).unwrap();
        kleinian.apply(&SdfEdit::SimilarityScale(2.5)).unwrap();
        kleinian.apply(&SdfEdit::Offset([0.2, 0.3, 0.4])).unwrap();
        kleinian.apply(&SdfEdit::MinRadius(0.02)).unwrap();
        assert_eq!(kleinian.inversion_radius, 1.2);
        assert_eq!(kleinian.similarity_scale, 2.5);
        assert_eq!(kleinian.julia_c, [0.2, 0.3, 0.4, 0.0]);
        assert_eq!(kleinian.min_radius, 0.02);

        // Rows the program does not use stay refused.
        assert!(kleinian.apply(&SdfEdit::Power(2.0)).is_err());
        assert!(kleinian.apply(&SdfEdit::FoldScale(-1.5)).is_err());
        assert!(kleinian.apply(&SdfEdit::FixedRadius(1.0)).is_err());

        // Out-of-range values are refused as a set.
        let before = kleinian.clone();
        assert!(kleinian.apply(&SdfEdit::InversionRadius(0.0)).is_err());
        assert!(kleinian.apply(&SdfEdit::SimilarityScale(-1.0)).is_err());
        assert!(kleinian.apply(&SdfEdit::MinRadius(0.0)).is_err());
        assert!(
            kleinian
                .apply(&SdfEdit::Offset([0.0, f64::NAN, 0.0]))
                .is_err()
        );
        assert_eq!(kleinian, before);
    }

    #[test]
    fn adding_a_sierpinski_sets_its_program_and_a_free_name() {
        let mut scene = Scene::default();
        let a = scene.add_sierpinski(None).unwrap();
        let b = scene.add_sierpinski(None).unwrap();
        assert_eq!(scene.item(a).unwrap().name, SIERPINSKI_NAME);
        assert_eq!(scene.item(b).unwrap().name, "Sierpinski (2)");
        assert_eq!(
            scene.item(a).unwrap().sdf.as_ref().unwrap().program,
            SdfProgram::Sierpinski
        );
    }

    #[test]
    fn adding_a_julia_or_mandelbox_sets_its_program_and_a_free_name() {
        let mut scene = Scene::default();
        let julia = scene.add_julia(None).unwrap();
        let mandelbox = scene.add_mandelbox(None).unwrap();
        assert_eq!(scene.item(julia).unwrap().name, JULIA_NAME);
        assert_eq!(scene.item(mandelbox).unwrap().name, MANDELBOX_NAME);
        assert_eq!(
            scene.item(julia).unwrap().sdf.as_ref().unwrap().program,
            SdfProgram::Julia
        );
        assert_eq!(
            scene.item(mandelbox).unwrap().sdf.as_ref().unwrap().program,
            SdfProgram::Mandelbox
        );
    }

    #[test]
    fn edits_land_and_validate_together() {
        let mut sdf = SdfItem::default();
        sdf.apply(&SdfEdit::Power(8.8)).unwrap();
        sdf.apply(&SdfEdit::Iterations(12)).unwrap();
        sdf.apply(&SdfEdit::StepScale(0.5)).unwrap();
        assert_eq!(sdf.power, 8.8);
        assert_eq!(sdf.iterations, 12);
        assert_eq!(sdf.step_scale, 0.5);
        // Bounds are a pair: one bad axis refuses the whole edit.
        assert!(sdf.apply(&SdfEdit::BoundsMax([1.5, -2.0, 1.5])).is_err());
        assert_eq!(sdf.bounds_max, [1.5; 3]);
    }

    #[test]
    fn adding_an_item_sets_the_sdf_and_a_free_name() {
        let mut scene = Scene::default();
        let a = scene.add_mandelbulb(None).unwrap();
        let b = scene.add_mandelbulb(None).unwrap();
        assert_ne!(a, b);
        assert_eq!(scene.item(a).unwrap().name, MANDELBULB_NAME);
        assert_eq!(scene.item(b).unwrap().name, "Mandelbulb (2)");
        assert!(scene.item(a).unwrap().is_sdf());
        assert!(!scene.item(a).unwrap().is_mesh());
        assert_eq!(scene.item(a).unwrap().sdf, Some(SdfItem::default()));
    }

    #[test]
    fn every_program_has_a_material_row_and_the_tag_normalises() {
        let mut sdf = SdfItem::default();
        assert_eq!(sdf.material, "");
        for program in [
            SdfProgram::Mandelbulb,
            SdfProgram::MengerSponge,
            SdfProgram::Julia,
            SdfProgram::Mandelbox,
            SdfProgram::Quaternion,
            SdfProgram::Sierpinski,
            SdfProgram::BulbJulia,
            SdfProgram::BurningShip,
            SdfProgram::Mandelbar,
            SdfProgram::Celtic,
            SdfProgram::Bicomplex,
            SdfProgram::Kleinian,
        ] {
            assert!(program.uses(SdfRow::Material), "{program:?}");
            assert!(program.uses(SdfRow::StepScale), "{program:?}");
            assert_eq!(
                program
                    .rows()
                    .iter()
                    .filter(|&&row| row == SdfRow::Material)
                    .count(),
                1,
                "{program:?}"
            );
        }
        assert_eq!(SdfRow::Material.label(), "Material");

        sdf.apply(&SdfEdit::Material("  Wax  ".into())).unwrap();
        assert_eq!(sdf.material, "Wax");
        // `Default` and empty are the same tag, stored empty.
        sdf.apply(&SdfEdit::Material("Default".into())).unwrap();
        assert_eq!(sdf.material, "");
        sdf.apply(&SdfEdit::Material(String::new())).unwrap();
        assert_eq!(sdf.material, "");

        let long = "x".repeat(1025);
        assert!(sdf.apply(&SdfEdit::Material(long)).is_err());
        assert!(sdf.apply(&SdfEdit::Material("bad\nname".into())).is_err());
        // A refused edit leaves the tag alone.
        assert_eq!(sdf.material, "");
    }
}
