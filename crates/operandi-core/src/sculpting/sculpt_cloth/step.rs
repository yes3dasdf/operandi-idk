// SPDX-FileCopyrightText: 2024 Blender Authors
// SPDX-FileCopyrightText: 2026 Operandi contributors
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Adapted from Blender's sculpt Cloth brush simulation driver
// (`source/blender/editors/sculpt_paint/mesh/sculpt_cloth.cc`:
// `do_cloth_brush`, `cloth_brush_simulation_location_get`,
// `brush_affected_nodes_gather`, `sculpt_cloth_ensure_constraints_in_simulation_area`
// and the symmetry-pass loop at commit 7f422d1ccdcf). The mirror
// conventions follow `sculpt.rs`'s `Target`. Blender is
// GPL-2.0-or-later; this module stays under that licence (see
// docs/DEPENDENCIES.md, "Blender sculpt Cloth brush settings").

//! Cloth brush stroke driver: simulation areas, symmetry passes and step
//! state (port plan CB-2).
//!
//! [`ClothStroke`] owns one cloth simulation over a mesh: its press-time
//! centre and radius, the [`ClothSettings`] fixed at the press, the
//! [`ClothMirror`] placement/symmetry, and the [`ClothSim`] itself. A stroke
//! starts with [`ClothStroke::start`] (no deformation happens at the
//! press), receives one [`ClothStep`] per pointer step from the app or a
//! test through [`ClothStroke::apply_step`], and reads back live positions
//! with [`ClothStroke::world_positions`],
//! [`ClothStroke::local_positions`] or [`ClothStroke::finish`].
//!
//! Areas follow Blender's `do_cloth_brush`:
//! - Local: a fixed sphere around the press centre with radius
//!   `initial_radius × (1 + sim_limit)`; constraints for both symmetry
//!   passes' spheres are prebuilt at the press.
//! - Global: every point, with constraints built lazily on the first step.
//! - Dynamic: a sphere around each step's cursor with radius
//!   `step.radius × (1 + sim_limit)`; constraints are added lazily as the
//!   cursor reaches new points.
//!
//! With symmetry on, each step runs the main pass and then a mirrored pass
//! through the mesh's own symmetry plane, mirroring the step's centre,
//! previous centre, view, normal, grab delta, brush-plane axes and gravity
//! direction (Blender's `*_symm` stroke-cache values).
//!
//! [`ClothSpacing`] provides the "is a step due?" check for the stroke
//! layer: CB-3 starts with one simulation step per 10 screen points of
//! pointer travel, independent of the brush radius.

use super::collider::ClothColliders;
use super::force::{ClothStep, apply_brush_forces};
use super::sim::{ClothFalloff, ClothSim};
use super::{ClothSettings, ClothSimArea};
use crate::{Mesh, Result, Symmetry};
use glam::{DMat3, DMat4, DVec3, Vec2};

/// Pointer travel between cloth steps in screen points (plan CB-3 starts
/// with 10 px, independent of the brush radius).
pub const CLOTH_STEP_SPACING: f64 = 10.0;

/// The item's placement and symmetry plane, reduced to what the cloth
/// driver needs. Mirrors points and vectors through the symmetry plane in
/// the mesh's local space and maps them back to world space, matching
/// `sculpt.rs`'s `Target`.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ClothMirror {
    world: DMat4,
    to_local: DMat4,
    linear: DMat3,
    linear_inv: DMat3,
    symmetry: Symmetry,
}

impl ClothMirror {
    /// Builds the mirror transform for `world` (local → world) and the
    /// shared symmetry setting (in local coordinates). Refuses a singular
    /// placement or an invalid symmetry.
    pub fn new(world: DMat4, symmetry: Symmetry) -> Result<Self> {
        symmetry.validate()?;
        if !world.is_finite() {
            return Err("Cloth placement must be finite".into());
        }
        let to_local = world.inverse();
        if !to_local.is_finite() {
            return Err("Cloth placement must be invertible".into());
        }
        let linear = DMat3::from_cols(
            world.x_axis.truncate(),
            world.y_axis.truncate(),
            world.z_axis.truncate(),
        );
        let linear_inv = linear.inverse();
        if !linear_inv.is_finite() {
            return Err("Cloth placement must be invertible".into());
        }
        Ok(Self {
            world,
            to_local,
            linear,
            linear_inv,
            symmetry,
        })
    }

    /// Identity placement with symmetry `symmetry`.
    pub fn identity(symmetry: Symmetry) -> Result<Self> {
        Self::new(DMat4::IDENTITY, symmetry)
    }

    /// Placement `world` with symmetry off.
    pub fn off(world: DMat4) -> Result<Self> {
        Self::new(world, Symmetry::OFF)
    }

    /// The symmetry setting.
    pub fn symmetry(&self) -> Symmetry {
        self.symmetry
    }

    /// True when symmetry is on and mirrored passes run.
    pub fn enabled(&self) -> bool {
        self.symmetry.axis.is_some()
    }

    /// The placement (local → world).
    pub fn world(&self) -> DMat4 {
        self.world
    }

    /// Mirror of world point `p` through the mesh's symmetry plane.
    pub fn mirror_point(&self, p: DVec3) -> DVec3 {
        self.world
            .transform_point3(self.symmetry.mirror(self.to_local.transform_point3(p)))
    }

    /// Mirror of world vector `d` (no offset, not normalised).
    pub fn mirror_vec(&self, d: DVec3) -> DVec3 {
        self.linear * self.symmetry.mirror_vector(self.linear_inv * d)
    }

    /// Mirror of world direction `d`, normalised.
    pub fn mirror_dir(&self, d: DVec3) -> DVec3 {
        self.mirror_vec(d).normalize_or_zero()
    }

    fn passes(&self) -> u8 {
        if self.enabled() { 2 } else { 1 }
    }

    fn mirror_step(&self, step: &ClothStep) -> ClothStep {
        if !self.enabled() {
            return *step;
        }
        ClothStep {
            center: self.mirror_point(step.center),
            last_center: self.mirror_point(step.last_center),
            view: self.mirror_dir(step.view),
            normal: self.mirror_dir(step.normal),
            grab_delta: self.mirror_vec(step.grab_delta),
            area_no: step.area_no.map(|n| self.mirror_dir(n)),
            area_co: step.area_co.map(|p| self.mirror_point(p)),
            ..*step
        }
    }
}

/// Pointer-travel gate for cloth steps (plan CB-3): a step is due once the
/// pointer has moved [`CLOTH_STEP_SPACING`] screen points from the last
/// step. Off-surface moves pause with [`ClothSpacing::lift`]; coming back
/// re-anchors with [`ClothSpacing::resume`].
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct ClothSpacing {
    last: Option<Vec2>,
}

impl ClothSpacing {
    /// Starts at `at` (the press): no step is due until the pointer moves.
    pub fn press(at: Vec2) -> Self {
        Self { last: Some(at) }
    }

    /// Pauses the stroke while off the surface.
    pub fn lift(&mut self) {
        self.last = None;
    }

    /// Re-anchors after an off-surface pause, without stepping.
    pub fn resume(&mut self, at: Vec2) {
        if self.last.is_none() {
            self.last = Some(at);
        }
    }

    /// Screen-point travel since the last step (zero when no step yet).
    pub fn travel(&self, at: Vec2) -> f64 {
        self.last.map_or(0.0, |last| (at - last).length() as f64)
    }

    /// True when the pointer has travelled far enough for a cloth step.
    pub fn needs_step(&self, at: Vec2) -> bool {
        self.travel(at) >= CLOTH_STEP_SPACING
    }

    /// Records that a step ran at the pointer position `at`.
    pub fn step_to(&mut self, at: Vec2) {
        self.last = Some(at);
    }
}

/// One Cloth brush stroke over one mesh.
pub struct ClothStroke {
    sim: ClothSim,
    mirror: ClothMirror,
    settings: ClothSettings,
    initial_center: DVec3,
    initial_radius: f64,
    /// Sorted unique points touched by the last `apply_step` (both passes).
    touched: Vec<u32>,
}

impl ClothStroke {
    /// Creates the stroke at the press: the simulation is built from
    /// `mesh` (placed by `mirror.world()`), `frozen` marks points no brush
    /// moves, and `falloff` is the press-time active falloff (or `None`
    /// for weight 1). `press` supplies the brush centre, radius, distance
    /// curve and initial settings; no point moves until
    /// [`ClothStroke::apply_step`] runs.
    ///
    /// For a Local simulation area, constraints inside the press sphere
    /// (`initial_radius × (1 + sim_limit)`) are built for every symmetry
    /// pass here, as Blender does on the first step of each pass.
    pub fn start(
        mesh: &Mesh,
        mirror: ClothMirror,
        settings: &ClothSettings,
        frozen: &[bool],
        falloff: Option<&[f64]>,
        press: &ClothStep,
    ) -> Result<Self> {
        press.validate()?;
        settings.validate()?;
        let area = ClothFalloff::new(
            settings.simulation_area,
            press.center,
            press.radius,
            settings,
        );
        let mut sim = ClothSim::new(mesh, mirror.world(), settings, frozen, falloff, area)?;
        sim.set_curve(press.curve);
        if settings.simulation_area == ClothSimArea::Local {
            let limit = press.radius * (1.0 + settings.cloth_sim_limit);
            for pass in 0..mirror.passes() {
                let center = if pass == 0 {
                    press.center
                } else {
                    mirror.mirror_point(press.center)
                };
                let area = ClothFalloff::new(ClothSimArea::Local, center, press.radius, settings);
                sim.set_area(area);
                sim.set_sim_location(center);
                sim.set_cursor_location(center);
                sim.ensure_sphere(center, limit);
            }
            sim.set_area(ClothFalloff::new(
                ClothSimArea::Local,
                press.center,
                press.radius,
                settings,
            ));
            sim.set_sim_location(press.center);
            sim.set_cursor_location(press.center);
        }
        Ok(Self {
            sim,
            mirror,
            settings: *settings,
            initial_center: press.center,
            initial_radius: press.radius,
            touched: Vec::new(),
        })
    }

    /// The underlying simulation (positions, constraints, point state).
    pub fn simulation(&self) -> &ClothSim {
        &self.sim
    }

    /// The placement and symmetry mirror used by this stroke.
    pub fn mirror(&self) -> ClothMirror {
        self.mirror
    }

    /// Sets the static world-space colliders used by collision (CB-5).
    pub fn set_colliders(&mut self, colliders: std::sync::Arc<ClothColliders>) {
        self.sim.set_colliders(colliders);
    }

    /// Replaces the simulation's live world positions, e.g. with the
    /// exact mirror-averaged points after a symmetry step (CB-3).
    pub fn store_world_positions(&mut self, world: &[DVec3]) -> Result<()> {
        self.sim.store_positions(world)
    }

    /// Live world positions.
    pub fn world_positions(&self) -> &[DVec3] {
        self.sim.positions()
    }

    /// Sorted unique points that took part in the last `apply_step`
    /// (across every symmetry pass).
    pub fn touched_points(&self) -> &[u32] {
        &self.touched
    }

    /// Live positions converted back to the target mesh's local space.
    pub fn local_positions(&self) -> Vec<DVec3> {
        self.sim.local_positions()
    }

    /// One point's live world position.
    pub fn world_position(&self, v: u32) -> Option<DVec3> {
        self.sim.world_position(v)
    }

    /// One point's live position in the target mesh's local space.
    pub fn local_position(&self, v: u32) -> Option<DVec3> {
        self.sim.local_position(v)
    }

    /// Ends the stroke and returns the final world positions.
    pub fn finish(self) -> Vec<DVec3> {
        self.sim.positions().to_vec()
    }

    /// Ends and drops the stroke without producing positions (cancel/undo
    /// restores the target from its press snapshot).
    pub fn discard(self) {}

    /// Applies one brush step: validates `step`, then runs every symmetry
    /// pass (main first, then the mirrored pass when symmetry is on).
    /// Invalid input leaves the simulation unchanged.
    pub fn apply_step(&mut self, step: &ClothStep) -> Result<()> {
        step.validate()?;
        self.touched.clear();
        for pass in 0..self.mirror.passes() {
            let mirrored = pass == 1;
            let pass_step = if mirrored {
                self.mirror.mirror_step(step)
            } else {
                *step
            };
            self.apply_pass(&pass_step, mirrored);
        }
        self.touched.sort_unstable();
        self.touched.dedup();
        Ok(())
    }

    fn apply_pass(&mut self, step: &ClothStep, mirrored: bool) {
        let area_kind = self.settings.simulation_area;
        let initial_center = if mirrored {
            self.mirror.mirror_point(self.initial_center)
        } else {
            self.initial_center
        };
        let sim_location = match area_kind {
            ClothSimArea::Local => initial_center,
            ClothSimArea::Global | ClothSimArea::Dynamic => step.center,
        };
        // Local's sphere is fixed at the press; Dynamic follows the step's
        // brush radius (e.g. pen pressure or a size drag).
        let area_radius = match area_kind {
            ClothSimArea::Local => self.initial_radius,
            ClothSimArea::Global | ClothSimArea::Dynamic => step.radius,
        };
        self.sim.set_area(ClothFalloff::new(
            area_kind,
            sim_location,
            area_radius,
            &self.settings,
        ));
        self.sim.set_sim_location(sim_location);
        self.sim.set_cursor_location(step.center);
        self.sim.set_curve(step.curve);
        let limit = match area_kind {
            ClothSimArea::Local => self.initial_radius * (1.0 + self.settings.cloth_sim_limit),
            ClothSimArea::Dynamic => step.radius * (1.0 + self.settings.cloth_sim_limit),
            ClothSimArea::Global => 0.0,
        };
        match area_kind {
            ClothSimArea::Local => {
                self.sim.ensure_and_activate_sphere(initial_center, limit);
            }
            ClothSimArea::Global => {
                self.sim.ensure_all();
                self.sim.activate_all();
            }
            ClothSimArea::Dynamic => {
                self.sim.ensure_and_activate_sphere(step.center, limit);
            }
        }
        // Blender's gravity_direction_symm: the mirrored pass simulates
        // gravity mirrored through the symmetry plane.
        let gravity = if mirrored {
            self.mirror.mirror_vec(self.sim.gravity())
        } else {
            self.sim.gravity()
        };
        apply_brush_forces(&mut self.sim, step, gravity);
        self.sim.finish_step();
        self.touched.extend_from_slice(self.sim.step_points());
    }
}

#[cfg(test)]
mod tests {
    use super::super::force::ClothStep;
    use super::super::sim::{ClothConstraintKind, ClothPointState};
    use super::super::test_support::*;
    use super::super::{ClothDeform, ClothForceFalloff};
    use super::*;
    use glam::DQuat;

    fn identity_mirror() -> ClothMirror {
        ClothMirror::identity(Symmetry::OFF).unwrap()
    }

    fn press_at(center: DVec3, radius: f64) -> ClothStep {
        ClothStep {
            center,
            radius,
            ..ClothStep::default()
        }
    }

    fn drag_step(center: DVec3, radius: f64, grab_delta: DVec3) -> ClothStep {
        ClothStep {
            center,
            last_center: center - DVec3::new(0.1, 0.0, 0.0),
            radius,
            grab_delta,
            ..ClothStep::default()
        }
    }

    fn area_settings(
        deform: ClothDeform,
        falloff: ClothForceFalloff,
        area: ClothSimArea,
    ) -> ClothSettings {
        ClothSettings {
            deform_type: deform,
            force_falloff: falloff,
            simulation_area: area,
            gravity: 0.0,
            cloth_damping: 1.0,
            cloth_sim_limit: 0.1,
            cloth_sim_falloff: 0.5,
            ..ClothSettings::default()
        }
    }

    fn start(
        mesh: &Mesh,
        mirror: ClothMirror,
        settings: &ClothSettings,
        frozen: &[bool],
        falloff: Option<&[f64]>,
        press: &ClothStep,
    ) -> ClothStroke {
        ClothStroke::start(mesh, mirror, settings, frozen, falloff, press).unwrap()
    }

    fn bits_equal(a: DVec3, b: DVec3) -> bool {
        a.x.to_bits() == b.x.to_bits()
            && a.y.to_bits() == b.y.to_bits()
            && a.z.to_bits() == b.z.to_bits()
    }

    struct ModeCase {
        mesh: Mesh,
        center: DVec3,
        radius: f64,
        probe: u32,
        untouched: &'static [u32],
    }

    fn mode_cases() -> [ModeCase; 2] {
        // grid(4) has a vertex at the origin (index 12); its +X neighbour is
        // index 13. Only points inside the Local sphere (limit 0.44) take
        // part; the corners are outside it.
        let grid_mesh = grid(4);
        let sphere_mesh = sphere();
        [
            ModeCase {
                mesh: grid_mesh,
                center: DVec3::new(0.15, 0.15, 0.0),
                radius: 0.4,
                probe: 13,
                untouched: &[0, 4, 20, 24],
            },
            ModeCase {
                mesh: sphere_mesh,
                center: DVec3::new(0.5, 0.5, 0.0),
                radius: 0.8,
                probe: 0,
                untouched: &[1, 3, 4, 5],
            },
        ]
    }

    fn expected_direction(
        mode: ClothDeform,
        falloff: ClothForceFalloff,
        center: DVec3,
        probe_pos: DVec3,
        normal: DVec3,
    ) -> DVec3 {
        match mode {
            ClothDeform::Drag | ClothDeform::Grab | ClothDeform::SnakeHook => DVec3::X,
            ClothDeform::Push => -DVec3::Z,
            ClothDeform::Inflate => normal,
            ClothDeform::PinchPoint => {
                if falloff == ClothForceFalloff::Radial {
                    (center - probe_pos).normalize_or_zero()
                } else {
                    -DVec3::X
                }
            }
            ClothDeform::PinchPerpendicular => DVec3::Y,
            ClothDeform::Expand => DVec3::ZERO,
        }
    }

    fn assert_mode_case(mode: ClothDeform, falloff: ClothForceFalloff, case: &ModeCase) {
        let settings = area_settings(mode, falloff, ClothSimArea::Local);
        let frozen = vec![false; case.mesh.vertices.len()];
        let step = drag_step(case.center, case.radius, DVec3::new(0.1, 0.0, 0.0));
        let mut stroke = start(
            &case.mesh,
            identity_mirror(),
            &settings,
            &frozen,
            None,
            &press_at(case.center, case.radius),
        );
        let before = stroke.world_positions().to_vec();
        stroke.apply_step(&step).unwrap();
        let after = stroke.world_positions().to_vec();
        for &v in case.untouched {
            assert!(
                bits_equal(before[v as usize], after[v as usize]),
                "{mode:?}/{falloff:?}: untouched point {v} moved"
            );
        }
        let probe = case.probe as usize;
        let delta = after[probe] - before[probe];
        if mode == ClothDeform::Expand {
            let tweak = stroke.simulation().rest_length_tweaks()[probe];
            assert!(
                tweak > 0.0,
                "{falloff:?}: Expand should lengthen the probe's rest length, got {tweak}"
            );
            for &v in case.untouched {
                assert_eq!(
                    stroke.simulation().rest_length_tweaks()[v as usize],
                    0.0,
                    "{falloff:?}: Expand touched point {v} outside the area"
                );
            }
            return;
        }
        assert!(
            delta.length() > 1e-6,
            "{mode:?}/{falloff:?}: probe did not move: {delta:?}"
        );
        let expected = expected_direction(
            mode,
            falloff,
            case.center,
            before[probe],
            stroke.simulation().initial_normals()[probe],
        );
        let align = (delta / delta.length()).dot(expected.normalize_or_zero());
        assert!(
            align > 0.5,
            "{mode:?}/{falloff:?}: probe moved {:?}, expected along {expected:?}",
            delta
        );
    }

    #[test]
    fn cloth_force_modes_match_expected_directions_on_grid_and_sphere() {
        let cases = mode_cases();
        let modes = [
            ClothDeform::Drag,
            ClothDeform::Push,
            ClothDeform::Grab,
            ClothDeform::PinchPoint,
            ClothDeform::PinchPerpendicular,
            ClothDeform::Inflate,
            ClothDeform::Expand,
            ClothDeform::SnakeHook,
        ];
        for mode in modes {
            for falloff in [ClothForceFalloff::Radial, ClothForceFalloff::Plane] {
                for case in &cases {
                    assert_mode_case(mode, falloff, case);
                }
            }
        }
    }

    #[test]
    fn cloth_local_area_leaves_outside_points_and_constraints_alone() {
        let mut settings = area_settings(
            ClothDeform::Drag,
            ClothForceFalloff::Radial,
            ClothSimArea::Local,
        );
        settings.gravity = 0.2;
        let mesh = grid(8);
        let frozen = vec![false; mesh.vertices.len()];
        let center = DVec3::ZERO;
        let radius = 0.25;
        let limit = radius * (1.0 + settings.cloth_sim_limit);
        let step = drag_step(center, radius, DVec3::new(0.1, 0.0, 0.0));
        let mut stroke = start(
            &mesh,
            identity_mirror(),
            &settings,
            &frozen,
            None,
            &press_at(center, radius),
        );
        let sim = stroke.simulation();
        let mut outside = 0;
        for (v, &init) in sim.initial_positions().iter().enumerate() {
            let inside = init.distance_squared(center) < limit * limit;
            let expected = if inside {
                ClothPointState::Inactive
            } else {
                ClothPointState::Uninitialized
            };
            assert_eq!(sim.point_state(v as u32), Some(expected), "point {v}");
            if !inside {
                outside += 1;
            }
        }
        assert!(outside > 0, "test needs points outside the Local sphere");
        let initial_constraints = sim.constraints().len();
        assert!(initial_constraints > 0, "Local prebuilds constraints");
        let before = stroke.world_positions().to_vec();
        for _ in 0..4 {
            stroke.apply_step(&step).unwrap();
        }
        let after = stroke.world_positions().to_vec();
        let mut moved = 0;
        for (v, &init) in mesh.vertices.iter().enumerate() {
            let inside = init.distance_squared(center) < limit * limit;
            if !inside {
                assert!(
                    bits_equal(before[v], after[v]),
                    "Local point {v} outside the sphere moved"
                );
                assert_eq!(
                    stroke.simulation().point_state(v as u32),
                    Some(ClothPointState::Uninitialized),
                    "Local built constraints for outside point {v}"
                );
            } else if !bits_equal(before[v], after[v]) {
                moved += 1;
            }
        }
        assert!(moved > 0, "Local points inside the sphere should move");
        assert_eq!(
            stroke.simulation().constraints().len(),
            initial_constraints,
            "Local constraints are built once, never rebuilt"
        );
    }

    #[test]
    fn cloth_local_area_keeps_the_press_radius_when_the_step_radius_changes() {
        let settings = area_settings(
            ClothDeform::Drag,
            ClothForceFalloff::Radial,
            ClothSimArea::Local,
        );
        let mesh = grid(8);
        let frozen = vec![false; mesh.vertices.len()];
        let center = DVec3::ZERO;
        let radius = 0.25;
        let mut stroke = start(
            &mesh,
            identity_mirror(),
            &settings,
            &frozen,
            None,
            &press_at(center, radius),
        );
        let step = drag_step(center, radius * 3.0, DVec3::new(0.1, 0.0, 0.0));
        stroke.apply_step(&step).unwrap();
        let area = stroke.simulation().area();
        assert_eq!(area.radius, radius);
        assert_eq!(area.limit(), radius * (1.0 + settings.cloth_sim_limit));
    }

    #[test]
    fn cloth_global_area_answers_over_the_whole_mesh() {
        let settings = ClothSettings {
            deform_type: ClothDeform::Expand,
            force_falloff: ClothForceFalloff::Radial,
            simulation_area: ClothSimArea::Global,
            gravity: 1.0,
            cloth_damping: 1.0,
            cloth_sim_limit: 0.1,
            cloth_sim_falloff: 0.5,
            ..ClothSettings::default()
        };
        let mesh = grid(4);
        let frozen = vec![false; mesh.vertices.len()];
        let center = DVec3::new(0.25, 0.25, 0.0);
        let step = drag_step(center, 0.1, DVec3::new(0.1, 0.0, 0.0));
        let mut stroke = start(
            &mesh,
            identity_mirror(),
            &settings,
            &frozen,
            None,
            &press_at(center, 0.1),
        );
        let before = stroke.world_positions().to_vec();
        stroke.apply_step(&step).unwrap();
        let after = stroke.world_positions().to_vec();
        assert!(
            !stroke.simulation().constraints().is_empty(),
            "Global builds constraints for the whole mesh on its first step"
        );
        for (v, (&p0, &p1)) in before.iter().zip(&after).enumerate() {
            assert_eq!(
                stroke.simulation().point_state(v as u32),
                Some(ClothPointState::Inactive),
                "point {v} should have been simulated"
            );
            assert!(
                p1.z < p0.z,
                "Global point {v} did not answer gravity: {p0:?} -> {p1:?}"
            );
        }
    }

    #[test]
    fn cloth_dynamic_area_follows_the_current_cursor() {
        let mut settings = area_settings(
            ClothDeform::Drag,
            ClothForceFalloff::Radial,
            ClothSimArea::Dynamic,
        );
        settings.use_cloth_pin_simulation_boundary = true;
        let mesh = grid(8);
        let frozen = vec![false; mesh.vertices.len()];
        let old_center = DVec3::new(-0.25, 0.0, 0.0);
        let new_center = DVec3::new(0.25, 0.0, 0.0);
        let old_probe = 38u32; // (-0.25, 0, 0)
        let new_probe = 42u32; // (0.25, 0, 0)
        let radius = 0.2;
        let step_old = drag_step(old_center, radius, DVec3::new(0.1, 0.0, 0.0));
        let mut stroke = start(
            &mesh,
            identity_mirror(),
            &settings,
            &frozen,
            None,
            &press_at(old_center, radius),
        );
        assert!(
            stroke.simulation().constraints().is_empty(),
            "Dynamic builds constraints lazily on steps"
        );
        let initial = stroke.world_positions().to_vec();
        stroke.apply_step(&step_old).unwrap();
        let after_one = stroke.world_positions().to_vec();
        assert!(
            after_one[old_probe as usize].x > initial[old_probe as usize].x + 1e-6,
            "old cursor region should move"
        );
        assert!(
            bits_equal(after_one[new_probe as usize], initial[new_probe as usize]),
            "far side should not move yet"
        );
        assert_eq!(
            stroke.simulation().point_state(new_probe),
            Some(ClothPointState::Uninitialized),
            "far side constraints are not built yet"
        );
        let constraints_after_one = stroke.simulation().constraints().len();
        assert!(
            !stroke
                .simulation()
                .constraints()
                .iter()
                .any(|c| c.kind == ClothConstraintKind::Pin),
            "Dynamic never creates boundary pins"
        );

        let step_new = drag_step(new_center, radius, DVec3::new(0.1, 0.0, 0.0));
        stroke.apply_step(&step_new).unwrap();
        let after_two = stroke.world_positions().to_vec();
        assert_eq!(
            stroke.simulation().point_state(new_probe),
            Some(ClothPointState::Inactive),
            "new cursor region gets constraints and simulates"
        );
        assert!(
            after_two[new_probe as usize].x > initial[new_probe as usize].x + 1e-6,
            "new cursor region should move"
        );
        assert!(
            bits_equal(after_two[old_probe as usize], after_one[old_probe as usize]),
            "old region is inactive while the cursor is away"
        );
        assert!(
            stroke.simulation().constraints().len() > constraints_after_one,
            "new points get constraints as the Dynamic area moves"
        );
        assert!(
            !stroke
                .simulation()
                .constraints()
                .iter()
                .any(|c| c.kind == ClothConstraintKind::Pin)
        );
    }

    #[test]
    fn cloth_symmetry_drives_both_passes_and_prebuilds_mirrored_local_constraints() {
        let settings = area_settings(
            ClothDeform::Drag,
            ClothForceFalloff::Radial,
            ClothSimArea::Local,
        );
        // grid(8) pacing keeps the two Local spheres (radius 0.35, limit
        // 0.385 around local x = ±0.375 -> world x = ±0.75) apart from the
        // symmetry plane and each other, so each probe only feels its own
        // pass.
        let mesh = grid(8);
        let frozen = vec![false; mesh.vertices.len()];
        let world = DMat4::from_scale(DVec3::splat(2.0));
        let mirror = ClothMirror::new(world, Symmetry::x()).unwrap();
        assert!(mirror.enabled());
        let center = world.transform_point3(DVec3::new(0.375, 0.0, 0.0));
        let radius = 0.35;
        let step = drag_step(center, radius, DVec3::new(0.1, 0.0, 0.0));
        let mut stroke = start(
            &mesh,
            mirror,
            &settings,
            &frozen,
            None,
            &press_at(center, radius),
        );
        let main_probe = 44u32; // local (0.5, 0, 0) -> world (1, 0, 0)
        let mirror_probe = 36u32; // local (-0.5, 0, 0) -> world (-1, 0, 0)
        let far_corner = 80u32; // local (0.5, 0.5, 0) -> world (1, 1, 0)
        assert_eq!(
            stroke.simulation().point_state(main_probe),
            Some(ClothPointState::Inactive)
        );
        assert_eq!(
            stroke.simulation().point_state(mirror_probe),
            Some(ClothPointState::Inactive),
            "mirrored Local press sphere prebuilds its constraints at the press"
        );
        assert_eq!(
            stroke.simulation().point_state(far_corner),
            Some(ClothPointState::Uninitialized)
        );
        let before = stroke.world_positions().to_vec();
        stroke.apply_step(&step).unwrap();
        let after = stroke.world_positions().to_vec();
        let main_delta = after[main_probe as usize] - before[main_probe as usize];
        let mirror_delta = after[mirror_probe as usize] - before[mirror_probe as usize];
        assert!(
            main_delta.x > 1e-6,
            "main pass moved the probe: {main_delta:?}"
        );
        assert!(
            mirror_delta.x < -1e-6,
            "mirrored pass moved the mirror probe: {mirror_delta:?}"
        );
        let expected = mirror.mirror_vec(main_delta);
        assert!(
            (mirror_delta - expected).length() < 1e-9,
            "mirrored displacement {mirror_delta:?} != {expected:?}"
        );
    }

    #[test]
    fn cloth_symmetry_mirrors_gravity_direction() {
        let settings = ClothSettings {
            deform_type: ClothDeform::Expand,
            force_falloff: ClothForceFalloff::Radial,
            simulation_area: ClothSimArea::Local,
            gravity: 1.0,
            cloth_damping: 1.0,
            cloth_sim_limit: 0.1,
            cloth_sim_falloff: 0.5,
            ..ClothSettings::default()
        };
        let mesh = free_points(&[DVec3::new(0.0, 0.0, 1.0), DVec3::new(0.0, 0.0, -1.0)]);
        let symmetry = Symmetry {
            axis: Some(2),
            ..Symmetry::OFF
        };
        let mirror = ClothMirror::identity(symmetry).unwrap();
        let center = DVec3::new(0.0, 0.0, 1.0);
        let radius = 0.5;
        let step = drag_step(center, radius, DVec3::new(0.1, 0.0, 0.0));
        let mut stroke = start(
            &mesh,
            mirror,
            &settings,
            &[false; 2],
            None,
            &press_at(center, radius),
        );
        stroke.apply_step(&step).unwrap();
        let after = stroke.world_positions();
        let moved_up = 1.0 - after[0].z;
        let moved_down = after[1].z + 1.0;
        assert!(moved_up > 1e-6, "main pass gravity should pull down");
        assert!(
            moved_down > 1e-6,
            "mirrored pass gravity should pull toward the Z symmetry plane"
        );
        assert!((moved_up - moved_down).abs() < 1e-9);
    }

    #[test]
    fn cloth_expand_lengthens_rest_lengths_and_edges() {
        let settings = area_settings(
            ClothDeform::Expand,
            ClothForceFalloff::Radial,
            ClothSimArea::Global,
        );
        let mesh = edge_mesh(DVec3::ZERO, DVec3::new(1.0, 0.0, 0.0));
        let frozen = vec![false; 2];
        let center = DVec3::new(0.5, 0.0, 0.0);
        let radius = 1.2;
        let step = drag_step(center, radius, DVec3::new(0.1, 0.0, 0.0));
        let mut stroke = start(
            &mesh,
            identity_mirror(),
            &settings,
            &frozen,
            None,
            &press_at(center, radius),
        );
        stroke.apply_step(&step).unwrap();
        let sim = stroke.simulation();
        let tweaks = sim.rest_length_tweaks();
        assert!(tweaks[0] > 0.0 && tweaks[1] > 0.0, "tweaks: {tweaks:?}");
        let structural = sim
            .constraints()
            .iter()
            .find(|c| c.kind == ClothConstraintKind::Structural)
            .copied()
            .expect("structural edge");
        let effective = structural.length + 0.5 * (tweaks[0] + tweaks[1]);
        assert!(effective > structural.length + 1e-4);
        let dist = stroke
            .world_position(0)
            .unwrap()
            .distance(stroke.world_position(1).unwrap());
        assert!(dist > 1.0 + 1e-4, "edge should lengthen, got {dist}");

        // A point beyond the radius gets no rest-length tweak.
        let grid_mesh = grid(4);
        let frozen = vec![false; grid_mesh.vertices.len()];
        let center = DVec3::ZERO;
        let radius = 0.3;
        let step = drag_step(center, radius, DVec3::new(0.1, 0.0, 0.0));
        let mut stroke = start(
            &grid_mesh,
            identity_mirror(),
            &settings,
            &frozen,
            None,
            &press_at(center, radius),
        );
        stroke.apply_step(&step).unwrap();
        let tweaks = stroke.simulation().rest_length_tweaks();
        assert!(tweaks[12] > 0.0, "centre tweak: {tweaks:?}");
        assert_eq!(tweaks[0], 0.0, "far corner tweak: {tweaks:?}");
    }

    #[test]
    fn cloth_plane_falloff_acts_only_within_reach_of_the_plane() {
        // Blender's `dist_to_plane_v3` is unsigned, so the plane falloff is
        // a slab within `radius` of the falloff plane (normalized grab
        // delta) through the brush-plane centre; points on either side
        // inside the slab move, points past its reach stay put.
        let settings = area_settings(
            ClothDeform::Drag,
            ClothForceFalloff::Plane,
            ClothSimArea::Global,
        );
        let points = [
            DVec3::new(-0.4, 0.0, 0.0),
            DVec3::new(-0.1, 0.0, 0.0),
            DVec3::new(0.1, 0.0, 0.0),
            DVec3::new(0.4, 0.0, 0.0),
        ];
        let mesh = free_points(&points);
        let frozen = vec![false; points.len()];
        let center = DVec3::ZERO;
        let radius = 0.25;
        let step = drag_step(center, radius, DVec3::new(0.1, 0.0, 0.0));
        let mut stroke = start(
            &mesh,
            identity_mirror(),
            &settings,
            &frozen,
            None,
            &press_at(center, radius),
        );
        let before = stroke.world_positions().to_vec();
        stroke.apply_step(&step).unwrap();
        let after = stroke.world_positions().to_vec();
        for v in [1usize, 2] {
            assert!(
                after[v].x > before[v].x + 1e-6,
                "point {v} near the plane should move along +X"
            );
        }
        for v in [0usize, 3] {
            assert!(
                bits_equal(before[v], after[v]),
                "point {v} beyond the plane reach moved"
            );
        }
    }

    #[test]
    fn cloth_plane_pinch_converges_toward_the_plane_from_both_sides() {
        let settings = area_settings(
            ClothDeform::PinchPoint,
            ClothForceFalloff::Plane,
            ClothSimArea::Global,
        );
        let points = [
            DVec3::new(-0.4, 0.0, 0.0),
            DVec3::new(-0.1, 0.0, 0.0),
            DVec3::new(0.1, 0.0, 0.0),
            DVec3::new(0.4, 0.0, 0.0),
        ];
        let mesh = free_points(&points);
        let frozen = vec![false; points.len()];
        let center = DVec3::ZERO;
        let radius = 0.25;
        let step = drag_step(center, radius, DVec3::new(0.1, 0.0, 0.0));
        let mut stroke = start(
            &mesh,
            identity_mirror(),
            &settings,
            &frozen,
            None,
            &press_at(center, radius),
        );
        let before = stroke.world_positions().to_vec();
        stroke.apply_step(&step).unwrap();
        let after = stroke.world_positions().to_vec();
        assert!(after[1].x > before[1].x + 1e-6, "negative side moves +X");
        assert!(after[2].x < before[2].x - 1e-6, "positive side moves -X");
        for v in [0usize, 3] {
            assert!(bits_equal(before[v], after[v]), "far point {v} moved");
        }
    }

    #[test]
    fn cloth_zero_grab_delta_skips_gravity_and_forces() {
        let settings = ClothSettings {
            deform_type: ClothDeform::Expand,
            force_falloff: ClothForceFalloff::Radial,
            simulation_area: ClothSimArea::Global,
            gravity: 1.0,
            cloth_damping: 1.0,
            cloth_sim_limit: 0.1,
            cloth_sim_falloff: 0.5,
            ..ClothSettings::default()
        };
        let points = [DVec3::ZERO, DVec3::new(0.2, 0.0, 0.0)];
        let mesh = free_points(&points);
        let frozen = vec![false; 2];
        let center = DVec3::ZERO;
        let radius = 0.5;
        let mut step = drag_step(center, radius, DVec3::ZERO);
        let mut stroke = start(
            &mesh,
            identity_mirror(),
            &settings,
            &frozen,
            None,
            &press_at(center, radius),
        );
        let before = stroke.world_positions().to_vec();
        stroke.apply_step(&step).unwrap();
        let after = stroke.world_positions().to_vec();
        for v in 0..2 {
            assert!(
                bits_equal(before[v], after[v]),
                "zero grab delta should skip gravity and forces at {v}"
            );
            assert_eq!(stroke.simulation().rest_length_tweaks()[v], 0.0);
            assert_eq!(
                stroke.simulation().point_state(v as u32),
                Some(ClothPointState::Inactive),
                "the solver still steps the active region"
            );
        }
        step.grab_delta = DVec3::new(0.1, 0.0, 0.0);
        stroke.apply_step(&step).unwrap();
        let after = stroke.world_positions();
        for (v, p) in after.iter().enumerate() {
            assert!(p.z < -1e-6, "gravity applies with a nonzero delta");
            assert!(stroke.simulation().rest_length_tweaks()[v] > 0.0);
        }
    }

    #[test]
    fn cloth_step_builds_constraints_when_none_exist() {
        let settings = area_settings(
            ClothDeform::Drag,
            ClothForceFalloff::Radial,
            ClothSimArea::Global,
        );
        let mesh = grid(2);
        let frozen = vec![false; mesh.vertices.len()];
        let center = DVec3::ZERO;
        let radius = 0.3;
        let step = drag_step(center, radius, DVec3::new(0.1, 0.0, 0.0));
        let mut stroke = start(
            &mesh,
            identity_mirror(),
            &settings,
            &frozen,
            None,
            &press_at(center, radius),
        );
        assert!(
            stroke.simulation().constraints().is_empty(),
            "Global builds no constraints at the press"
        );
        for v in 0..mesh.vertices.len() {
            assert_eq!(
                stroke.simulation().point_state(v as u32),
                Some(ClothPointState::Uninitialized)
            );
        }
        let before = stroke.world_positions()[4]; // grid(2) centre at the origin
        stroke.apply_step(&step).unwrap();
        assert!(!stroke.simulation().constraints().is_empty());
        for v in 0..mesh.vertices.len() {
            assert_eq!(
                stroke.simulation().point_state(v as u32),
                Some(ClothPointState::Inactive)
            );
        }
        let after = stroke.world_position(4).unwrap();
        assert!(
            after.x > before.x + 1e-6,
            "first step with no constraints yet should still simulate"
        );
    }

    #[test]
    fn cloth_step_curve_hardness_and_strength_shape_factors() {
        let run = |hardness: f64, strength: f64| {
            let settings = area_settings(
                ClothDeform::Drag,
                ClothForceFalloff::Radial,
                ClothSimArea::Global,
            );
            let points = [
                DVec3::ZERO,
                DVec3::new(0.25, 0.0, 0.0),
                DVec3::new(0.5, 0.0, 0.0),
            ];
            let mesh = free_points(&points);
            let center = DVec3::ZERO;
            let radius = 0.5;
            let step = ClothStep {
                hardness,
                strength,
                ..drag_step(center, radius, DVec3::new(0.1, 0.0, 0.0))
            };
            let mut stroke = start(
                &mesh,
                identity_mirror(),
                &settings,
                &[false; 3],
                None,
                &press_at(center, radius),
            );
            let before = stroke.world_positions().to_vec();
            stroke.apply_step(&step).unwrap();
            let after = stroke.world_positions().to_vec();
            (after, before)
        };
        let (soft, before) = run(0.0, 1.0);
        let (hard, _) = run(1.0, 1.0);
        let (half, _) = run(0.0, 0.5);
        let soft_mid = soft[1].x - before[1].x;
        let hard_mid = hard[1].x - before[1].x;
        let half_mid = half[1].x - before[1].x;
        assert!(soft_mid > 1e-6);
        assert!(
            hard_mid > soft_mid * 1.5,
            "hardness 1 should keep the core stronger: {hard_mid} vs {soft_mid}"
        );
        assert!(
            (half_mid - soft_mid * 0.5).abs() < 1e-12,
            "strength scales factors: {half_mid} vs {soft_mid}"
        );
        assert!(
            bits_equal(before[2], soft[2]) && bits_equal(before[2], hard[2]),
            "points at or beyond the radius stay put"
        );
    }

    #[test]
    fn cloth_protected_points_stay_put_through_forces() {
        let settings = ClothSettings {
            deform_type: ClothDeform::Drag,
            force_falloff: ClothForceFalloff::Radial,
            simulation_area: ClothSimArea::Global,
            gravity: 0.5,
            cloth_damping: 1.0,
            ..ClothSettings::default()
        };
        let mesh = grid(4);
        let n = mesh.vertices.len();
        let mut frozen = vec![false; n];
        frozen[0] = true;
        let mut weights = vec![1.0; n];
        weights[1] = 0.0;
        let center = DVec3::ZERO;
        let radius = 1.0;
        let step = drag_step(center, radius, DVec3::new(0.1, 0.0, 0.0));
        let mut stroke = start(
            &mesh,
            identity_mirror(),
            &settings,
            &frozen,
            Some(&weights),
            &press_at(center, radius),
        );
        let before = stroke.world_positions().to_vec();
        for _ in 0..4 {
            stroke.apply_step(&step).unwrap();
        }
        let after = stroke.world_positions().to_vec();
        assert!(bits_equal(before[0], after[0]), "frozen point moved");
        assert!(bits_equal(before[1], after[1]), "zero-falloff point moved");
        let moved = (0..n).filter(|&v| !bits_equal(before[v], after[v])).count();
        assert!(moved > 0, "free points should move");
    }

    #[test]
    fn cloth_stroke_validates_input_and_errors_leave_state_unchanged() {
        assert!(ClothMirror::new(DMat4::from_scale(DVec3::ZERO), Symmetry::OFF).is_err());
        let bad_symmetry = Symmetry {
            axis: Some(9),
            ..Symmetry::OFF
        };
        assert!(ClothMirror::new(DMat4::IDENTITY, bad_symmetry).is_err());

        let settings = area_settings(
            ClothDeform::Drag,
            ClothForceFalloff::Radial,
            ClothSimArea::Global,
        );
        let mesh = grid(2);
        let frozen = vec![false; mesh.vertices.len()];
        let center = DVec3::ZERO;
        let radius = 0.3;
        let press = press_at(center, radius);
        let mirror = identity_mirror();
        assert!(
            ClothStroke::start(&mesh, mirror, &settings, &[], None, &press).is_err(),
            "frozen length mismatch"
        );
        let mut bad_press = press;
        bad_press.radius = 0.0;
        assert!(ClothStroke::start(&mesh, mirror, &settings, &frozen, None, &bad_press).is_err());
        let mut bad_settings = settings;
        bad_settings.cloth_mass = 0.0;
        assert!(ClothStroke::start(&mesh, mirror, &bad_settings, &frozen, None, &press).is_err());
        let mut stroke = start(&mesh, mirror, &settings, &frozen, None, &press);
        let step = drag_step(center, radius, DVec3::new(0.1, 0.0, 0.0));
        stroke.apply_step(&step).unwrap();
        let before = stroke.world_positions().to_vec();
        let constraints = stroke.simulation().constraints().len();
        for bad in [
            ClothStep {
                radius: 0.0,
                ..step
            },
            ClothStep {
                center: DVec3::new(f64::NAN, 0.0, 0.0),
                ..step
            },
            ClothStep {
                hardness: 1.5,
                ..step
            },
        ] {
            assert!(stroke.apply_step(&bad).is_err());
            assert_eq!(stroke.world_positions(), before);
            assert_eq!(stroke.simulation().constraints().len(), constraints);
        }
    }

    #[test]
    fn cloth_spacing_requires_ten_points_of_travel() {
        let mut spacing = ClothSpacing::press(Vec2::new(0.0, 0.0));
        assert!(!spacing.needs_step(Vec2::new(9.9, 0.0)));
        assert!(spacing.needs_step(Vec2::new(10.0, 0.0)));
        assert!((spacing.travel(Vec2::new(10.0, 0.0)) - 10.0).abs() < 1e-12);
        spacing.step_to(Vec2::new(10.0, 0.0));
        assert!(!spacing.needs_step(Vec2::new(19.9, 0.0)));
        assert!(spacing.needs_step(Vec2::new(20.0, 0.0)));
        spacing.lift();
        assert!(!spacing.needs_step(Vec2::new(100.0, 0.0)));
        assert_eq!(spacing.travel(Vec2::new(100.0, 0.0)), 0.0);
        spacing.resume(Vec2::new(50.0, 0.0));
        assert!(!spacing.needs_step(Vec2::new(55.0, 0.0)));
        assert!(spacing.needs_step(Vec2::new(60.0, 0.0)));
    }

    /// CB-7 region scaling: a 24×24 local patch at the origin plus a sparse
    /// far-away cloud of `out_side³` isolated points. The cloud changes the
    /// total point count but never the simulated region.
    fn local_patch_with_far_points(out_side: usize) -> Mesh {
        let mut mesh = grid(24);
        for z in 0..out_side {
            for y in 0..out_side {
                for x in 0..out_side {
                    mesh.vertices.push(DVec3::new(
                        1000.0 + x as f64 * 0.01,
                        1000.0 + y as f64 * 0.01,
                        1000.0 + z as f64 * 0.01,
                    ));
                }
            }
        }
        mesh
    }

    fn region_step_work(area: ClothSimArea, out_side: usize) -> (u64, u64, usize, usize, usize) {
        let settings = area_settings(ClothDeform::Drag, ClothForceFalloff::Radial, area);
        let mesh = local_patch_with_far_points(out_side);
        let frozen = vec![false; mesh.vertices.len()];
        let center = DVec3::ZERO;
        let radius = 0.1;
        let step = drag_step(center, radius, DVec3::new(0.1, 0.0, 0.0));
        let mut stroke = start(
            &mesh,
            identity_mirror(),
            &settings,
            &frozen,
            None,
            &press_at(center, radius),
        );
        let (p0, b0) = stroke.simulation().sphere_work();
        for _ in 0..4 {
            stroke.apply_step(&step).unwrap();
        }
        let (p1, b1) = stroke.simulation().sphere_work();
        (
            (p1 - p0) / 4,
            (b1 - b0) / 4,
            stroke.simulation().constraints().len(),
            stroke.simulation().step_points().len(),
            stroke
                .simulation()
                .point_state(312)
                .map_or(0, |s| s as usize),
        )
    }

    #[test]
    fn cloth_region_steps_scale_with_the_region_not_the_whole_mesh() {
        // Two outside clouds of ~10k and ~104k isolated points. LOCAL and
        // DYNAMIC must inspect the same buckets, distance-test the same
        // points, own the same constraints and step the same points in both.
        for area in [ClothSimArea::Local, ClothSimArea::Dynamic] {
            let small = region_step_work(area, 22);
            let large = region_step_work(area, 47);
            assert_eq!(small.0, large.0, "{area:?}: sphere distance tests grew");
            assert_eq!(small.1, large.1, "{area:?}: buckets inspected grew");
            assert_eq!(small.2, large.2, "{area:?}: constraint count changed");
            assert_eq!(small.3, large.3, "{area:?}: step point count changed");
            assert_eq!(small.4, large.4, "{area:?}: point state changed");
            assert!(
                small.0 <= 625 && small.1 <= 8 && small.3 < 625,
                "{area:?}: work is not local: {small:?}"
            );
            assert_eq!(
                small.4, 1,
                "{area:?}: centre should be inactive after a step"
            );
            assert!(small.2 > 0 && small.3 > 0, "{area:?}: nothing simulated");
        }
    }

    #[test]
    fn cloth_stroke_positions_map_through_item_transform() {
        let settings = area_settings(
            ClothDeform::Drag,
            ClothForceFalloff::Radial,
            ClothSimArea::Global,
        );
        let local_p = DVec3::new(0.25, -0.5, 0.75);
        let mesh = point_mesh(local_p);
        let world = DMat4::from_scale_rotation_translation(
            DVec3::splat(2.0),
            DQuat::from_rotation_z(0.4),
            DVec3::new(1.0, 2.0, 3.0),
        );
        let mirror = ClothMirror::off(world).unwrap();
        let center = world.transform_point3(local_p);
        let radius = 0.5;
        let step = drag_step(center, radius, DVec3::new(0.1, 0.0, 0.0));
        let mut stroke = start(
            &mesh,
            mirror,
            &settings,
            &[false],
            None,
            &press_at(center, radius),
        );
        stroke.apply_step(&step).unwrap();
        let world_pos = stroke.world_position(0).unwrap();
        assert!(world_pos.distance(center) > 1e-6);
        let local_pos = stroke.local_position(0).unwrap();
        let to_local = world.inverse();
        assert!(local_pos.distance(to_local.transform_point3(world_pos)) < 1e-12);
        let all_local = stroke.local_positions();
        assert_eq!(all_local.len(), 1);
        assert!(all_local[0].distance(local_pos) < 1e-15);
        let live = stroke.world_positions().to_vec();
        assert_eq!(stroke.finish(), live);

        let discard = start(
            &mesh,
            mirror,
            &settings,
            &[false],
            None,
            &press_at(center, radius),
        );
        discard.discard();
    }
}
