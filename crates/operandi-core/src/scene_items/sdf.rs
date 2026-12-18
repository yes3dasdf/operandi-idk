//! Procedural SDF items (TET-SDF): a procedural surface, not a mesh.
//!
//! tetopath renders an SDF item as an `OslSdf` and raymarches it from one of
//! its built-in distance estimators (program 0 the Mandelbulb, 1 the Menger
//! sponge, 2 the quaternion Julia set, 3 the Mandelbox, 4 the quaternion
//! Mandelbrot, 5 the Sierpinski tetrahedron, 6 the Mandelbulb Julia, 7 the
//! Burning Ship, 8 the Mandelbar, 9 the Celtic, 10 the bicomplex Mandelbrot,
//! 11 the Kleinian limit set, 12 the Apollonian gasket, 13 the Koch
//! snowflake prism, 14 the polyhedral KIFS, 15 the true 3D Koch surface,
//! 16 the bicomplex Julia set, 17 the periodic surfaces: gyroid, Schwarz P
//! and Schwarz D, and 18 the planar escape-time reliefs: Mandelbrot, Burning
//! Ship, Tricorn, Celtic and Buffalo). The item transform places it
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
use glam::{DMat4, DVec3};
use serde::{Deserialize, Serialize};

/// Why an SDF item's world transform cannot be represented by tetopath's
/// scalar field placement. The same wording reaches the Properties note,
/// the Preview report and the viewport box.
pub const PLACEMENT_ROTATION: &str = "rotation cannot be represented by the isotropic SDF field";
pub const PLACEMENT_NON_UNIFORM: &str =
    "non-uniform scale cannot be represented by the isotropic SDF field";
pub const PLACEMENT_ZERO_OR_NEGATIVE: &str =
    "a zero or negative item scale cannot place the SDF field";
pub const PLACEMENT_SHEAR: &str = "shear cannot be represented by the isotropic SDF field";
pub const PLACEMENT_NON_FINITE: &str = "a non-finite transform cannot place the SDF field";
/// Field Scale times the item scale overflowed or is not finite.
pub const PLACEMENT_OVERFLOW: &str =
    "Field Scale times the item scale is not a finite positive number";

const PLACEMENT_EPS: f64 = 1e-9;
const PLACEMENT_ORTHO_EPS: f64 = 1e-6;
const PLACEMENT_ROTATION_EPS: f64 = 1e-6;

/// A finite positive field scale for refused/overflowing placements so the
/// renderer validation still gets a coherent (skipped) record.
fn finite_fallback_field_scale(sdf: &SdfItem) -> f64 {
    if sdf.scale.is_finite() && sdf.scale > 0.0 && sdf.scale <= 1e6 {
        sdf.scale
    } else {
        1.0
    }
}

/// Axis length without squaring into overflow/underflow: glam's `length`
/// squares components, so a 1e200 item scale would look infinite, divide to
/// zero, and be misreported as a rotation instead of an overflow.
fn safe_length(v: DVec3) -> f64 {
    let max = v.x.abs().max(v.y.abs()).max(v.z.abs());
    if max == 0.0 || !max.is_finite() {
        return max;
    }
    max * (v / max).length()
}

/// Decompose a world matrix into the center and uniform positive scale that
/// the scalar SDF field can carry. Rotation, shear, non-uniform or
/// non-positive scale (including a mirrored parent) and non-finite values
/// are refused with one of the `PLACEMENT_*` reasons.
fn decompose_sdf_world(world: DMat4) -> std::result::Result<(DVec3, f64), &'static str> {
    if !world.is_finite() {
        return Err(PLACEMENT_NON_FINITE);
    }
    let center = world.w_axis.truncate();
    let x = world.x_axis.truncate();
    let y = world.y_axis.truncate();
    let z = world.z_axis.truncate();
    let (sx, sy, sz) = (safe_length(x), safe_length(y), safe_length(z));
    if sx <= PLACEMENT_EPS || sy <= PLACEMENT_EPS || sz <= PLACEMENT_EPS {
        return Err(PLACEMENT_ZERO_OR_NEGATIVE);
    }
    let (nx, ny, nz) = (x / sx, y / sy, z / sz);
    // A negative determinant is a mirror: some axis has a negative scale.
    // Checked before the rotation test so a uniformly negative scale is not
    // misreported as a turn. Use unit axes so the determinant cannot overflow.
    if nx.dot(ny.cross(nz)) < 0.0 {
        return Err(PLACEMENT_ZERO_OR_NEGATIVE);
    }
    if nx.dot(ny).abs() > PLACEMENT_ORTHO_EPS
        || nx.dot(nz).abs() > PLACEMENT_ORTHO_EPS
        || ny.dot(nz).abs() > PLACEMENT_ORTHO_EPS
    {
        return Err(PLACEMENT_SHEAR);
    }
    if (nx - DVec3::X).length() > PLACEMENT_ROTATION_EPS
        || (ny - DVec3::Y).length() > PLACEMENT_ROTATION_EPS
        || (nz - DVec3::Z).length() > PLACEMENT_ROTATION_EPS
    {
        return Err(PLACEMENT_ROTATION);
    }
    let span = sx.abs().max(sy).max(sz).max(1.0);
    if (sx - sy).abs() > PLACEMENT_EPS * span
        || (sy - sz).abs() > PLACEMENT_EPS * span
        || (sx - sz).abs() > PLACEMENT_EPS * span
    {
        return Err(PLACEMENT_NON_UNIFORM);
    }
    Ok((center, sx))
}

/// The best positive item scale to use for a refused placement's display
/// box and for a finite fallback to the renderer's validation.
fn best_world_item_scale(world: DMat4) -> f64 {
    if !world.is_finite() {
        return 1.0;
    }
    [world.x_axis, world.y_axis, world.z_axis]
        .into_iter()
        .map(|axis| safe_length(axis.truncate()))
        .find(|length| length.is_finite() && *length > PLACEMENT_EPS)
        .unwrap_or(1.0)
}

/// One shared effective-scale and world-bounds definition for SDF items:
/// preview/final settings, the viewport box, picking and the Properties
/// readout all use this result. World values are in scene units; the
/// `local` bounds are in formula units before `Field Scale`.
///
/// For a valid placement `field_scale = Field Scale × item uniform scale`,
/// world bounds are `center + local_bounds * field_scale`, and epsilon and
/// max distance are scaled once by the same `field_scale`. For a refused
/// placement `problem` carries the single reason; the renderer fields fall
/// back to finite values so validation never sees NaN/inf, while `corners`
/// still describe the item's actual transformed box for the viewport.
#[derive(Clone, Debug, PartialEq)]
pub struct SdfWorldPlacement {
    pub center: DVec3,
    pub item_scale: f64,
    pub field_scale: f64,
    pub bounds_min: DVec3,
    pub bounds_max: DVec3,
    pub epsilon: f64,
    pub max_distance: f64,
    pub problem: Option<String>,
    pub corners: [DVec3; 8],
}

/// The Mandelbulb item's name and Add Item entry.
pub const MANDELBULB_NAME: &str = "Mandelbulb";
/// The Menger sponge item's name and Add Item entry.
pub const MENGER_NAME: &str = "Menger Sponge";
/// The Menger fold offset's hole-free span at the default 0.9 step. 2 is the
/// classic sponge (tetopath's `kSdfMengerFoldOffsetMin/Max`).
pub const MENGER_FOLD_OFFSET_MIN: f64 = 1.6;
pub const MENGER_FOLD_OFFSET_MAX: f64 = 2.4;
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
/// The Apollonian gasket item's name and Add Item entry.
pub const APOLLONIAN_NAME: &str = "Apollonian";
/// The Koch snowflake prism item's name and Add Item entry.
pub const KOCH_NAME: &str = "Koch Snowflake";
/// The polyhedral KIFS item's name and Add Item entry.
pub const POLYHEDRAL_NAME: &str = "Polyhedral KIFS";
/// The true 3D Koch surface item's name and Add Item entry.
pub const KOCH_SURFACE_NAME: &str = "Koch Surface";
/// The bicomplex Julia item's name and Add Item entry.
pub const BICOMPLEX_JULIA_NAME: &str = "Bicomplex Julia";
/// The periodic surface item's name and Add Item entry.
pub const PERIODIC_SURFACE_NAME: &str = "Periodic Surface";
/// The planar escape-time relief item's name and Add Item entry.
pub const PLANAR_RELIEF_NAME: &str = "Planar Relief";
/// The periodic surface's frequency range. The trig field's frequency rides
/// the plan's `power` slot; tetopath's `kSdfPeriodicFrequencyMin/Max`.
pub const PERIODIC_FREQUENCY_MIN: f64 = 0.25;
pub const PERIODIC_FREQUENCY_MAX: f64 = 8.0;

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
    /// Apollonian gasket: the tetrahedral mirror fold, then the same sphere
    /// inversion and similarity (`inversion_radius`, `similarity_scale`,
    /// offset in `julia_c.xyz`).
    Apollonian,
    /// Koch snowflake prism: a filled 2D Koch snowflake cross-section
    /// extruded along z. The cross-section is the fold-based signed distance
    /// in tetopath's `koch_prism_distance`; `julia_c[0]` is the slab's
    /// half-thickness, which the program does not otherwise use.
    Koch,
    /// Polyhedral KIFS: reflect the point across the face planes of a regular
    /// solid, then scale and translate. The solid is the Polyhedron row; the
    /// offset is `julia_c.xyz` and the scale step is `fold_scale`.
    Polyhedral,
    /// True 3D Koch surface: the tetrahedral half-scale IFS attractor, a
    /// fractal surface with no interior, thickened into a shell. The shell's
    /// half-thickness rides `julia_c[0]`, which the program uses nowhere else.
    KochSurface,
    /// Bicomplex Julia: the bicomplex square with a fixed constant `julia_c`,
    /// starting from the query point's x, y, z and the slice in `slice_w`.
    /// The fourth `julia_c` component is part of the constant, so the slice
    /// has its own field; the plan carries it in the unused Fixed Radius slot.
    BicomplexJulia,
    /// A periodic minimal surface (gyroid, Schwarz P or Schwarz D). The
    /// frequency is stored in `power` and rides the plan's power slot; the
    /// shell's half-thickness is `julia_c[0]` (the Koch slot).
    PeriodicSurface,
    /// A planar escape-time relief: a 2D escape-time set (Mandelbrot, Burning
    /// Ship, Tricorn, Celtic or Buffalo) extruded into a slab along z. The
    /// set is the Set row; the slab's half-thickness is `julia_c[0]` (the
    /// Koch slot) and the escape radius is `bailout`.
    PlanarRelief,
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

/// The solid whose face planes the polyhedral KIFS folds across. The fold
/// keeps one plane of each antipodal face-normal pair; the planes generate
/// the solid's angular look without doubling the inner-loop cost.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub enum SdfPolyhedron {
    #[default]
    Tetrahedron,
    Octahedron,
    Dodecahedron,
    Icosahedron,
}

impl SdfPolyhedron {
    /// tetopath's `meta2.w` value.
    pub fn tetopath_number(self) -> u32 {
        match self {
            SdfPolyhedron::Tetrahedron => 0,
            SdfPolyhedron::Octahedron => 1,
            SdfPolyhedron::Dodecahedron => 2,
            SdfPolyhedron::Icosahedron => 3,
        }
    }

    pub fn label(self) -> &'static str {
        match self {
            SdfPolyhedron::Tetrahedron => "Tetrahedron",
            SdfPolyhedron::Octahedron => "Octahedron",
            SdfPolyhedron::Dodecahedron => "Dodecahedron",
            SdfPolyhedron::Icosahedron => "Icosahedron",
        }
    }

    /// The scale-and-translate offset that frames this fold in the default
    /// box. Each fold's attractor sits off-centre for a different direction,
    /// so the direction changes with the solid; the catalogue's shared
    /// (0.5, 0.5, 0.5) only frames the octahedron. Magnitudes are chosen so
    /// the fractal spans about three units.
    pub fn default_offset(self) -> [f64; 3] {
        match self {
            SdfPolyhedron::Tetrahedron => [-1.8, -0.9, 0.0],
            SdfPolyhedron::Octahedron => [0.5, 1.0, 1.0],
            SdfPolyhedron::Dodecahedron => [2.2, -1.1, 0.0],
            SdfPolyhedron::Icosahedron => [1.6, -0.8, -0.8],
        }
    }

    /// Every solid, in the choice row's order.
    pub const ALL: [SdfPolyhedron; 4] = [
        SdfPolyhedron::Tetrahedron,
        SdfPolyhedron::Octahedron,
        SdfPolyhedron::Dodecahedron,
        SdfPolyhedron::Icosahedron,
    ];
}

/// The periodic minimal surface program's surface kind. These are
/// trigonometric fields (`g = 0`), not escape-time fractals; the shell is
/// `|g| / |grad g| = half-thickness`.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub enum SdfPeriodicSurface {
    #[default]
    Gyroid,
    SchwarzP,
    SchwarzD,
}

impl SdfPeriodicSurface {
    /// tetopath's `meta2.x` value (program 17's surface kind).
    pub fn tetopath_number(self) -> u32 {
        match self {
            SdfPeriodicSurface::Gyroid => 0,
            SdfPeriodicSurface::SchwarzP => 1,
            SdfPeriodicSurface::SchwarzD => 2,
        }
    }

    pub fn label(self) -> &'static str {
        match self {
            SdfPeriodicSurface::Gyroid => "Gyroid",
            SdfPeriodicSurface::SchwarzP => "Schwarz P",
            SdfPeriodicSurface::SchwarzD => "Schwarz D",
        }
    }

    /// Every kind, in the choice row's order.
    pub const ALL: [SdfPeriodicSurface; 3] = [
        SdfPeriodicSurface::Gyroid,
        SdfPeriodicSurface::SchwarzP,
        SdfPeriodicSurface::SchwarzD,
    ];
}

/// The planar escape-time relief program's 2D set. These are ordinary
/// escape-time fractals in the (x, y) plane, extruded into a slab; the
/// distance estimator is the usual `0.5 log(r) r / |z'|`.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub enum SdfPlanarRelief {
    #[default]
    Mandelbrot,
    BurningShip,
    Tricorn,
    Celtic,
    Buffalo,
}

impl SdfPlanarRelief {
    /// tetopath's `meta2.x` value (program 18's set kind).
    pub fn tetopath_number(self) -> u32 {
        match self {
            SdfPlanarRelief::Mandelbrot => 0,
            SdfPlanarRelief::BurningShip => 1,
            SdfPlanarRelief::Tricorn => 2,
            SdfPlanarRelief::Celtic => 3,
            SdfPlanarRelief::Buffalo => 4,
        }
    }

    pub fn label(self) -> &'static str {
        match self {
            SdfPlanarRelief::Mandelbrot => "Mandelbrot",
            SdfPlanarRelief::BurningShip => "Burning Ship",
            SdfPlanarRelief::Tricorn => "Tricorn",
            SdfPlanarRelief::Celtic => "Celtic",
            SdfPlanarRelief::Buffalo => "Buffalo",
        }
    }

    /// Every kind, in the choice row's order.
    pub const ALL: [SdfPlanarRelief; 5] = [
        SdfPlanarRelief::Mandelbrot,
        SdfPlanarRelief::BurningShip,
        SdfPlanarRelief::Tricorn,
        SdfPlanarRelief::Celtic,
        SdfPlanarRelief::Buffalo,
    ];
}

/// One domain warp in an SDF item's fixed, ordered stack (Phase G / S1). A
/// warp deforms the query point once before the base program, in list order;
/// the renderer carries the distance factor back out. Warps are structural
/// and not keyable in v1: editing one rebuilds the plan.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub enum WarpKind {
    /// Fold the masked axes to their positive side (a symmetry).
    Mirror,
    /// Rotate about the axis by the amount (degrees).
    Rotate,
    /// Scale the point by the factor; the distance is scaled back.
    Scale,
    /// Reflect outside a box of half-width `amount`.
    BoxFold,
    /// The Mandelbox sphere fold (`amount` min radius, `amount2` fixed).
    SphereFold,
    /// Rotate about the axis by `amount` degrees per unit along it.
    Twist,
    /// Bend along the axis with `amount` radius.
    Bend,
    /// Repeat the field every `amount` units on the masked axes.
    Repeat,
}

impl WarpKind {
    pub const ALL: [WarpKind; 8] = [
        WarpKind::Mirror,
        WarpKind::Rotate,
        WarpKind::Scale,
        WarpKind::BoxFold,
        WarpKind::SphereFold,
        WarpKind::Twist,
        WarpKind::Bend,
        WarpKind::Repeat,
    ];

    pub fn label(self) -> &'static str {
        match self {
            WarpKind::Mirror => "Mirror",
            WarpKind::Rotate => "Rotate",
            WarpKind::Scale => "Scale",
            WarpKind::BoxFold => "Box Fold",
            WarpKind::SphereFold => "Sphere Fold",
            WarpKind::Twist => "Twist",
            WarpKind::Bend => "Bend",
            WarpKind::Repeat => "Repeat",
        }
    }

    /// The token in the packet's `warps` string; tetopath's parser reads it.
    pub fn token(self) -> &'static str {
        match self {
            WarpKind::Mirror => "mirror",
            WarpKind::Rotate => "rotate",
            WarpKind::Scale => "scale",
            WarpKind::BoxFold => "box",
            WarpKind::SphereFold => "sphere",
            WarpKind::Twist => "twist",
            WarpKind::Bend => "bend",
            WarpKind::Repeat => "repeat",
        }
    }

    /// Whether the warp reads `axis`: Mirror and Repeat as a component mask,
    /// Rotate, Twist and Bend as a direction. Scale, Box Fold and Sphere Fold
    /// are isotropic and ignore it.
    pub fn uses_axis(self) -> bool {
        matches!(
            self,
            WarpKind::Mirror
                | WarpKind::Rotate
                | WarpKind::Twist
                | WarpKind::Bend
                | WarpKind::Repeat
        )
    }

    /// Whether the warp uses `amount2` (only the sphere fold does).
    pub fn uses_amount2(self) -> bool {
        matches!(self, WarpKind::SphereFold)
    }
}

/// The axis a warp acts about, or the component mask it folds/repeats.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub enum WarpAxis {
    X,
    Y,
    Z,
    Xy,
    Xz,
    Yz,
    #[default]
    Xyz,
}

impl WarpAxis {
    pub const ALL: [WarpAxis; 7] = [
        WarpAxis::X,
        WarpAxis::Y,
        WarpAxis::Z,
        WarpAxis::Xy,
        WarpAxis::Xz,
        WarpAxis::Yz,
        WarpAxis::Xyz,
    ];

    pub fn token(self) -> &'static str {
        match self {
            WarpAxis::X => "x",
            WarpAxis::Y => "y",
            WarpAxis::Z => "z",
            WarpAxis::Xy => "xy",
            WarpAxis::Xz => "xz",
            WarpAxis::Yz => "yz",
            WarpAxis::Xyz => "xyz",
        }
    }

    pub fn label(self) -> &'static str {
        match self {
            WarpAxis::X => "X",
            WarpAxis::Y => "Y",
            WarpAxis::Z => "Z",
            WarpAxis::Xy => "X Y",
            WarpAxis::Xz => "X Z",
            WarpAxis::Yz => "Y Z",
            WarpAxis::Xyz => "X Y Z",
        }
    }
}

/// One entry in [`SdfItem::warps`]. `amount`/`amount2` mean what the kind
/// says; unused values stay at their defaults and are not serialised
/// differently (they are part of the stable record).
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct SdfWarp {
    pub kind: WarpKind,
    #[serde(default)]
    pub axis: WarpAxis,
    #[serde(default)]
    pub amount: f64,
    #[serde(default)]
    pub amount2: f64,
}

/// The maximum stack length; tetopath's plan reader refuses more.
pub const MAX_SDF_WARPS: usize = 16;

impl SdfWarp {
    /// A new warp of `kind` with values that do something visible on a
    /// default item.
    pub fn of_kind(kind: WarpKind) -> Self {
        match kind {
            WarpKind::Mirror => Self {
                kind,
                axis: WarpAxis::Xy,
                ..Self::default()
            },
            WarpKind::Rotate => Self {
                kind,
                axis: WarpAxis::Z,
                amount: 30.0,
                ..Self::default()
            },
            WarpKind::Scale => Self {
                kind,
                amount: 0.8,
                ..Self::default()
            },
            WarpKind::BoxFold => Self {
                kind,
                amount: 1.0,
                ..Self::default()
            },
            WarpKind::SphereFold => Self {
                kind,
                amount: 0.5,
                amount2: 1.0,
                ..Self::default()
            },
            WarpKind::Twist => Self {
                kind,
                axis: WarpAxis::Y,
                amount: 30.0,
                ..Self::default()
            },
            WarpKind::Bend => Self {
                kind,
                axis: WarpAxis::X,
                amount: 2.0,
                ..Self::default()
            },
            WarpKind::Repeat => Self {
                kind,
                amount: 1.0,
                ..Self::default()
            },
        }
    }

    pub fn validate(&self) -> Result<()> {
        let finite = |value: f64, what: &str| -> Result<()> {
            if value.is_finite() {
                Ok(())
            } else {
                Err(format!("{what} must be a finite number"))
            }
        };
        finite(self.amount, "amount")?;
        finite(self.amount2, "second amount")?;
        match self.kind {
            WarpKind::Scale if self.amount <= 0.0 => {
                Err("scale factor must be greater than 0".into())
            }
            WarpKind::BoxFold if self.amount <= 0.0 => {
                Err("box fold limit must be greater than 0".into())
            }
            WarpKind::SphereFold => {
                if self.amount <= 0.0 {
                    Err("sphere fold min radius must be greater than 0".into())
                } else if self.amount2 <= self.amount {
                    Err("sphere fold fixed radius must be greater than its min radius".into())
                } else {
                    Ok(())
                }
            }
            WarpKind::Bend if self.amount <= 0.0 => {
                Err("bend radius must be greater than 0".into())
            }
            WarpKind::Repeat if self.amount <= 0.0 => {
                Err("repeat spacing must be greater than 0".into())
            }
            _ => Ok(()),
        }
    }

    /// One `kind:axis:...` token in the packet's `warps` string. Amounts that
    /// the kind does not use are left out, so the wire form stays readable.
    pub fn token(&self) -> String {
        match self.kind {
            WarpKind::Mirror => format!("mirror:{}", self.axis.token()),
            WarpKind::Rotate | WarpKind::Twist | WarpKind::Bend | WarpKind::Repeat => {
                format!(
                    "{}:{}:{}",
                    self.kind.token(),
                    self.axis.token(),
                    self.amount
                )
            }
            WarpKind::Scale | WarpKind::BoxFold => {
                format!("{}:{}", self.kind.token(), self.amount)
            }
            WarpKind::SphereFold => format!("sphere:{}:{}", self.amount, self.amount2),
        }
    }
}

impl Default for SdfWarp {
    fn default() -> Self {
        Self {
            kind: WarpKind::Mirror,
            axis: WarpAxis::Xyz,
            amount: 0.0,
            amount2: 0.0,
        }
    }
}

/// The packet's `warps` string (`v1;...`), or empty for an empty stack. The
/// plan reader treats empty as no warps, so old packets stay valid.
pub fn warps_to_token(warps: &[SdfWarp]) -> String {
    if warps.is_empty() {
        return String::new();
    }
    let mut text = String::from("v1");
    for warp in warps {
        text.push(';');
        text.push_str(&warp.token());
    }
    text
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
    /// The polyhedral KIFS's solid (its fold planes).
    Polyhedron,
    /// The periodic surface's kind (gyroid, Schwarz P/D).
    Surface,
    /// The planar relief's 2D set (Mandelbrot, Burning Ship, ...).
    PlanarKind,
    /// The periodic surface's frequency (stored in `power`).
    Frequency,
    JuliaC,
    /// The 3D slice's fixed fourth coordinate: `julia_c[3]` for the
    /// quaternion and bicomplex Mandelbrot programs, `slice_w` for the
    /// bicomplex Julia (whose whole `julia_c` is its constant).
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
    /// Kleinian/Apollonian sphere-inversion radius.
    InversionRadius,
    /// Kleinian/Apollonian similarity scale.
    SimilarityScale,
    /// Kleinian/Apollonian translation offset (`julia_c.xyz`).
    Offset,
    /// Koch prism slab half-thickness (`julia_c[0]`), > 0.
    HalfThickness,
    /// Menger sponge fold period (the catalogue's "fold offset"),
    /// 1.6..=2.4. It rides `julia_c[0]` in the plan; 2 is the classic sponge.
    FoldOffset,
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
            SdfRow::Polyhedron => "Polyhedron",
            SdfRow::Surface => "Surface",
            SdfRow::PlanarKind => "Set",
            SdfRow::Frequency => "Frequency",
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
            SdfRow::HalfThickness => "Half Thickness",
            SdfRow::FoldOffset => "Fold Offset",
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
            SdfProgram::Apollonian => 12,
            SdfProgram::Koch => 13,
            SdfProgram::Polyhedral => 14,
            SdfProgram::KochSurface => 15,
            SdfProgram::BicomplexJulia => 16,
            SdfProgram::PeriodicSurface => 17,
            SdfProgram::PlanarRelief => 18,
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
            SdfProgram::Apollonian => APOLLONIAN_NAME,
            SdfProgram::Koch => KOCH_NAME,
            SdfProgram::Polyhedral => POLYHEDRAL_NAME,
            SdfProgram::KochSurface => KOCH_SURFACE_NAME,
            SdfProgram::BicomplexJulia => BICOMPLEX_JULIA_NAME,
            SdfProgram::PeriodicSurface => PERIODIC_SURFACE_NAME,
            SdfProgram::PlanarRelief => PLANAR_RELIEF_NAME,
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
                SdfRow::FoldOffset,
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
            SdfProgram::Kleinian | SdfProgram::Apollonian => &[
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
            SdfProgram::Koch => &[
                SdfRow::Iterations,
                SdfRow::HalfThickness,
                SdfRow::Epsilon,
                SdfRow::MaxSteps,
                SdfRow::MaxDistance,
                SdfRow::StepScale,
                SdfRow::Scale,
                SdfRow::BoundsMin,
                SdfRow::BoundsMax,
                SdfRow::Material,
            ],
            SdfProgram::Polyhedral => &[
                SdfRow::Iterations,
                SdfRow::Polyhedron,
                SdfRow::FoldScale,
                SdfRow::Offset,
                SdfRow::Epsilon,
                SdfRow::MaxSteps,
                SdfRow::MaxDistance,
                SdfRow::StepScale,
                SdfRow::Scale,
                SdfRow::BoundsMin,
                SdfRow::BoundsMax,
                SdfRow::Material,
            ],
            SdfProgram::KochSurface => &[
                SdfRow::Iterations,
                SdfRow::HalfThickness,
                SdfRow::Epsilon,
                SdfRow::MaxSteps,
                SdfRow::MaxDistance,
                SdfRow::StepScale,
                SdfRow::Scale,
                SdfRow::BoundsMin,
                SdfRow::BoundsMax,
                SdfRow::Material,
            ],
            SdfProgram::BicomplexJulia => &[
                SdfRow::Iterations,
                SdfRow::Bailout,
                SdfRow::JuliaC,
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
            SdfProgram::PeriodicSurface => &[
                SdfRow::Surface,
                SdfRow::Frequency,
                SdfRow::HalfThickness,
                SdfRow::Epsilon,
                SdfRow::MaxSteps,
                SdfRow::MaxDistance,
                SdfRow::StepScale,
                SdfRow::Scale,
                SdfRow::BoundsMin,
                SdfRow::BoundsMax,
                SdfRow::Material,
            ],
            SdfProgram::PlanarRelief => &[
                SdfRow::PlanarKind,
                SdfRow::Iterations,
                SdfRow::Bailout,
                SdfRow::HalfThickness,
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
    /// the same row as its integer power, 2..8. The periodic surface stores
    /// its frequency here (the plan's `power` slot, which the program does
    /// not otherwise use).
    pub power: f64,
    /// Distance-estimator iterations (Mandelbulb steps; Menger fold depth),
    /// 1..=64.
    pub iterations: u32,
    /// Menger sponge fold period (the catalogue's "fold offset"), 1.6..=2.4.
    /// 2 is the classic sponge; changing it widens or narrows the tunnels.
    /// Program 1 only. It rides `julia_c[0]` in the plan.
    #[serde(default = "default_menger_fold")]
    pub menger_fold: f64,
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
    /// quaternion and bicomplex programs, the translation offset (xyz)
    /// for the Kleinian and Apollonian programs, and all four components of
    /// the Bicomplex Julia's constant.
    #[serde(default = "default_julia_c")]
    pub julia_c: [f64; 4],
    /// The Bicomplex Julia's fixed fourth coordinate of the starting point
    /// (the 3D slice of the 4D set), which the program uses instead of the
    /// fourth component of `julia_c`. Unused (and unedited) by every other
    /// program. The plan carries it in the unused Fixed Radius slot.
    #[serde(default = "default_slice_w")]
    pub slice_w: f64,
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
    /// The polyhedral KIFS's solid (its fold-plane set). Tetrahedron keeps
    /// every earlier scene's shape, since the field is new with program 14.
    #[serde(default)]
    pub polyhedron: SdfPolyhedron,
    /// The periodic surface's kind (program 17). Gyroid is the default; the
    /// field is new with the program.
    #[serde(default)]
    pub periodic_surface: SdfPeriodicSurface,
    /// The planar escape-time relief's 2D set (program 18). Mandelbrot is the
    /// default; the field is new with the program.
    #[serde(default)]
    pub planar_relief: SdfPlanarRelief,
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
    /// Kleinian/Apollonian sphere-inversion radius, > 0.
    #[serde(default = "default_inversion_radius")]
    pub inversion_radius: f64,
    /// Kleinian/Apollonian similarity scale, > 0.
    #[serde(default = "default_similarity_scale")]
    pub similarity_scale: f64,
    /// The material tag the surface renders with. Empty means the scene's
    /// `Default` material (the same rule a polygon tag follows). The render
    /// adapter links the tag's OSL program, so a fractal can be shaded like
    /// any other surface.
    #[serde(default)]
    pub material: String,
    /// The fixed domain-warp stack, applied in order before the base program.
    /// Empty keeps the raw program. An older build refuses the field because
    /// `SdfItem` denies unknown fields, so it cannot silently drop the stack.
    #[serde(default)]
    pub warps: Vec<SdfWarp>,
}

fn default_julia_c() -> [f64; 4] {
    [-0.2, 0.6, 0.2, 0.2]
}

fn default_slice_w() -> f64 {
    0.1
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

fn default_menger_fold() -> f64 {
    2.0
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
                menger_fold: 2.0,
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
            SdfProgram::Apollonian => {
                let mut item = Self {
                    program,
                    iterations: 12,
                    // The catalogue's tetrahedral construction with its
                    // published offset; the core gasket fills about ±2, and
                    // the small clamp radius keeps the inversion's detail.
                    julia_c: [1.0, 1.0, 1.0, 0.0],
                    min_radius: 0.01,
                    bounds_min: [-2.0; 3],
                    bounds_max: [2.0; 3],
                    ..Self::default()
                };
                item.julia_c[3] = 0.0;
                item
            }
            SdfProgram::Koch => Self {
                program,
                iterations: 12,
                // `julia_c[0]` is the slab half-thickness; the fold's filled
                // snowflake spans about radius 0.33, so this makes a solid
                // prism and the default box leaves a margin around it.
                julia_c: [0.2, 0.0, 0.0, 0.0],
                bounds_min: [-0.4, -0.4, -0.3],
                bounds_max: [0.4, 0.4, 0.3],
                ..Self::default()
            },
            SdfProgram::Polyhedral => Self {
                program,
                iterations: 10,
                // The catalogue's scale step and box; the offset is the
                // tetrahedron's framing (see `SdfPolyhedron::default_offset`).
                fold_scale: 2.0,
                julia_c: {
                    let o = SdfPolyhedron::Tetrahedron.default_offset();
                    [o[0], o[1], o[2], 0.0]
                },
                bounds_min: [-2.0; 3],
                bounds_max: [2.0; 3],
                ..Self::default()
            },
            SdfProgram::KochSurface => Self {
                program,
                iterations: 12,
                // The attractor spans radius 1/sqrt(3); this thickness makes
                // a visible shell and the box leaves a margin around it. The
                // 0.9 step is safe with the estimator's 0.5 safety factor.
                julia_c: [0.05, 0.0, 0.0, 0.0],
                bounds_min: [-0.8; 3],
                bounds_max: [0.8; 3],
                ..Self::default()
            },
            SdfProgram::BicomplexJulia => Self {
                program,
                iterations: 12,
                // The pure-imaginary c = 0.4i gives the connected, symmetric
                // bicomplex Julia (J x J under the idempotent split); the
                // 0.1 slice avoids the cusp exactly on the w = 0 axis. The
                // catalogue recommends a 0.5..0.7 step for the bicomplex
                // families, so 0.6 keeps a margin.
                julia_c: [0.0, 0.4, 0.0, 0.0],
                slice_w: 0.1,
                step_scale: 0.6,
                bounds_min: [-2.0; 3],
                bounds_max: [2.0; 3],
                ..Self::default()
            },
            SdfProgram::PeriodicSurface => Self {
                program,
                // The frequency lives in `power`: 2 repeats the surface about
                // every 3 world units, so the default box shows two cells.
                power: 2.0,
                // `julia_c[0]` is the shell's half-thickness: a zero-level
                // surface is invisible, so the item is a thin shell.
                julia_c: [0.1, 0.0, 0.0, 0.0],
                // The estimate is only locally a bound; the catalogue's 0.5
                // step keeps the march conservative (tetopath caps it too).
                step_scale: 0.5,
                bounds_min: [-3.2; 3],
                bounds_max: [3.2; 3],
                ..Self::default()
            },
            SdfProgram::PlanarRelief => Self {
                program,
                // 32 steps resolves the Mandelbrot boundary at the default
                // box; the escape test is the usual radius 2.
                iterations: 32,
                // `julia_c[0]` is the slab half-thickness: the set is a
                // surface, so a thin slab gives it visible depth.
                julia_c: [0.15, 0.0, 0.0, 0.0],
                // The interior sign is heuristic; the catalogue's 0.5 step
                // keeps the march conservative (tetopath caps it too).
                step_scale: 0.5,
                // The Mandelbrot set spans roughly x -2..0.5, y -1.1..1.1;
                // the box adds a margin and just enough z for the slab.
                bounds_min: [-2.5, -2.0, -0.3],
                bounds_max: [1.5, 1.5, 0.3],
                ..Self::default()
            },
        }
    }
}

impl Default for SdfItem {
    fn default() -> Self {
        Self {
            program: SdfProgram::Mandelbulb,
            power: 8.0,
            iterations: 10,
            menger_fold: default_menger_fold(),
            bailout: 2.0,
            epsilon: 0.001,
            max_steps: 128,
            max_distance: 100.0,
            step_scale: default_step_scale(),
            scale: 1.0,
            bounds_min: [-1.5; 3],
            bounds_max: [1.5; 3],
            julia_c: default_julia_c(),
            slice_w: default_slice_w(),
            fold_scale: default_fold_scale(),
            min_radius: default_min_radius(),
            fixed_radius: default_fixed_radius(),
            box_limit: default_box_limit(),
            variant: SdfVariant::default(),
            polyhedron: SdfPolyhedron::default(),
            periodic_surface: SdfPeriodicSurface::default(),
            planar_relief: SdfPlanarRelief::default(),
            rotate: false,
            rotation_axis: default_rotation_axis(),
            rotation_angle: 0.0,
            inversion_radius: default_inversion_radius(),
            similarity_scale: default_similarity_scale(),
            material: String::new(),
            warps: Vec::new(),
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
    /// The Slice W row's stored value. The quaternion and bicomplex
    /// Mandelbrot programs keep the slice in `julia_c[3]` (their constant
    /// has no fourth component); the Bicomplex Julia keeps its full
    /// `julia_c` and stores the slice in `slice_w`.
    pub fn slice_w(&self) -> f64 {
        match self.program {
            SdfProgram::BicomplexJulia => self.slice_w,
            _ => self.julia_c[3],
        }
    }

    fn set_slice_w(&mut self, value: f64) {
        match self.program {
            SdfProgram::BicomplexJulia => self.slice_w = value,
            _ => self.julia_c[3] = value,
        }
    }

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
        if self.program.uses(SdfRow::Frequency) {
            finite(self.power, "Frequency")?;
            if !(PERIODIC_FREQUENCY_MIN..=PERIODIC_FREQUENCY_MAX).contains(&self.power) {
                return Err("Frequency must be 0.25..8 for the periodic surface".into());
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
            finite(self.slice_w(), "Slice W")?;
        }
        if self.program.uses(SdfRow::FoldScale) {
            finite(self.fold_scale, "Fold Scale")?;
            if self.program == SdfProgram::Polyhedral {
                // The catalogue caps the KIFS ratio at 4; 1 is degenerate.
                if !(self.fold_scale > 1.0 && self.fold_scale <= 4.0) {
                    return Err(
                        "Fold Scale must be greater than 1 and at most 4 for the Polyhedral KIFS"
                            .into(),
                    );
                }
            } else if self.fold_scale.abs() < 1.0 {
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
        if self.program.uses(SdfRow::HalfThickness) {
            // The Koch prism keeps its slab half-thickness in the unused
            // `julia_c[0]` (as the Mandelbox keeps its rotation axis/angle).
            positive(self.julia_c[0], "Half Thickness")?;
        }
        if self.program.uses(SdfRow::FoldOffset) {
            finite(self.menger_fold, "Fold Offset")?;
            if !(MENGER_FOLD_OFFSET_MIN..=MENGER_FOLD_OFFSET_MAX).contains(&self.menger_fold) {
                return Err("Fold Offset must be 1.6..2.4 for the Menger sponge".into());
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
        if self.warps.len() > MAX_SDF_WARPS {
            return Err(format!(
                "at most {MAX_SDF_WARPS} warps are allowed (got {})",
                self.warps.len()
            ));
        }
        for (index, warp) in self.warps.iter().enumerate() {
            warp.validate()
                .map_err(|e| format!("Warp {} ({}): {e}", index + 1, warp.kind.label()))?;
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

    /// The item's local bounds (formula units) scaled by Field Scale, before
    /// the item transform. Picking intersects the ray with this box in item
    /// space, matching [`Self::world_placement`]'s drawn extent.
    pub fn scaled_bounds(&self) -> (DVec3, DVec3) {
        (
            DVec3::from(self.bounds_min) * self.scale,
            DVec3::from(self.bounds_max) * self.scale,
        )
    }

    /// Why the item's transform cannot place this field honestly, if it
    /// cannot. The built-in SDF fields are isotropic and have no rotation,
    /// so a turned, sheared, mirrored or non-uniformly scaled item would
    /// render as a different shape. `None` means position and uniform
    /// positive scale only.
    pub fn placement_problem(&self, transform: &Transform) -> Option<&'static str> {
        decompose_sdf_world(transform.matrix()).err()
    }

    /// The item transform's uniform scale, when [`Self::placement_problem`]
    /// allows the field to be placed.
    pub fn uniform_scale(&self, transform: &Transform) -> Result<f64> {
        match self.placement_problem(transform) {
            Some(why) => Err(why.into()),
            None => Ok(transform.scale.x),
        }
    }

    /// Decompose the item's full world matrix (including parent hierarchy,
    /// shear and driven rotation) into the shared effective scale and world
    /// bounds. `problem` is the one placement reason used by the Properties
    /// note and the Preview report; it includes Field Scale × item scale
    /// overflow/non-finite combinations.
    pub fn world_placement(&self, world: DMat4) -> SdfWorldPlacement {
        let (center, placement) = match decompose_sdf_world(world) {
            Ok((center, scale)) => (center, Ok(scale)),
            Err(why) => (world.w_axis.truncate(), Err(why)),
        };
        let fallback_scale = best_world_item_scale(world);
        let (mut problem, item_scale) = match placement {
            Ok(scale) => (None, scale),
            Err(why) => (Some(why.to_owned()), fallback_scale),
        };
        let mut field_scale = self.scale * item_scale;
        if !field_scale.is_finite() || field_scale <= 0.0 {
            problem.get_or_insert_with(|| PLACEMENT_OVERFLOW.to_owned());
            field_scale = finite_fallback_field_scale(self);
        }
        let mut epsilon = self.epsilon * field_scale;
        let mut max_distance = self.max_distance * field_scale;
        let bounds = |v: [f64; 3], scale: f64| {
            DVec3::new(
                center.x + v[0] * scale,
                center.y + v[1] * scale,
                center.z + v[2] * scale,
            )
        };
        let mut bounds_min = bounds(self.bounds_min, field_scale);
        let mut bounds_max = bounds(self.bounds_max, field_scale);
        let finite = bounds_min.is_finite()
            && bounds_max.is_finite()
            && center.is_finite()
            && epsilon.is_finite()
            && epsilon > 0.0
            && max_distance.is_finite()
            && max_distance > 0.0
            && (0..3).all(|a| bounds_min[a] < bounds_max[a]);
        if !finite {
            problem.get_or_insert_with(|| PLACEMENT_OVERFLOW.to_owned());
            field_scale = finite_fallback_field_scale(self);
            epsilon = self.epsilon * field_scale;
            max_distance = self.max_distance * field_scale;
            bounds_min = bounds(self.bounds_min, field_scale);
            bounds_max = bounds(self.bounds_max, field_scale);
        }
        let raw = self.local_corners().map(|corner| corner * self.scale);
        let corners = if problem.is_none() {
            raw.map(|corner| center + corner * item_scale)
        } else {
            // The refused box follows the item's real transform (rotation,
            // shear or non-uniform scale included) so it does not pretend
            // the renderer placed an axis-aligned field; a collapsed or
            // non-finite corner falls back to the center/axis box.
            raw.map(|corner| {
                let p = world.transform_point3(corner);
                if p.is_finite() { p } else { center }
            })
        };
        SdfWorldPlacement {
            center,
            item_scale,
            field_scale,
            bounds_min,
            bounds_max,
            epsilon,
            max_distance,
            problem,
            corners,
        }
    }

    /// Applies one edit after validating the result, so an invalid row
    /// leaves the item exactly as it was.
    pub fn apply(&mut self, edit: &SdfEdit) -> Result<()> {
        if edit.row().is_some_and(|row| !self.program.uses(row)) {
            return Err(format!(
                "{} is not a {} row",
                edit.label(),
                self.program.label()
            ));
        }
        let mut next = self.clone();
        match edit {
            SdfEdit::Power(v) | SdfEdit::Frequency(v) => next.power = *v,
            SdfEdit::Surface(v) => next.periodic_surface = *v,
            SdfEdit::PlanarKind(v) => next.planar_relief = *v,
            SdfEdit::Iterations(v) => next.iterations = *v,
            SdfEdit::Bailout(v) => next.bailout = *v,
            SdfEdit::JuliaC(v) => next.julia_c = *v,
            SdfEdit::SliceW(v) => next.set_slice_w(*v),
            SdfEdit::FoldScale(v) => next.fold_scale = *v,
            SdfEdit::MinRadius(v) => next.min_radius = *v,
            SdfEdit::FixedRadius(v) => next.fixed_radius = *v,
            SdfEdit::BoxLimit(v) => next.box_limit = *v,
            SdfEdit::Variant(v) => next.variant = *v,
            SdfEdit::Polyhedron(v) => {
                // Each solid has its own framing offset. Follow the preset
                // while the offset is still the old solid's preset; a tuned
                // offset is the user's and is left alone.
                let preset = next.polyhedron.default_offset();
                let current = [next.julia_c[0], next.julia_c[1], next.julia_c[2]];
                next.polyhedron = *v;
                if current == preset {
                    next.julia_c[0..3].copy_from_slice(&v.default_offset());
                }
            }
            SdfEdit::Rotate(v) => next.rotate = *v,
            SdfEdit::RotationAxis(v) => next.rotation_axis = *v,
            SdfEdit::RotationAngle(v) => next.rotation_angle = *v,
            SdfEdit::InversionRadius(v) => next.inversion_radius = *v,
            SdfEdit::SimilarityScale(v) => next.similarity_scale = *v,
            SdfEdit::Offset(v) => next.julia_c[0..3].copy_from_slice(v),
            SdfEdit::HalfThickness(v) => next.julia_c[0] = *v,
            SdfEdit::FoldOffset(v) => next.menger_fold = *v,
            SdfEdit::Epsilon(v) => next.epsilon = *v,
            SdfEdit::MaxSteps(v) => next.max_steps = *v,
            SdfEdit::MaxDistance(v) => next.max_distance = *v,
            SdfEdit::StepScale(v) => next.step_scale = *v,
            SdfEdit::Scale(v) => next.scale = *v,
            SdfEdit::BoundsMin(v) => next.bounds_min = *v,
            SdfEdit::BoundsMax(v) => next.bounds_max = *v,
            SdfEdit::Material(v) => next.material = normalize_material(v),
            SdfEdit::AddWarp(warp) => {
                if next.warps.len() >= MAX_SDF_WARPS {
                    return Err(format!("at most {MAX_SDF_WARPS} warps are allowed"));
                }
                next.warps.push(warp.clone());
            }
            SdfEdit::RemoveWarp(index) => {
                if *index >= next.warps.len() {
                    return Err(format!("there is no warp {}", index + 1));
                }
                next.warps.remove(*index);
            }
            SdfEdit::MoveWarp { from, to } => {
                if *from >= next.warps.len() || *to >= next.warps.len() {
                    return Err("the warp to move does not exist".into());
                }
                let warp = next.warps.remove(*from);
                next.warps.insert(*to, warp);
            }
            SdfEdit::UpdateWarp(index, warp) => {
                if *index >= next.warps.len() {
                    return Err(format!("there is no warp {}", index + 1));
                }
                next.warps[*index] = warp.clone();
            }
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
    /// The polyhedral KIFS's solid; changing it follows the solid's framing
    /// offset unless the offset was tuned.
    Polyhedron(SdfPolyhedron),
    /// The periodic surface's kind (gyroid, Schwarz P/D).
    Surface(SdfPeriodicSurface),
    /// The planar relief's 2D set (Mandelbrot, Burning Ship, ...).
    PlanarKind(SdfPlanarRelief),
    /// The periodic surface's frequency (stored in `power`).
    Frequency(f64),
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
    /// Kleinian/Apollonian sphere-inversion radius.
    InversionRadius(f64),
    /// Kleinian/Apollonian similarity scale.
    SimilarityScale(f64),
    /// Kleinian/Apollonian translation offset (`julia_c.xyz`).
    Offset([f64; 3]),
    /// Koch prism slab half-thickness (`julia_c[0]`).
    HalfThickness(f64),
    /// Menger sponge fold period (the catalogue's "fold offset").
    FoldOffset(f64),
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
    /// Append a warp to the stack (one undo step).
    AddWarp(SdfWarp),
    /// Remove the warp at this index (one undo step).
    RemoveWarp(usize),
    /// Move the warp at `from` to index `to`, keeping the others' order.
    MoveWarp {
        from: usize,
        to: usize,
    },
    /// Replace the warp at this index.
    UpdateWarp(usize, SdfWarp),
}

impl SdfEdit {
    /// The scalar row this edit sets, or `None` for the warp-list edits
    /// (which every program uses).
    pub fn row(&self) -> Option<SdfRow> {
        Some(match self {
            SdfEdit::Power(_) => SdfRow::Power,
            SdfEdit::Iterations(_) => SdfRow::Iterations,
            SdfEdit::Bailout(_) => SdfRow::Bailout,
            SdfEdit::Variant(_) => SdfRow::Variant,
            SdfEdit::Polyhedron(_) => SdfRow::Polyhedron,
            SdfEdit::Surface(_) => SdfRow::Surface,
            SdfEdit::PlanarKind(_) => SdfRow::PlanarKind,
            SdfEdit::Frequency(_) => SdfRow::Frequency,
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
            SdfEdit::HalfThickness(_) => SdfRow::HalfThickness,
            SdfEdit::FoldOffset(_) => SdfRow::FoldOffset,
            SdfEdit::Epsilon(_) => SdfRow::Epsilon,
            SdfEdit::MaxSteps(_) => SdfRow::MaxSteps,
            SdfEdit::MaxDistance(_) => SdfRow::MaxDistance,
            SdfEdit::StepScale(_) => SdfRow::StepScale,
            SdfEdit::Scale(_) => SdfRow::Scale,
            SdfEdit::BoundsMin(_) => SdfRow::BoundsMin,
            SdfEdit::BoundsMax(_) => SdfRow::BoundsMax,
            SdfEdit::Material(_) => SdfRow::Material,
            SdfEdit::AddWarp(_)
            | SdfEdit::RemoveWarp(_)
            | SdfEdit::MoveWarp { .. }
            | SdfEdit::UpdateWarp(..) => return None,
        })
    }

    pub fn label(&self) -> &'static str {
        match self {
            SdfEdit::AddWarp(_) => "Add Warp",
            SdfEdit::RemoveWarp(_) => "Remove Warp",
            SdfEdit::MoveWarp { .. } => "Move Warp",
            SdfEdit::UpdateWarp(..) => "Edit Warp",
            _ => self.row().expect("scalar edits have a row").label(),
        }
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

    /// Adds a bicomplex Julia set at the end of the item list, at the origin
    /// with an identity transform. The selection is left alone.
    pub fn add_bicomplex_julia(&mut self, name: Option<String>) -> Result<u64> {
        self.add_sdf(SdfProgram::BicomplexJulia, name)
    }

    /// Adds a Kleinian limit set at the end of the item list, at the origin
    /// with an identity transform. The selection is left alone.
    pub fn add_kleinian(&mut self, name: Option<String>) -> Result<u64> {
        self.add_sdf(SdfProgram::Kleinian, name)
    }

    /// Adds an Apollonian gasket at the end of the item list, at the origin
    /// with an identity transform. The selection is left alone.
    pub fn add_apollonian(&mut self, name: Option<String>) -> Result<u64> {
        self.add_sdf(SdfProgram::Apollonian, name)
    }

    /// Adds a Koch snowflake prism at the end of the item list, at the origin
    /// with an identity transform. The selection is left alone.
    pub fn add_koch(&mut self, name: Option<String>) -> Result<u64> {
        self.add_sdf(SdfProgram::Koch, name)
    }

    /// Adds a polyhedral KIFS at the end of the item list, at the origin with
    /// an identity transform. The selection is left alone.
    pub fn add_polyhedral(&mut self, name: Option<String>) -> Result<u64> {
        self.add_sdf(SdfProgram::Polyhedral, name)
    }

    /// Adds a true 3D Koch surface at the end of the item list, at the origin
    /// with an identity transform. The selection is left alone.
    pub fn add_koch_surface(&mut self, name: Option<String>) -> Result<u64> {
        self.add_sdf(SdfProgram::KochSurface, name)
    }

    /// Adds a periodic surface (a gyroid by default) at the end of the item
    /// list, at the origin with an identity transform. The selection is left
    /// alone.
    pub fn add_periodic_surface(&mut self, name: Option<String>) -> Result<u64> {
        self.add_sdf(SdfProgram::PeriodicSurface, name)
    }

    /// Adds a planar escape-time relief (the Mandelbrot set by default) at the
    /// end of the item list, at the origin with an identity transform. The
    /// selection is left alone.
    pub fn add_planar_relief(&mut self, name: Option<String>) -> Result<u64> {
        self.add_sdf(SdfProgram::PlanarRelief, name)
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
    fn warp_edits_build_the_stack_and_undo_one_step_at_a_time() {
        let mut sdf = SdfItem::default();
        assert!(sdf.warps.is_empty());
        sdf.apply(&SdfEdit::AddWarp(SdfWarp::of_kind(WarpKind::Mirror)))
            .unwrap();
        sdf.apply(&SdfEdit::AddWarp(SdfWarp::of_kind(WarpKind::Twist)))
            .unwrap();
        assert_eq!(sdf.warps.len(), 2);
        assert_eq!(sdf.warps[0].kind, WarpKind::Mirror);
        assert_eq!(sdf.warps[1].kind, WarpKind::Twist);

        let rotated = SdfWarp {
            kind: WarpKind::Rotate,
            axis: WarpAxis::Z,
            amount: 45.0,
            amount2: 0.0,
        };
        sdf.apply(&SdfEdit::UpdateWarp(1, rotated.clone())).unwrap();
        assert_eq!(sdf.warps[1], rotated);

        sdf.apply(&SdfEdit::MoveWarp { from: 1, to: 0 }).unwrap();
        assert_eq!(sdf.warps[0], rotated);
        assert_eq!(sdf.warps[1].kind, WarpKind::Mirror);

        sdf.apply(&SdfEdit::RemoveWarp(0)).unwrap();
        assert_eq!(sdf.warps.len(), 1);
        assert_eq!(sdf.warps[0].kind, WarpKind::Mirror);

        // Out-of-range indices and a stack past the cap are refused and
        // leave the item as it was.
        assert!(sdf.apply(&SdfEdit::RemoveWarp(5)).is_err());
        assert!(sdf.apply(&SdfEdit::MoveWarp { from: 0, to: 4 }).is_err());
        let before = sdf.clone();
        for _ in 0..MAX_SDF_WARPS {
            let _ = sdf.apply(&SdfEdit::AddWarp(SdfWarp::of_kind(WarpKind::Mirror)));
        }
        assert_eq!(sdf.warps.len(), MAX_SDF_WARPS);
        assert!(
            sdf.apply(&SdfEdit::AddWarp(SdfWarp::of_kind(WarpKind::Mirror)))
                .is_err()
        );
        assert_eq!(sdf.warps.len(), MAX_SDF_WARPS);
        sdf = before;
        sdf.validate().unwrap();
    }

    #[test]
    fn every_warp_kind_has_working_defaults_and_refuses_bad_values() {
        for kind in WarpKind::ALL {
            let warp = SdfWarp::of_kind(kind);
            assert_eq!(warp.kind, kind);
            warp.validate().unwrap_or_else(|e| panic!("{kind:?}: {e}"));
        }
        let bad = [
            SdfWarp {
                kind: WarpKind::Scale,
                amount: 0.0,
                ..SdfWarp::default()
            },
            SdfWarp {
                kind: WarpKind::BoxFold,
                amount: -1.0,
                ..SdfWarp::default()
            },
            SdfWarp {
                kind: WarpKind::SphereFold,
                amount: 1.0,
                amount2: 0.5,
                ..SdfWarp::default()
            },
            SdfWarp {
                kind: WarpKind::Bend,
                amount: 0.0,
                ..SdfWarp::default()
            },
            SdfWarp {
                kind: WarpKind::Repeat,
                amount: f64::NAN,
                ..SdfWarp::default()
            },
        ];
        for warp in &bad {
            assert!(warp.validate().is_err(), "{warp:?}");
        }
        // A bad warp refuses the whole item, named by its position.
        let sdf = SdfItem {
            warps: vec![SdfWarp::of_kind(WarpKind::Mirror), bad[0].clone()],
            ..SdfItem::default()
        };
        let err = sdf.validate().unwrap_err().to_string();
        assert!(err.contains("Warp 2"), "{err}");
    }

    #[test]
    fn warp_tokens_round_trip_and_old_scenes_stay_unchanged() {
        let warps = vec![
            SdfWarp::of_kind(WarpKind::Mirror),
            SdfWarp::of_kind(WarpKind::Rotate),
            SdfWarp {
                kind: WarpKind::SphereFold,
                axis: WarpAxis::Xyz,
                amount: 0.5,
                amount2: 1.25,
            },
            SdfWarp::of_kind(WarpKind::Repeat),
        ];
        assert_eq!(
            warps_to_token(&warps),
            "v1;mirror:xy;rotate:z:30;sphere:0.5:1.25;repeat:xyz:1"
        );
        assert_eq!(warps_to_token(&[]), "");
        for warp in &warps {
            let text = warp.token();
            assert!(!text.is_empty(), "{warp:?}");
        }

        // A scene from before the stack has no `warps` field; serde fills an
        // empty list and the item validates.
        let json = r#"{
            "program": "mandelbulb",
            "power": 8.0,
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
        assert!(item.warps.is_empty());
        item.validate().unwrap();

        // A stack survives save and reopen.
        let saved = SdfItem {
            warps: warps.clone(),
            ..SdfItem::default()
        };
        let text = serde_json::to_string(&saved).unwrap();
        let back: SdfItem = serde_json::from_str(&text).unwrap();
        assert_eq!(back, saved);

        // The record denies unknown fields, which is what makes an older
        // build refuse a scene that carries `warps` instead of dropping it.
        let mut unknown = serde_json::to_value(&saved).unwrap();
        unknown["notAField"] = serde_json::json!(1);
        assert!(serde_json::from_value::<SdfItem>(unknown).is_err());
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
        assert_eq!(sponge.menger_fold, 2.0);
        assert_eq!(sponge.bounds_min, [-1.5; 3]);

        let mut sponge = sponge;
        assert!(sponge.apply(&SdfEdit::Power(4.0)).is_err());
        assert!(sponge.apply(&SdfEdit::Bailout(4.0)).is_err());
        sponge.apply(&SdfEdit::Iterations(6)).unwrap();
        assert_eq!(sponge.iterations, 6);
        sponge.apply(&SdfEdit::FoldOffset(1.8)).unwrap();
        assert_eq!(sponge.menger_fold, 1.8);
        assert_eq!(sponge.julia_c[0], -0.2, "the item does not touch julia_c");
        assert!(sponge.apply(&SdfEdit::FoldOffset(1.5)).is_err());
        assert!(sponge.apply(&SdfEdit::FoldOffset(2.5)).is_err());
        assert!(sponge.apply(&SdfEdit::FoldOffset(f64::NAN)).is_err());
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
        assert_eq!(
            tetra.program.rows(),
            &[
                SdfRow::Iterations,
                SdfRow::Epsilon,
                SdfRow::MaxSteps,
                SdfRow::MaxDistance,
                SdfRow::StepScale,
                SdfRow::Scale,
                SdfRow::BoundsMin,
                SdfRow::BoundsMax,
                SdfRow::Material,
            ]
        );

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
            (SdfProgram::Apollonian, 12, APOLLONIAN_NAME),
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

        let apollonian = SdfItem::for_program(SdfProgram::Apollonian);
        assert_eq!(apollonian.iterations, 12);
        assert_eq!(apollonian.inversion_radius, 1.0);
        assert_eq!(apollonian.similarity_scale, 2.0);
        assert_eq!(apollonian.julia_c, [1.0, 1.0, 1.0, 0.0]);
        assert_eq!(apollonian.min_radius, 0.01);
        assert_eq!(apollonian.bounds_min, [-2.0; 3]);
        assert_eq!(apollonian.bounds_max, [2.0; 3]);
        assert_eq!(apollonian.program.rows(), SdfProgram::Kleinian.rows());
        assert!(apollonian.program.uses(SdfRow::InversionRadius));
        assert!(apollonian.program.uses(SdfRow::SimilarityScale));
        assert!(apollonian.program.uses(SdfRow::Offset));
        assert!(apollonian.program.uses(SdfRow::MinRadius));
        assert!(!apollonian.program.uses(SdfRow::Power));
        assert!(!apollonian.program.uses(SdfRow::Bailout));
        assert!(!apollonian.program.uses(SdfRow::FixedRadius));
        assert!(!apollonian.program.uses(SdfRow::JuliaC));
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
    fn an_apollonian_item_edits_its_rows_and_refuses_the_others() {
        let mut apollonian = SdfItem::for_program(SdfProgram::Apollonian);
        apollonian.apply(&SdfEdit::InversionRadius(1.2)).unwrap();
        apollonian.apply(&SdfEdit::SimilarityScale(2.5)).unwrap();
        apollonian.apply(&SdfEdit::Offset([0.2, 0.3, 0.4])).unwrap();
        apollonian.apply(&SdfEdit::MinRadius(0.02)).unwrap();
        assert_eq!(apollonian.inversion_radius, 1.2);
        assert_eq!(apollonian.similarity_scale, 2.5);
        assert_eq!(apollonian.julia_c, [0.2, 0.3, 0.4, 0.0]);
        assert_eq!(apollonian.min_radius, 0.02);

        // Rows the program does not use stay refused.
        assert!(apollonian.apply(&SdfEdit::Power(2.0)).is_err());
        assert!(apollonian.apply(&SdfEdit::FoldScale(-1.5)).is_err());
        assert!(apollonian.apply(&SdfEdit::FixedRadius(1.0)).is_err());

        // Out-of-range values are refused as a set.
        let before = apollonian.clone();
        assert!(apollonian.apply(&SdfEdit::InversionRadius(0.0)).is_err());
        assert!(apollonian.apply(&SdfEdit::SimilarityScale(-1.0)).is_err());
        assert!(apollonian.apply(&SdfEdit::MinRadius(0.0)).is_err());
        assert!(
            apollonian
                .apply(&SdfEdit::Offset([0.0, f64::NAN, 0.0]))
                .is_err()
        );
        assert_eq!(apollonian, before);
    }

    #[test]
    fn a_koch_item_uses_its_half_thickness_and_refuses_the_others() {
        let mut koch = SdfItem::for_program(SdfProgram::Koch);
        koch.validate().unwrap();
        assert_eq!(koch.program.number(), 13);
        assert_eq!(koch.program.label(), KOCH_NAME);
        assert_eq!(koch.iterations, 12);
        // The slab half-thickness rides the unused julia_c[0].
        assert_eq!(koch.julia_c[0], 0.2);
        assert_eq!(koch.bounds_min, [-0.4, -0.4, -0.3]);
        assert_eq!(koch.bounds_max, [0.4, 0.4, 0.3]);
        assert!(koch.program.uses(SdfRow::HalfThickness));
        assert!(!koch.program.uses(SdfRow::Power));
        assert!(!koch.program.uses(SdfRow::Bailout));
        assert!(!koch.program.uses(SdfRow::JuliaC));
        assert!(!koch.program.uses(SdfRow::Offset));

        koch.apply(&SdfEdit::HalfThickness(0.35)).unwrap();
        assert_eq!(koch.julia_c[0], 0.35);
        koch.apply(&SdfEdit::Iterations(14)).unwrap();
        assert_eq!(koch.iterations, 14);
        // Rows the program does not use stay refused.
        assert!(koch.apply(&SdfEdit::Power(2.0)).is_err());
        assert!(koch.apply(&SdfEdit::InversionRadius(1.0)).is_err());
        assert!(koch.apply(&SdfEdit::Offset([0.0; 3])).is_err());
        // A zero or negative half-thickness is invalid as a set.
        let before = koch.clone();
        assert!(koch.apply(&SdfEdit::HalfThickness(0.0)).is_err());
        assert!(koch.apply(&SdfEdit::HalfThickness(f64::NAN)).is_err());
        assert_eq!(koch, before);

        let mut scene = Scene::default();
        let a = scene.add_koch(None).unwrap();
        let b = scene.add_koch(None).unwrap();
        assert_eq!(scene.item(a).unwrap().name, KOCH_NAME);
        assert_eq!(scene.item(b).unwrap().name, "Koch Snowflake (2)");
        assert_eq!(
            scene.item(a).unwrap().sdf.as_ref().unwrap().program,
            SdfProgram::Koch
        );
    }

    #[test]
    fn a_polyhedral_item_uses_its_solid_and_follows_its_offset_preset() {
        let mut item = SdfItem::for_program(SdfProgram::Polyhedral);
        item.validate().unwrap();
        assert_eq!(item.program.number(), 14);
        assert_eq!(item.program.label(), POLYHEDRAL_NAME);
        assert_eq!(item.iterations, 10);
        assert_eq!(item.fold_scale, 2.0);
        assert_eq!(item.polyhedron, SdfPolyhedron::Tetrahedron);
        assert_eq!(item.julia_c[0..3], [-1.8, -0.9, 0.0]);
        assert_eq!(item.bounds_min, [-2.0; 3]);
        assert_eq!(item.bounds_max, [2.0; 3]);
        assert!(item.program.uses(SdfRow::Polyhedron));
        assert!(item.program.uses(SdfRow::FoldScale));
        assert!(item.program.uses(SdfRow::Offset));
        assert!(!item.program.uses(SdfRow::Power));
        assert!(!item.program.uses(SdfRow::Bailout));
        assert!(!item.program.uses(SdfRow::JuliaC));
        assert!(!item.program.uses(SdfRow::HalfThickness));

        // Changing the solid follows the old preset; a tuned offset stays.
        item.apply(&SdfEdit::Polyhedron(SdfPolyhedron::Dodecahedron))
            .unwrap();
        assert_eq!(item.julia_c[0..3], [2.2, -1.1, 0.0]);
        item.apply(&SdfEdit::Offset([0.1, 0.2, 0.3])).unwrap();
        item.apply(&SdfEdit::Polyhedron(SdfPolyhedron::Icosahedron))
            .unwrap();
        assert_eq!(item.julia_c[0..3], [0.1, 0.2, 0.3]);

        // A degenerate ratio or a non-finite offset is invalid as a set.
        let before = item.clone();
        assert!(item.apply(&SdfEdit::FoldScale(1.0)).is_err());
        assert!(item.apply(&SdfEdit::FoldScale(4.5)).is_err());
        assert!(item.apply(&SdfEdit::FoldScale(f64::NAN)).is_err());
        assert!(
            item.apply(&SdfEdit::Offset([0.0, f64::INFINITY, 0.0]))
                .is_err()
        );
        // Rows the program does not use stay refused.
        assert!(item.apply(&SdfEdit::Power(2.0)).is_err());
        assert!(item.apply(&SdfEdit::InversionRadius(1.0)).is_err());
        assert_eq!(item, before);

        let mut scene = Scene::default();
        let a = scene.add_polyhedral(None).unwrap();
        let b = scene.add_polyhedral(None).unwrap();
        assert_eq!(scene.item(a).unwrap().name, POLYHEDRAL_NAME);
        assert_eq!(scene.item(b).unwrap().name, "Polyhedral KIFS (2)");
        assert_eq!(
            scene.item(a).unwrap().sdf.as_ref().unwrap().program,
            SdfProgram::Polyhedral
        );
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
            SdfProgram::Apollonian,
            SdfProgram::Koch,
            SdfProgram::Polyhedral,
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
