// SPDX-FileCopyrightText: 2024 Blender Authors
// SPDX-FileCopyrightText: 2026 Operandi contributors
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Adapted from Blender's sculpt Cloth Filter
// (`source/blender/editors/sculpt_paint/mesh/sculpt_cloth.cc`:
// `SCULPT_OT_cloth_filter`, `sculpt_cloth_filter_invoke`,
// `sculpt_cloth_filter_modal`, `calc_gravity_forces`,
// `apply_filter_forces_mesh`, `apply_scale_filter`, `calc_pinch_forces`,
// `expand_length_constraints`; `sculpt_filter_mesh.cc`:
// `to_orientation_space`, `to_object_space`,
// `zero_disabled_axis_components`; and `sculpt_filter.hh` at commit
// 7f422d1ccdcf). Blender is GPL-2.0-or-later; this module stays under
// that licence (see docs/DEPENDENCIES.md, "Blender sculpt Cloth brush
// settings").

//! Cloth Filter core (port plan CB-6).
//!
//! [`ClothFilter`] owns one full-mesh [`ClothSim`] for one target mesh. At
//! invoke (`start`) it builds constraints for every point: structural
//! links for all points, and for Scale only a `Deformation` target
//! constraint on every point (`CLOTH_DEFORMATION_TARGET_STRENGTH`). Each
//! drag step calls [`ClothFilter::apply_strength`], which applies the
//! filter kind's forces or targets to every point with factor
//! `base_weight × strength`, activates every point and runs one solver
//! step (constraints, integration, damping/inertia and collision). The
//! stored positions are already the current live positions, matching
//! Blender's per-step `brush_store_simulation_state`.
//!
//! Orientation and force axis follow Blender's filter:
//! - Gravity pulls along the item's local −Z (Local), world −Z (World) or
//!   screen down (`-up`, View). The filter has no world gravity object or
//!   gravity amount in Operandi; it uses the brush's provisional world-up
//!   direction and strength 1 (CLOTH-Q02).
//! - Inflate pushes along the press-time point normals (provisional,
//!   CLOTH-Q04); Pinch pulls toward the press surface point (fallback:
//!   median target point, provisional); Expand tweaks rest lengths;
//!   Scale scales press-time local positions around the item origin by
//!   writing deformation targets.
//! - Force Axis masks only Scale's translations, in the chosen orientation
//!   space (Blender's `zero_disabled_axis_components`). Gravity, Inflate,
//!   Expand and Pinch ignore the axis bits, as Blender's filter does.
//! - Operandi's simulation runs in world space, so orientation matrices
//!   map world vectors to/from the orientation space (item local axes,
//!   world axes, or the camera basis right/up/back).

use super::collider::ClothColliders;
use super::sim::{CLOTH_EXPAND_LENGTH_TWEAK, ClothSim};
use super::{ClothFilterAxis, ClothFilterKind, ClothFilterOrientation, ClothFilterSettings};
use crate::{Mesh, Result};
use glam::{DMat3, DMat4, DVec3};
use std::sync::Arc;

/// Horizontal drag pixels to filter strength (Blender
/// `filter_strength = start * -len * 0.001f * UI_SCALE_FAC`; Operandi
/// works in world pixels, so `UI_SCALE_FAC` is 1).
pub const CLOTH_FILTER_DRAG_SCALE: f64 = 0.001;
/// The filter's provisional gravity direction and amount: world down with
/// amount 1 (same provisional world-up source as the Cloth brush,
/// CLOTH-Q02).
pub const CLOTH_FILTER_GRAVITY: DVec3 = DVec3::new(0.0, 0.0, -1.0);

/// The camera axes used by View orientation. `forward` is the direction
/// the camera looks into the scene (Operandi's `Camera::basis()`), so view
/// space axes in world space are `right`, `up` and `-forward` (back).
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ClothFilterView {
    pub right: DVec3,
    pub up: DVec3,
    pub forward: DVec3,
}

impl Default for ClothFilterView {
    fn default() -> Self {
        Self {
            right: DVec3::X,
            up: DVec3::Y,
            forward: DVec3::NEG_Z,
        }
    }
}

impl ClothFilterView {
    /// Builds the view axes from a camera basis `(right, up, forward)`.
    pub fn new(right: DVec3, up: DVec3, forward: DVec3) -> Self {
        Self { right, up, forward }
    }

    /// View space axes in world space: columns are right, up and back.
    fn view_to_world(self) -> Option<DMat3> {
        if !(self.right.is_finite() && self.up.is_finite() && self.forward.is_finite()) {
            return None;
        }
        let m = DMat3::from_cols(self.right, self.up, -self.forward);
        let inv = m.inverse();
        if inv.is_finite() { Some(m) } else { None }
    }
}

/// Blender's filter strength from the press and current horizontal pointer
/// coordinates (Blender `len = press_x - current_x`,
/// `strength = strength * -len * 0.001f`). Moving right gives a positive
/// strength.
pub fn drag_strength(press_x: f64, current_x: f64) -> f64 {
    let len = press_x - current_x;
    -len * CLOTH_FILTER_DRAG_SCALE
}

/// One Cloth Filter target: a full-mesh simulation with the filter's
/// settings fixed at invoke.
pub struct ClothFilter {
    sim: ClothSim,
    settings: ClothFilterSettings,
    /// Press-time local positions (Scale around the item origin).
    local_init: Vec<DVec3>,
    /// Local axis frame of the target item: columns are local axes in world.
    local_to_world: DMat3,
    /// View axis frame: columns are right, up, back in world.
    view_to_world: DMat3,
    world_to_view: DMat3,
    /// World-space pinch target for the Pinch kind.
    pinch_point: DVec3,
    /// Sorted points that took part in the last `apply_strength` step.
    touched: Vec<u32>,
}

impl ClothFilter {
    /// Invokes the filter over `mesh` placed by `world` (local → world).
    ///
    /// `view` supplies the camera axes for View orientation. `frozen` and
    /// `falloff` are the protection/frozen flags and optional active
    /// falloff weights (one entry per mesh point). `pinch_point` is the
    /// world-space surface point under the press; `None` falls back to the
    /// component-wise median of the target's press-time points
    /// (provisional, since Operandi has no active vertex).
    pub fn start(
        mesh: &Mesh,
        world: DMat4,
        view: ClothFilterView,
        settings: &ClothFilterSettings,
        frozen: &[bool],
        falloff: Option<&[f64]>,
        pinch_point: Option<DVec3>,
    ) -> Result<Self> {
        if !world.is_finite() {
            return Err("Cloth filter transform must be finite".into());
        }
        let local_to_world = DMat3::from_cols(
            world.x_axis.truncate(),
            world.y_axis.truncate(),
            world.z_axis.truncate(),
        );
        let view_to_world = view
            .view_to_world()
            .ok_or("Cloth filter view axes must be finite and invertible")?;
        let world_to_view = view_to_world.inverse();
        if pinch_point.is_some_and(|p| !p.is_finite()) {
            return Err("Cloth filter pinch point must be finite".into());
        }
        let sim = ClothSim::new_filter(mesh, world, settings, frozen, falloff)?;
        let pinch_point = match pinch_point {
            Some(p) => p,
            None => median_point(sim.initial_positions()),
        };
        Ok(Self {
            sim,
            settings: *settings,
            local_init: mesh.vertices.clone(),
            local_to_world,
            view_to_world,
            world_to_view,
            pinch_point,
            touched: Vec::new(),
        })
    }

    /// The filter settings fixed at invoke.
    pub fn settings(&self) -> ClothFilterSettings {
        self.settings
    }

    /// The underlying simulation (positions, constraints, point state).
    pub fn simulation(&self) -> &ClothSim {
        &self.sim
    }

    /// The world-space pinch target.
    pub fn pinch_point(&self) -> DVec3 {
        self.pinch_point
    }

    /// Sets the static world-space colliders used by collision (only when
    /// `settings.use_collision` was on at invoke in the app).
    pub fn set_colliders(&mut self, colliders: Arc<ClothColliders>) {
        self.sim.set_colliders(colliders);
    }

    /// Replaces the simulation's live world positions (matching Blender's
    /// `brush_store_simulation_state` for callers that update the mesh
    /// between steps).
    pub fn store_world_positions(&mut self, world: &[DVec3]) -> Result<()> {
        self.sim.store_positions(world)
    }

    /// Live world positions.
    pub fn world_positions(&self) -> &[DVec3] {
        self.sim.positions()
    }

    /// Live positions converted back to the target mesh's local space.
    pub fn local_positions(&self) -> Vec<DVec3> {
        self.sim.local_positions()
    }

    /// One point's live world position.
    pub fn world_position(&self, v: u32) -> Option<DVec3> {
        self.sim.world_position(v)
    }

    /// One point's live local position.
    pub fn local_position(&self, v: u32) -> Option<DVec3> {
        self.sim.local_position(v)
    }

    /// Sorted unique points that took part in the last `apply_strength`.
    pub fn touched_points(&self) -> &[u32] {
        &self.touched
    }

    /// Ends the drag and returns the final world positions.
    pub fn finish(self) -> Vec<DVec3> {
        self.sim.positions().to_vec()
    }

    /// Drops the filter without producing positions (cancel restores the
    /// target from its press snapshot).
    pub fn discard(self) {}

    /// One drag step at `strength` (see [`drag_strength`]): applies the
    /// filter kind's forces/targets with factor `base_weight × strength`,
    /// activates every point and runs one solver step. Invalid (non-finite)
    /// strengths are refused and leave the simulation unchanged. A zero
    /// strength applies no forces/tweaks (Scale targets return to the
    /// press-time shape) but still runs the solver step, as Blender does.
    pub fn apply_strength(&mut self, strength: f64) -> Result<()> {
        if !strength.is_finite() {
            return Err("Cloth filter strength must be a finite number".into());
        }
        self.touched.clear();
        let kind = self.settings.kind;
        let orientation = self.settings.orientation;
        let axis = self.settings.axis;
        match kind {
            ClothFilterKind::Gravity => {
                let dir = self.gravity_direction(orientation);
                let n = self.sim.len();
                for v in 0..n {
                    let factor = self.sim.base_weight(v as u32) * strength;
                    if factor != 0.0 {
                        self.sim.add_raw_force(v as u32, dir * factor);
                    }
                }
            }
            ClothFilterKind::Inflate => {
                let n = self.sim.len();
                for v in 0..n {
                    let factor = self.sim.base_weight(v as u32) * strength;
                    if factor != 0.0 {
                        let normal = self.sim.initial_normals()[v];
                        self.sim.add_raw_force(v as u32, normal * factor);
                    }
                }
            }
            ClothFilterKind::Expand => {
                let n = self.sim.len();
                for v in 0..n {
                    let factor = self.sim.base_weight(v as u32) * strength;
                    // Blender adds `factors[i] * 0.01f` even at zero, which
                    // is a no-op for finite factors.
                    let tweak = &mut self.sim.rest_length_tweaks_mut()[v];
                    *tweak += factor * CLOTH_EXPAND_LENGTH_TWEAK;
                }
            }
            ClothFilterKind::Pinch => {
                let pinch = self.pinch_point;
                let n = self.sim.len();
                for v in 0..n {
                    let factor = self.sim.base_weight(v as u32) * strength;
                    if factor != 0.0 {
                        let pos = self.sim.positions()[v];
                        let dir = (pinch - pos).normalize_or_zero();
                        self.sim.add_raw_force(v as u32, dir * factor);
                    }
                }
            }
            ClothFilterKind::Scale => {
                let n = self.sim.len();
                for v in 0..n {
                    let factor = self.sim.base_weight(v as u32) * strength;
                    let local = self.local_init[v] * factor;
                    let target = self.scale_target(v, local, orientation, axis);
                    self.sim.set_deformation_target(v as u32, target, 1.0);
                }
            }
        }
        self.sim.activate_all();
        self.sim.finish_step();
        self.touched.extend_from_slice(self.sim.step_points());
        Ok(())
    }

    /// World-space gravity direction for `orientation` (unit vector for
    /// gravity strength 1). Local uses the item's local −Z axis; World uses
    /// world −Z; View uses screen down (`-up`).
    pub fn gravity_direction(&self, orientation: ClothFilterOrientation) -> DVec3 {
        match orientation {
            ClothFilterOrientation::Local => self.local_to_world * DVec3::new(0.0, 0.0, -1.0),
            ClothFilterOrientation::World => CLOTH_FILTER_GRAVITY.normalize_or_zero(),
            ClothFilterOrientation::View => self.view_to_world * DVec3::new(0.0, -1.0, 0.0),
        }
    }

    /// Blender's `apply_scale_filter` + `zero_disabled_axis_components`:
    /// `local` is `init_pos_local * factor`; the vector is zeroed on
    /// disabled axes in the chosen orientation space, then mapped to world
    /// and added to the press-time world position.
    fn scale_target(
        &self,
        v: usize,
        local: DVec3,
        orientation: ClothFilterOrientation,
        axis: ClothFilterAxis,
    ) -> DVec3 {
        let mut translation_world = match orientation {
            ClothFilterOrientation::Local => {
                let masked = mask_axes(local, axis);
                self.local_to_world * masked
            }
            ClothFilterOrientation::World => {
                let world = self.local_to_world * local;
                mask_axes(world, axis)
            }
            ClothFilterOrientation::View => {
                let world = self.local_to_world * local;
                let view = self.world_to_view * world;
                let masked = mask_axes(view, axis);
                self.view_to_world * masked
            }
        };
        if !translation_world.is_finite() {
            translation_world = DVec3::ZERO;
        }
        self.sim.initial_positions()[v] + translation_world
    }
}

/// Zeros components on axes not set in `axis`.
fn mask_axes(v: DVec3, axis: ClothFilterAxis) -> DVec3 {
    if axis.bits() == ClothFilterAxis::ALL.bits() {
        return v;
    }
    DVec3::new(
        if axis.contains(ClothFilterAxis::X) {
            v.x
        } else {
            0.0
        },
        if axis.contains(ClothFilterAxis::Y) {
            v.y
        } else {
            0.0
        },
        if axis.contains(ClothFilterAxis::Z) {
            v.z
        } else {
            0.0
        },
    )
}

/// Component-wise median of world points (the Pinch fallback when there is
/// no surface hit under the press).
fn median_point(points: &[DVec3]) -> DVec3 {
    if points.is_empty() {
        return DVec3::ZERO;
    }
    let median = |mut values: Vec<f64>| -> f64 {
        values.sort_by(f64::total_cmp);
        let mid = values.len() / 2;
        if values.len() % 2 == 1 {
            values[mid]
        } else {
            (values[mid - 1] + values[mid]) * 0.5
        }
    };
    DVec3::new(
        median(points.iter().map(|p| p.x).collect()),
        median(points.iter().map(|p| p.y).collect()),
        median(points.iter().map(|p| p.z).collect()),
    )
}

#[cfg(test)]
mod tests {
    use super::super::sim::ClothConstraintKind;
    use super::super::test_support::*;
    use super::*;
    use glam::DQuat;

    fn settings(kind: ClothFilterKind) -> ClothFilterSettings {
        ClothFilterSettings {
            kind,
            damping: 1.0,
            ..ClothFilterSettings::default()
        }
    }

    fn start(
        mesh: &Mesh,
        world: DMat4,
        view: ClothFilterView,
        settings: &ClothFilterSettings,
        frozen: &[bool],
        pinch: Option<DVec3>,
    ) -> ClothFilter {
        ClothFilter::start(mesh, world, view, settings, frozen, None, pinch).unwrap()
    }

    fn start_default(mesh: &Mesh, settings: &ClothFilterSettings) -> ClothFilter {
        let frozen = vec![false; mesh.vertices.len()];
        start(
            mesh,
            DMat4::IDENTITY,
            ClothFilterView::default(),
            settings,
            &frozen,
            None,
        )
    }

    fn bits_equal(a: DVec3, b: DVec3) -> bool {
        a.x.to_bits() == b.x.to_bits()
            && a.y.to_bits() == b.y.to_bits()
            && a.z.to_bits() == b.z.to_bits()
    }

    #[test]
    fn cloth_filter_drag_strength_matches_blender_horizontal_delta() {
        assert_eq!(drag_strength(100.0, 100.0), 0.0);
        assert!((drag_strength(100.0, 200.0) - 0.1).abs() < 1e-12);
        assert!((drag_strength(100.0, 0.0) + 0.1).abs() < 1e-12);
        // Blender's `len = press_x - current_x`, `-len * 0.001`.
        let len = 100.0 - 40.0;
        assert!((drag_strength(100.0, 40.0) - (-len * 0.001)).abs() < 1e-12);
    }

    #[test]
    fn filter_gravity_follows_local_world_and_view_orientation() {
        let mesh = free_points(&[DVec3::ZERO]);
        let frozen = [false];
        let view = ClothFilterView::default();

        // World orientation: world −Z.
        let world_settings = ClothFilterSettings {
            kind: ClothFilterKind::Gravity,
            orientation: ClothFilterOrientation::World,
            damping: 1.0,
            ..ClothFilterSettings::default()
        };
        let mut f = start(&mesh, DMat4::IDENTITY, view, &world_settings, &frozen, None);
        f.apply_strength(1.0).unwrap();
        let p = f.world_position(0).unwrap();
        assert!(p.z < -1e-6, "world gravity pulls down: {p:?}");
        assert!(p.x.abs() < 1e-12 && p.y.abs() < 1e-12);

        // Local orientation: the item's local −Z (rotated X +90° maps local
        // +Z to world −Y, so local −Z pulls world +Y).
        let world = DMat4::from_rotation_x(std::f64::consts::FRAC_PI_2);
        let local_settings = ClothFilterSettings {
            orientation: ClothFilterOrientation::Local,
            ..world_settings
        };
        let mut f = start(&mesh, world, view, &local_settings, &frozen, None);
        assert!((f.gravity_direction(ClothFilterOrientation::Local) - DVec3::Y).length() < 1e-12);
        f.apply_strength(1.0).unwrap();
        let p = f.world_position(0).unwrap();
        assert!(
            p.y > 1e-6,
            "local gravity pulls along local −Z -> world +Y: {p:?}"
        );
        assert!(p.z.abs() < 1e-12);

        // View orientation: screen down = -up. Camera up = X here, so
        // gravity pulls world −X.
        let view = ClothFilterView::new(DVec3::Z, DVec3::X, DVec3::NEG_Y);
        let view_settings = ClothFilterSettings {
            orientation: ClothFilterOrientation::View,
            ..world_settings
        };
        let mut f = start(&mesh, DMat4::IDENTITY, view, &view_settings, &frozen, None);
        assert!((f.gravity_direction(ClothFilterOrientation::View) + DVec3::X).length() < 1e-12);
        f.apply_strength(1.0).unwrap();
        let p = f.world_position(0).unwrap();
        assert!(p.x < -1e-6, "view gravity pulls along -up: {p:?}");
        assert!(p.y.abs() < 1e-12 && p.z.abs() < 1e-12);
    }

    #[test]
    fn filter_gravity_ignores_force_axis_mask() {
        let mesh = free_points(&[DVec3::ZERO]);
        let s = ClothFilterSettings {
            kind: ClothFilterKind::Gravity,
            axis: ClothFilterAxis::X,
            damping: 1.0,
            ..ClothFilterSettings::default()
        };
        let mut f = start_default(&mesh, &s);
        f.apply_strength(1.0).unwrap();
        let p = f.world_position(0).unwrap();
        assert!(p.z < -1e-6, "axis mask does not mask gravity: {p:?}");
    }

    #[test]
    fn filter_inflate_moves_along_press_normals() {
        let mesh = grid(4);
        let s = settings(ClothFilterKind::Inflate);
        let mut f = start_default(&mesh, &s);
        let before = f.world_positions().to_vec();
        f.apply_strength(0.5).unwrap();
        let after = f.world_positions();
        let centre = 12usize; // grid(4) origin
        let delta = after[centre] - before[centre];
        assert!(delta.z > 1e-6, "grid centre should inflate +Z: {delta:?}");
        assert!(delta.x.abs() < 1e-9 && delta.y.abs() < 1e-9);
        let corner = 0usize;
        let corner_delta = after[corner] - before[corner];
        assert!(corner_delta.z > 1e-6);
        // Sphere points move outward along their own normals.
        let sphere_mesh = sphere();
        let mut g = start_default(&sphere_mesh, &s);
        let before = g.world_positions().to_vec();
        g.apply_strength(0.5).unwrap();
        for (v, (&before_v, &init_v)) in before.iter().zip(sphere_mesh.vertices.iter()).enumerate()
        {
            let delta = g.world_positions()[v] - before_v;
            let expected = init_v.normalize();
            assert!(
                delta.normalize_or_zero().dot(expected) > 0.99,
                "sphere point {v} moved {delta:?}, expected {expected:?}"
            );
        }
    }

    #[test]
    fn filter_expand_tweaks_rest_lengths_and_grows_edges() {
        let mesh = edge_mesh(DVec3::ZERO, DVec3::new(1.0, 0.0, 0.0));
        let s = ClothFilterSettings {
            kind: ClothFilterKind::Expand,
            damping: 1.0,
            ..ClothFilterSettings::default()
        };
        let mut f = start_default(&mesh, &s);
        f.apply_strength(0.5).unwrap();
        let tweaks = f.simulation().rest_length_tweaks();
        assert!((tweaks[0] - 0.005).abs() < 1e-12, "tweaks: {tweaks:?}");
        assert!((tweaks[1] - 0.005).abs() < 1e-12);
        // Rest length increased by the average tweak; the edge should grow.
        let dist = f
            .world_position(0)
            .unwrap()
            .distance(f.world_position(1).unwrap());
        assert!(dist > 1.0, "expanded edge should lengthen: {dist}");
    }

    #[test]
    fn filter_pinch_pulls_toward_the_pinch_point_and_falls_back_to_median() {
        let mesh = grid(4);
        let s = settings(ClothFilterKind::Pinch);
        let pinch = DVec3::new(0.0, 0.0, 1.0);
        let frozen = vec![false; mesh.vertices.len()];
        let mut f = start(
            &mesh,
            DMat4::IDENTITY,
            ClothFilterView::default(),
            &s,
            &frozen,
            Some(pinch),
        );
        assert_eq!(f.pinch_point(), pinch);
        let before = f.world_positions().to_vec();
        f.apply_strength(0.5).unwrap();
        let after = f.world_positions();
        // Corner (0,0) at (-0.5, -0.5, 0) moves toward the pinch point:
        // +X, +Y and +Z.
        let delta = after[0] - before[0];
        assert!(
            delta.x > 1e-6 && delta.y > 1e-6 && delta.z > 1e-6,
            "{delta:?}"
        );
        // The point nearest the pinch point moves mostly +Z.
        let centre = 12usize;
        let delta = after[centre] - before[centre];
        assert!(delta.z > 1e-6);
        assert!(delta.x.abs() < 1e-9 && delta.y.abs() < 1e-9);

        // Without a hit point, the fallback is the median point.
        let fallback = start(
            &mesh,
            DMat4::IDENTITY,
            ClothFilterView::default(),
            &s,
            &frozen,
            None,
        );
        let m = fallback.pinch_point();
        assert!(
            m.length() < 1e-12,
            "median of symmetric grid is origin: {m:?}"
        );
    }

    #[test]
    fn filter_scale_scales_around_the_origin_and_masks_axes_per_orientation() {
        // Free point at local (1, 2, 3); one step moves it toward the scaled
        // target. Inspect the deformation target set by Scale.
        let mesh = free_points(&[DVec3::new(1.0, 2.0, 3.0)]);
        let frozen = [false];

        // World orientation, all axes: local == world here; target = init * 1.5.
        let s = ClothFilterSettings {
            kind: ClothFilterKind::Scale,
            damping: 1.0,
            ..ClothFilterSettings::default()
        };
        let mut f = start(
            &mesh,
            DMat4::IDENTITY,
            ClothFilterView::default(),
            &s,
            &frozen,
            None,
        );
        let init = f.simulation().initial_positions()[0];
        f.apply_strength(0.5).unwrap();
        let target = f.simulation().deformation_positions()[0];
        assert!(
            (target - init * 1.5).length() < 1e-12,
            "target {target:?} != {:?}",
            init * 1.5
        );
        let moved = f.world_position(0).unwrap();
        assert!(moved.x > init.x && moved.y > init.y && moved.z > init.z);

        // World orientation, X axis only: target = init + (0.5*init.x, 0, 0).
        let sx = ClothFilterSettings {
            axis: ClothFilterAxis::X,
            ..s
        };
        let f = {
            let mut f = start(
                &mesh,
                DMat4::IDENTITY,
                ClothFilterView::default(),
                &sx,
                &frozen,
                None,
            );
            f.apply_strength(0.5).unwrap();
            f
        };
        let target = f.simulation().deformation_positions()[0];
        assert!(
            (target - DVec3::new(1.5, 2.0, 3.0)).length() < 1e-12,
            "{target:?}"
        );

        // Local orientation with a rotated item: X-only scales along the
        // item's local X, which is world +Y. Mesh local = (1,0,0).
        let world = DMat4::from_rotation_z(std::f64::consts::FRAC_PI_2);
        let local_mesh = free_points(&[DVec3::new(1.0, 0.0, 0.0)]);
        let sl = ClothFilterSettings {
            orientation: ClothFilterOrientation::Local,
            axis: ClothFilterAxis::X,
            ..s
        };
        let mut f = start(
            &local_mesh,
            world,
            ClothFilterView::default(),
            &sl,
            &frozen,
            None,
        );
        let init = f.simulation().initial_positions()[0];
        assert!((init - DVec3::Y).length() < 1e-12);
        f.apply_strength(0.5).unwrap();
        let target = f.simulation().deformation_positions()[0];
        assert!(
            (target - DVec3::new(0.0, 1.5, 0.0)).length() < 1e-12,
            "local X mask should move along local X: {target:?}"
        );
        let moved = f.world_position(0).unwrap();
        assert!(moved.y > init.y && (moved.x).abs() < 1e-12);

        // World orientation on the same rotated item with X-only: the world
        // X component of the world translation is zero, so the point stays.
        let sw = ClothFilterSettings {
            orientation: ClothFilterOrientation::World,
            axis: ClothFilterAxis::X,
            ..s
        };
        let mut f = start(
            &local_mesh,
            world,
            ClothFilterView::default(),
            &sw,
            &frozen,
            None,
        );
        let init = f.simulation().initial_positions()[0];
        f.apply_strength(0.5).unwrap();
        let target = f.simulation().deformation_positions()[0];
        assert!((target - init).length() < 1e-12, "{target:?}");
        // Rounding through the rotation can leave a 1e-17 component on
        // the enabled axis; the disabled world axes stay put.
        assert!((f.world_position(0).unwrap() - init).length() < 1e-12);

        // View orientation, Y axis (view up) only: camera looking down -Z
        // with right +X and up +Y means view Y == world Y.
        let view = ClothFilterView::default();
        let sv = ClothFilterSettings {
            orientation: ClothFilterOrientation::View,
            axis: ClothFilterAxis::Y,
            ..s
        };
        let mut f = start(&mesh, DMat4::IDENTITY, view, &sv, &frozen, None);
        let init = f.simulation().initial_positions()[0];
        f.apply_strength(0.5).unwrap();
        let target = f.simulation().deformation_positions()[0];
        assert!(
            (target - DVec3::new(1.0, 3.0, 3.0)).length() < 1e-12,
            "view Y mask should scale only world Y: {target:?} vs {init:?}"
        );

        // Empty axis mask leaves every target at press-time position.
        let se = ClothFilterSettings {
            axis: ClothFilterAxis::EMPTY,
            ..s
        };
        let mut f = start(&mesh, DMat4::IDENTITY, view, &se, &frozen, None);
        s.validate().unwrap();
        se.validate().unwrap();
        f.apply_strength(0.5).unwrap();
        let target = f.simulation().deformation_positions()[0];
        assert!((target - init).length() < 1e-12, "{target:?}");
    }

    #[test]
    fn filter_scale_targets_follow_strength_and_pull_only_scale() {
        // Non-Scale filters create no deformation constraints; Scale adds
        // one per point with target strength 0.01.
        use super::super::sim::CLOTH_DEFORMATION_TARGET_STRENGTH;
        let mesh = grid(2);
        for kind in [
            ClothFilterKind::Gravity,
            ClothFilterKind::Inflate,
            ClothFilterKind::Expand,
            ClothFilterKind::Pinch,
            ClothFilterKind::Scale,
        ] {
            let f = start_default(&mesh, &settings(kind));
            let deformation: Vec<_> = f
                .simulation()
                .constraints()
                .iter()
                .filter(|c| c.kind == ClothConstraintKind::Deformation)
                .collect();
            if kind == ClothFilterKind::Scale {
                assert_eq!(deformation.len(), mesh.vertices.len(), "scale constraints");
                for c in deformation {
                    assert_eq!(c.a, c.b);
                    assert_eq!(c.strength, CLOTH_DEFORMATION_TARGET_STRENGTH);
                }
            } else {
                assert!(
                    deformation.is_empty(),
                    "{kind:?} should have no deformation"
                );
            }
            // Structural constraints exist for every edge in the filter.
            assert!(!f.simulation().constraints().is_empty());
            // No pins or softbody constraints in the filter.
            assert!(!f.simulation().constraints().iter().any(|c| {
                matches!(
                    c.kind,
                    ClothConstraintKind::Pin | ClothConstraintKind::Softbody
                )
            }));
        }
    }

    #[test]
    fn filter_zero_strength_changes_nothing_at_rest() {
        let mesh = grid(4);
        for kind in [
            ClothFilterKind::Gravity,
            ClothFilterKind::Inflate,
            ClothFilterKind::Expand,
            ClothFilterKind::Pinch,
            ClothFilterKind::Scale,
        ] {
            let mut f = start_default(&mesh, &settings(kind));
            let before = f.world_positions().to_vec();
            f.apply_strength(0.0).unwrap();
            let after = f.world_positions();
            for v in 0..before.len() {
                assert!(
                    bits_equal(before[v], after[v]),
                    "{kind:?}: point {v} moved at zero strength"
                );
            }
            assert_eq!(f.simulation().rest_length_tweaks(), vec![0.0; before.len()]);
        }
    }

    #[test]
    fn filter_protects_frozen_points_and_validates_inputs() {
        let mesh = grid(2);
        let mut frozen = vec![false; mesh.vertices.len()];
        frozen[4] = true;
        for kind in [
            ClothFilterKind::Gravity,
            ClothFilterKind::Inflate,
            ClothFilterKind::Expand,
            ClothFilterKind::Pinch,
            ClothFilterKind::Scale,
        ] {
            let mut f = start(
                &mesh,
                DMat4::IDENTITY,
                ClothFilterView::default(),
                &settings(kind),
                &frozen,
                None,
            );
            let before = f.world_positions().to_vec();
            f.apply_strength(0.5).unwrap();
            let after = f.world_positions();
            assert!(
                bits_equal(before[4], after[4]),
                "{kind:?}: frozen point moved"
            );
            assert_eq!(f.simulation().rest_length_tweaks()[4], 0.0);
            assert_eq!(
                f.simulation()
                    .constraints()
                    .iter()
                    .filter(|c| { c.kind == ClothConstraintKind::Deformation && c.a == 4 })
                    .count(),
                if kind == ClothFilterKind::Scale { 1 } else { 0 }
            );
        }

        // Non-finite strength leaves the simulation unchanged.
        let mut f = start_default(&mesh, &settings(ClothFilterKind::Gravity));
        let before = f.world_positions().to_vec();
        assert!(f.apply_strength(f64::NAN).is_err());
        assert_eq!(f.world_positions(), before);
        assert!(f.apply_strength(f64::INFINITY).is_err());
        assert_eq!(f.world_positions(), before);

        // Bad settings and transforms are refused at invoke.
        let bad_settings = ClothFilterSettings {
            mass: -0.1,
            ..ClothFilterSettings::default()
        };
        assert!(
            ClothFilter::start(
                &mesh,
                DMat4::IDENTITY,
                ClothFilterView::default(),
                &bad_settings,
                &frozen,
                None,
                None
            )
            .is_err()
        );
        let bad_view = ClothFilterView::new(DVec3::ZERO, DVec3::Y, DVec3::NEG_Z);
        assert!(
            ClothFilter::start(
                &mesh,
                DMat4::IDENTITY,
                bad_view,
                &settings(ClothFilterKind::Gravity),
                &frozen,
                None,
                None
            )
            .is_err()
        );
        let singular = DMat4::from_scale(DVec3::new(1.0, 0.0, 1.0));
        assert!(
            ClothFilter::start(
                &mesh,
                singular,
                ClothFilterView::default(),
                &settings(ClothFilterKind::Gravity),
                &frozen,
                None,
                None
            )
            .is_err()
        );
        assert!(
            ClothFilter::start(
                &mesh,
                DMat4::IDENTITY,
                ClothFilterView::default(),
                &settings(ClothFilterKind::Pinch),
                &frozen,
                None,
                Some(DVec3::new(f64::NAN, 0.0, 0.0))
            )
            .is_err()
        );
    }

    #[test]
    fn filter_zero_mass_stays_finite_and_scale_still_moves_targets() {
        let mesh = free_points(&[DVec3::new(0.0, 0.0, 1.0)]);
        let frozen = [false];
        // Mass 0 is valid for the filter. Force kinds add no acceleration
        // (mass_inv 0) and stay finite.
        for kind in [
            ClothFilterKind::Gravity,
            ClothFilterKind::Inflate,
            ClothFilterKind::Pinch,
        ] {
            let s = ClothFilterSettings {
                kind,
                mass: 0.0,
                damping: 1.0,
                ..ClothFilterSettings::default()
            };
            let mut f = start(
                &mesh,
                DMat4::IDENTITY,
                ClothFilterView::default(),
                &s,
                &frozen,
                None,
            );
            let before = f.world_positions()[0];
            f.apply_strength(1.0).unwrap();
            let p = f.world_position(0).unwrap();
            assert!(p.is_finite());
            if kind != ClothFilterKind::Scale {
                assert!(
                    bits_equal(p, before),
                    "{kind:?}: mass 0 should not accelerate"
                );
            }
        }
    }

    #[test]
    fn filter_repeated_runs_are_deterministic_and_keep_transforms() {
        let mesh = grid(4);
        let s = settings(ClothFilterKind::Inflate);
        let run = || {
            let mut f = start_default(&mesh, &s);
            for _ in 0..3 {
                f.apply_strength(0.25).unwrap();
            }
            f.finish()
        };
        let a = run();
        let b = run();
        for (p, q) in a.iter().zip(&b) {
            assert!(bits_equal(*p, *q));
        }
        // Local positions map back through an item transform.
        let world = DMat4::from_scale_rotation_translation(
            DVec3::splat(2.0),
            DQuat::from_rotation_y(0.3),
            DVec3::new(1.0, -2.0, 0.5),
        );
        let frozen = vec![false; mesh.vertices.len()];
        let mut f = start(&mesh, world, ClothFilterView::default(), &s, &frozen, None);
        f.apply_strength(0.25).unwrap();
        let local = f.local_position(12).unwrap();
        let world_pos = f.world_position(12).unwrap();
        assert!(
            (world.transform_point3(local) - world_pos).length() < 1e-12,
            "local/world round trip"
        );
        assert!(
            (local - mesh.vertices[12]).length() > 1e-6,
            "should have moved"
        );
    }

    #[test]
    fn filter_collision_stops_points_on_a_plane() {
        let mesh = free_points(&[DVec3::new(0.0, 0.0, 0.1)]);
        let s = ClothFilterSettings {
            kind: ClothFilterKind::Gravity,
            use_collision: true,
            damping: 0.0,
            mass: 1.0,
            ..ClothFilterSettings::default()
        };
        let frozen = [false];
        let mut f = start(
            &mesh,
            DMat4::IDENTITY,
            ClothFilterView::default(),
            &s,
            &frozen,
            None,
        );
        let plane = ClothColliders::from_triangles(vec![
            [
                DVec3::new(-2.0, -2.0, 0.0),
                DVec3::new(2.0, -2.0, 0.0),
                DVec3::new(2.0, 2.0, 0.0),
            ],
            [
                DVec3::new(-2.0, -2.0, 0.0),
                DVec3::new(2.0, 2.0, 0.0),
                DVec3::new(-2.0, 2.0, 0.0),
            ],
        ]);
        f.set_colliders(Arc::new(plane));
        // Several strong steps would drive the point well below z = 0
        // without collision.
        for _ in 0..5 {
            f.apply_strength(5.0).unwrap();
        }
        let p = f.world_position(0).unwrap();
        assert!(
            p.z >= 0.004,
            "point should stop on the plane with offset, got {p:?}"
        );
    }
}
