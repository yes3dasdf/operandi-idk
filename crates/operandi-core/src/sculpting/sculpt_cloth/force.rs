// SPDX-FileCopyrightText: 2024 Blender Authors
// SPDX-FileCopyrightText: 2026 Operandi contributors
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Adapted from Blender's sculpt Cloth brush forces
// (`source/blender/editors/sculpt_paint/mesh/sculpt_cloth.cc`:
// `cloth_brush_apply_brush_forces`, `calc_forces_mesh`,
// `calc_forces_grids`, `calc_forces_bmesh`, `apply_grab_brush`,
// `apply_snake_hook_brush`, `calc_pinch_forces`,
// `calc_plane_pinch_forces`, `calc_perpendicular_pinch_forces`,
// `expand_length_constraints` and the falloff helpers at commit
// 7f422d1ccdcf). Blender is GPL-2.0-or-later; this module stays under
// that licence (see docs/DEPENDENCIES.md, "Blender sculpt Cloth brush
// settings").

//! Cloth brush step input and per-point force rules (port plan CB-2).
//!
//! One [`ClothStep`] describes a brush step in world space: the current and
//! previous cursor centres, view and surface normal, radius, strength
//! (already multiplied by pressure), raw `grab_delta`, the optional brush
//! plane used by Plane falloff and Pinch Perpendicular, and the distance
//! curve/hardness for the brush tip. The app builds it from pointer state
//! (CB-3); tests and the stroke driver call [`ClothStroke::apply_step`]
//! directly.
//!
//! [`ClothStroke::apply_step`]: super::step::ClothStroke::apply_step
//!
//! Factors follow Blender's `calc_forces_mesh` pipeline:
//! 1. point base weight (0 for frozen/protected, else active falloff) times
//!    simulation falloff at the point's live position;
//! 2. gravity over the whole active area using those factors, before brush
//!    distances;
//! 3. distance from the brush centre (radial) or the falloff plane (plane
//!    falloff): unsigned distance (`dist_to_plane_v3`); points at or
//!    beyond the radius get factor 0;
//! 4. hardness squeeze (`apply_hardness_to_distances`), tip curve
//!    (`calc_brush_strength_factors`) and strength scaling
//!    (`scale_factors`).
//!
//! Plane falloff's plane is Blender's: unit normal `normalize(grab_delta)`
//! through the brush plane centre `area_co` (`falloff_plane`). The brush
//! plane (`brush_plane`) defaults to the step's surface normal and centre
//! when the app does not supply `calc_brush_plane`'s sampled values
//! (provisional, CLOTH-Q03 in docs/SPECIFICATION_QUESTIONS.md).

use super::sim::{CLOTH_EXPAND_LENGTH_TWEAK, ClothSim};
use super::{ClothDeform, ClothForceFalloff};
use crate::Result;
use crate::sculpt_blender::curve::{Curve, apply_hardness};
use crate::sculpt_blender::plane;
use glam::DVec3;

/// Blender `cloth_brush_apply_brush_forces`: Push's offset is
/// `sculpt_normal_symm * radius * scale * 2.0`. Operandi works in world
/// metres already (no object-scale compensation), so `scale` is 1.
pub const CLOTH_PUSH_OFFSET_SCALE: f64 = 2.0;

/// One Cloth brush step, in world space.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ClothStep {
    /// Current cursor (`location_symm`).
    pub center: DVec3,
    /// Previous cursor (`last_location_symm`); Drag's force direction is
    /// `normalize(center - last_center)`.
    pub last_center: DVec3,
    /// Unit vector from the surface toward the viewer.
    pub view: DVec3,
    /// Surface normal at the brush (`sculpt_normal_symm`), used by Push and
    /// as the default brush-plane normal.
    pub normal: DVec3,
    /// World-space brush radius.
    pub radius: f64,
    /// Brush strength multiplied by tablet pressure (`bcombined`).
    pub strength: f64,
    /// Raw non-normalized grab delta (`grab_delta_symm`). A zero delta
    /// makes the step a no-op in Blender's force pass (gravity, forces and
    /// deformation targets are skipped; the solver still steps).
    pub grab_delta: DVec3,
    /// Brush-plane normal from `calc_brush_plane`; `None` uses `normal`
    /// (provisional, CLOTH-Q03).
    pub area_no: Option<DVec3>,
    /// Brush-plane centre from `calc_brush_plane`; `None` uses `center`
    /// (provisional, CLOTH-Q03).
    pub area_co: Option<DVec3>,
    /// Distance falloff curve (`curve_distance_falloff_preset`), default
    /// Smooth (provisional fallback, CLOTH-Q03).
    pub curve: Curve,
    /// Brush hardness (`0..=1`), default 0 (provisional fallback,
    /// CLOTH-Q03).
    pub hardness: f64,
}

impl Default for ClothStep {
    fn default() -> Self {
        Self {
            center: DVec3::ZERO,
            last_center: DVec3::ZERO,
            view: DVec3::Z,
            normal: DVec3::Z,
            radius: 1.0,
            strength: 1.0,
            grab_delta: DVec3::ZERO,
            area_no: None,
            area_co: None,
            curve: Curve::Smooth,
            hardness: 0.0,
        }
    }
}

impl ClothStep {
    /// Refuses values a cloth force pass can't use.
    pub fn validate(&self) -> Result<()> {
        let finite = [
            self.center,
            self.last_center,
            self.view,
            self.normal,
            self.grab_delta,
        ]
        .iter()
        .all(|v| v.is_finite());
        if !finite
            || !self.radius.is_finite()
            || !self.strength.is_finite()
            || !self.hardness.is_finite()
        {
            return Err("Cloth step values must be finite numbers".into());
        }
        if self.radius <= 0.0 {
            return Err("Cloth brush radius must be greater than zero".into());
        }
        if !(0.0..=1.0).contains(&self.hardness) {
            return Err("Cloth brush hardness must be from 0 to 1".into());
        }
        if self.area_no.is_some_and(|v| !v.is_finite())
            || self.area_co.is_some_and(|p| !p.is_finite())
        {
            return Err("Cloth brush plane values must be finite".into());
        }
        Ok(())
    }
}

/// The brush plane used by Plane force falloff and Pinch Perpendicular
/// (`calc_brush_plane`): `(area_no, area_co)`. CB-2 defaults to the step's
/// surface normal and centre until the stroke layer samples the brush plane
/// (provisional, CLOTH-Q03).
pub fn brush_plane(step: &ClothStep) -> (DVec3, DVec3) {
    (
        step.area_no.unwrap_or(step.normal),
        step.area_co.unwrap_or(step.center),
    )
}

/// A falloff plane (Blender `FalloffPlane`): unit normal and a point on
/// the plane. Shared by the force pass and the later plane-falloff cursor
/// preview.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ClothFalloffPlane {
    pub normal: DVec3,
    pub point: DVec3,
}

impl ClothFalloffPlane {
    /// Unsigned distance from `p` to the plane (Blender
    /// `dist_to_plane_v3`). `normal` is unit.
    pub fn distance(&self, p: DVec3) -> f64 {
        plane::to_plane(self.point, self.normal, p).length()
    }

    /// Signed distance from `p` to the plane, positive on the normal side
    /// (Blender `dist_signed_to_plane_v3`). `normal` is unit.
    pub fn signed_distance(&self, p: DVec3) -> f64 {
        -self.normal.dot(plane::to_plane(self.point, self.normal, p))
    }
}

/// Blender's falloff plane: unit normal `normalize(grab_delta)` through
/// the brush plane centre. `None` when `grab_delta` is zero.
pub fn falloff_plane(step: &ClothStep) -> Option<ClothFalloffPlane> {
    let len = step.grab_delta.length();
    if !len.is_finite() || len <= 0.0 {
        return None;
    }
    let (_, point) = brush_plane(step);
    Some(ClothFalloffPlane {
        normal: step.grab_delta / len,
        point,
    })
}

/// Applies one pass's gravity, brush forces and deformation targets to the
/// simulation's active points (Blender `cloth_brush_apply_brush_forces` and
/// `calc_forces_*`). The caller has already set the simulation area and
/// activated the affected points; `gravity` is the pass's world-space
/// gravity vector (mirrored for a symmetry pass). `step` must be validated.
pub(crate) fn apply_brush_forces(sim: &mut ClothSim, step: &ClothStep, gravity: DVec3) {
    if step.grab_delta.length_squared() == 0.0 {
        return;
    }
    let deform = sim.deform_type();
    if matches!(deform, ClothDeform::Grab | ClothDeform::SnakeHook) {
        sim.reset_deformation_strengths();
    }
    let falloff = sim.force_falloff();
    let plane = if falloff == ClothForceFalloff::Plane {
        falloff_plane(step)
    } else {
        None
    };
    let drag_dir = (step.center - step.last_center).normalize_or_zero();
    let push_offset = if deform == ClothDeform::Push {
        step.normal.normalize_or_zero() * (step.radius * CLOTH_PUSH_OFFSET_SCALE)
    } else {
        DVec3::ZERO
    };
    let pinch_axes = if deform == ClothDeform::PinchPerpendicular {
        let (area_no, _) = brush_plane(step);
        let x = area_no.cross(step.grab_delta).normalize_or_zero();
        let z = area_no.normalize_or_zero();
        Some((x, z))
    } else {
        None
    };

    // Gravity uses the pre-brush-distance factors and runs over the entire
    // active simulation area before brush distances are taken.
    if gravity != DVec3::ZERO && gravity.is_finite() {
        for k in 0..sim.active_points().len() {
            let v = sim.active_points()[k];
            let Some(live) = sim.world_position(v) else {
                continue;
            };
            let pre = sim.base_weight(v) * sim.sim_falloff_at(live);
            if pre != 0.0 {
                sim.add_raw_force(v, gravity * pre);
            }
        }
    }

    let active_len = sim.active_points().len();
    for k in 0..active_len {
        let v = sim.active_points()[k];
        let i = v as usize;
        let Some(live) = sim.world_position(v) else {
            continue;
        };
        let initial = sim.initial_positions()[i];
        let mut factor = sim.base_weight(v) * sim.sim_falloff_at(live);
        // Grab measures brush distances from press-time positions; every
        // other mode uses live positions.
        let current = if deform == ClothDeform::Grab {
            initial
        } else {
            live
        };
        let distance = match &plane {
            Some(pl) => pl.distance(current),
            None => (current - step.center).length(),
        };
        // `filter_distances_with_radius`: points at or beyond the radius
        // get factor 0. Hardness and the tip curve then shape the factor.
        if distance >= step.radius {
            factor = 0.0;
        }
        let shaped = apply_hardness(distance, step.radius, step.hardness);
        factor *= step.curve.strength(shaped, step.radius);
        factor *= step.strength;

        match deform {
            ClothDeform::Drag => {
                sim.add_raw_force(v, drag_dir * factor);
            }
            ClothDeform::Push => {
                sim.add_raw_force(v, -push_offset * factor);
            }
            ClothDeform::Inflate => {
                let normal = sim.initial_normals()[i];
                sim.add_raw_force(v, normal * factor);
            }
            ClothDeform::Expand => {
                if let Some(tweak) = sim.rest_length_tweaks_mut().get_mut(i) {
                    *tweak += factor * CLOTH_EXPAND_LENGTH_TWEAK;
                }
            }
            ClothDeform::PinchPoint => {
                let direction = match &plane {
                    Some(pl) => {
                        let signed = pl.signed_distance(live);
                        (pl.normal * -signed).normalize_or_zero()
                    }
                    None => (step.center - live).normalize_or_zero(),
                };
                sim.add_raw_force(v, direction * factor);
            }
            ClothDeform::PinchPerpendicular => {
                if let Some((x_axis, z_axis)) = pinch_axes {
                    let centered = (step.center - live).normalize_or_zero();
                    let force = x_axis * centered.dot(x_axis) + z_axis * centered.dot(z_axis);
                    sim.add_raw_force(v, force * factor);
                }
            }
            ClothDeform::Grab => {
                // Plane falloff clamps the deformation strength to 0..1;
                // radial Grab always drives deformation at full strength.
                let strength = if falloff == ClothForceFalloff::Plane {
                    factor.clamp(0.0, 1.0)
                } else {
                    1.0
                };
                let target = initial + step.grab_delta * factor;
                sim.set_deformation_target(v, target, strength);
            }
            ClothDeform::SnakeHook => {
                let target = live + step.grab_delta * factor;
                sim.set_deformation_target(v, target, factor);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn cloth_step_validation_rejects_unusable_input() {
        ClothStep::default().validate().unwrap();
        // A zero-radius default would be invalid; the default is 1.
        for bad in [
            ClothStep {
                radius: 0.0,
                ..ClothStep::default()
            },
            ClothStep {
                radius: -1.0,
                ..ClothStep::default()
            },
            ClothStep {
                radius: f64::NAN,
                ..ClothStep::default()
            },
            ClothStep {
                strength: f64::INFINITY,
                ..ClothStep::default()
            },
            ClothStep {
                center: DVec3::new(f64::NAN, 0.0, 0.0),
                ..ClothStep::default()
            },
            ClothStep {
                last_center: DVec3::new(0.0, f64::INFINITY, 0.0),
                ..ClothStep::default()
            },
            ClothStep {
                normal: DVec3::new(0.0, 0.0, f64::NAN),
                ..ClothStep::default()
            },
            ClothStep {
                grab_delta: DVec3::new(f64::INFINITY, 0.0, 0.0),
                ..ClothStep::default()
            },
            ClothStep {
                hardness: 1.01,
                ..ClothStep::default()
            },
            ClothStep {
                hardness: -0.01,
                ..ClothStep::default()
            },
            ClothStep {
                area_no: Some(DVec3::new(0.0, f64::NAN, 0.0)),
                ..ClothStep::default()
            },
            ClothStep {
                area_co: Some(DVec3::new(0.0, 0.0, f64::INFINITY)),
                ..ClothStep::default()
            },
        ] {
            assert!(bad.validate().is_err(), "{bad:?}");
        }
    }

    #[test]
    fn falloff_plane_uses_grab_delta_and_brush_plane_point() {
        let step = ClothStep {
            center: DVec3::new(10.0, 0.0, 0.0),
            normal: DVec3::Z,
            grab_delta: DVec3::new(0.0, 3.0, 0.0),
            area_co: Some(DVec3::new(0.0, 1.0, 0.0)),
            ..ClothStep::default()
        };
        let plane = falloff_plane(&step).expect("nonzero grab delta");
        assert!((plane.normal - DVec3::Y).length() < 1e-15);
        assert_eq!(plane.point, DVec3::new(0.0, 1.0, 0.0));
        assert!(plane.distance(DVec3::new(5.0, 3.0, 7.0)) - 2.0 < 1e-12);
        assert_eq!(plane.distance(DVec3::new(5.0, -1.0, 7.0)), 2.0);
        assert!((plane.signed_distance(DVec3::new(0.0, 2.5, 0.0)) - 1.5).abs() < 1e-12);
        assert!((plane.signed_distance(DVec3::new(0.0, -1.0, 0.0)) + 2.0).abs() < 1e-12);

        let mut zero = step;
        zero.grab_delta = DVec3::ZERO;
        assert!(falloff_plane(&zero).is_none());

        let no_plane = ClothStep {
            normal: DVec3::Z,
            ..ClothStep::default()
        };
        let (no, co) = brush_plane(&no_plane);
        assert_eq!(no, DVec3::Z);
        assert_eq!(co, DVec3::ZERO);

        let custom = ClothStep {
            area_no: Some(DVec3::X),
            area_co: Some(DVec3::Y),
            ..ClothStep::default()
        };
        assert_eq!(brush_plane(&custom), (DVec3::X, DVec3::Y));
    }
}
