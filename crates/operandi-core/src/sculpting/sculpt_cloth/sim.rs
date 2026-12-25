// SPDX-FileCopyrightText: 2024 Blender Authors
// SPDX-FileCopyrightText: 2026 Operandi contributors
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Adapted from Blender's sculpt Cloth simulation
// (`source/blender/editors/sculpt_paint/mesh/sculpt_cloth.cc` and `.hh` at
// commit 7f422d1ccdcf). Blender is GPL-2.0-or-later; this module stays
// under that licence (see docs/DEPENDENCIES.md, "Blender sculpt Cloth
// brush settings").

//! Point-mesh PBD simulation core for the Cloth brush and Cloth Filter
//! (port plan CB-1, extended by CB-2).
//!
//! `ClothSim` owns the per-point solver arrays, constraints and point
//! buckets for one target mesh in world space. It is deliberately free of
//! sculpt stroke and UI state: the app and stroke layer map world results
//! back to item-local points (`local_positions`) and feed forces/targets
//! into it. Lazy constraint building and region activation use a spatial
//! bucket index instead of Blender's PBVH leaves.
//!
//! CB-2 adds the per-step context (current radius, simulation/cursor
//! locations, force falloff mode and distance curve) and Blender's exact
//! constraint-creation scope: structural/softbody constraints only inside
//! the Local limit sphere, Grab radial strength from the distance curve,
//! Grab plane/Snake Hook deformation strengths and the pin boundary
//! falloff. Force rules, falloff factors and the step/area/symmetry driver
//! live in `force.rs` and `step.rs`. Collision is a no-op hook until CB-5.

use super::collider::{ClothColliders, resolve_collision};
use super::{
    ClothDeform, ClothFilterKind, ClothFilterSettings, ClothForceFalloff, ClothSettings,
    ClothSimArea,
};
use crate::fxhash::{FxHashMap, FxHashSet};
use crate::sculpt_blender::curve::Curve;
use crate::{Mesh, Result};
use glam::{DMat4, DVec3};
use std::sync::Arc;

/// Blender `CLOTH_SIMULATION_ITERATIONS` (`sculpt_cloth.cc`).
pub const CLOTH_SIMULATION_ITERATIONS: usize = 5;
/// Blender `CLOTH_SOLVER_DISPLACEMENT_FACTOR`.
pub const CLOTH_SOLVER_DISPLACEMENT_FACTOR: f64 = 0.6;
/// Blender `CLOTH_SIMULATION_TIME_STEP`.
pub const CLOTH_SIMULATION_TIME_STEP: f64 = 0.01;
/// Blender `CLOTH_DEFORMATION_SNAKEHOOK_STRENGTH`.
pub const CLOTH_DEFORMATION_SNAKEHOOK_STRENGTH: f64 = 0.35;
/// Blender `CLOTH_DEFORMATION_TARGET_STRENGTH`.
pub const CLOTH_DEFORMATION_TARGET_STRENGTH: f64 = 0.01;
/// Blender `CLOTH_DEFORMATION_GRAB_STRENGTH`.
pub const CLOTH_DEFORMATION_GRAB_STRENGTH: f64 = 0.1;
/// Blender `expand_length_constraints`: rest-length tweak per unit factor.
pub const CLOTH_EXPAND_LENGTH_TWEAK: f64 = 0.01;
/// Target points per spatial bucket. Blender's PBVH leaf limit is 2500
/// (`MESH_LEAF_LIMIT`); 128 points of surface occupancy lands near that on
/// large meshes while keeping small meshes in one bucket.
const CLOTH_BUCKET_TARGET_POINTS: usize = 128;

type ClothCell = (i32, i32, i32);

/// Blender `SCULPT_CLOTH_NODE_*`: whether a point's constraints exist and
/// whether it takes part in the current step.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ClothPointState {
    /// Constraints have not been built for this point yet.
    Uninitialized,
    /// Constraints exist but the point is not simulated this step.
    Inactive,
    /// Constraints exist and the point is simulated this step.
    Active,
}

/// Blender `ConstraintType`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ClothConstraintKind {
    /// Rest length between two mesh points.
    Structural,
    /// Pull toward the point's editable `deformation_pos`.
    Deformation,
    /// Blend toward the editable `softbody_pos` (plasticity).
    Softbody,
    /// Pull toward the press-time `init_pos`.
    Pin,
}

/// One PBD constraint (Blender `LengthConstraint`). Point constraints
/// (`Deformation`, `Softbody`, `Pin`) store `a == b` and `length == 0`.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ClothConstraint {
    pub kind: ClothConstraintKind,
    pub a: u32,
    pub b: u32,
    /// Rest length for `Structural`; zero for the point constraints.
    pub length: f64,
    /// Blender `constraint.strength`.
    pub strength: f64,
}

/// The simulation area and its falloff (Blender
/// `cloth_brush_simulation_falloff_get`, `sculpt_cloth.cc`).
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ClothFalloff {
    /// Local (fixed press sphere), Global (every point) or Dynamic (moving
    /// brush sphere). Only Local and Dynamic use the sphere fields.
    pub area: ClothSimArea,
    /// Sphere centre in world space.
    pub location: DVec3,
    /// Brush radius in world metres.
    pub radius: f64,
    /// `ClothSettings::cloth_sim_limit`: the limit radius is
    /// `radius * (1 + sim_limit)`.
    pub sim_limit: f64,
    /// `ClothSettings::cloth_sim_falloff`: share of the limit over which
    /// the weight smoothsteps from 1 to 0.
    pub sim_falloff: f64,
}

impl ClothFalloff {
    /// Builds the area descriptor from cloth settings.
    pub fn new(area: ClothSimArea, location: DVec3, radius: f64, settings: &ClothSettings) -> Self {
        Self {
            area,
            location,
            radius,
            sim_limit: settings.cloth_sim_limit,
            sim_falloff: settings.cloth_sim_falloff,
        }
    }

    /// Blender's simulation limit radius: `radius * (1 + sim_limit)`.
    pub fn limit(&self) -> f64 {
        self.radius * (1.0 + self.sim_limit)
    }

    /// Radius where the smoothstep falloff starts:
    /// `radius * (1 + sim_limit * sim_falloff)`.
    pub fn falloff_start(&self) -> f64 {
        self.radius * (1.0 + self.sim_limit * self.sim_falloff)
    }

    /// The simulation weight at world point `p`: 1 inside the falloff
    /// start, smoothstep (`3p² − 2p³`) down to 0 at the limit, 0 outside.
    /// Global returns 1 everywhere. Degenerate radii and widths are safe.
    pub fn weight(&self, p: DVec3) -> f64 {
        if self.area == ClothSimArea::Global {
            return 1.0;
        }
        let distance = (p - self.location).length();
        if !distance.is_finite() {
            return 0.0;
        }
        let limit = self.limit();
        let start = self.falloff_start();
        if distance > limit {
            return 0.0;
        }
        if distance < start {
            return 1.0;
        }
        let width = limit - start;
        if !width.is_finite() || width <= 0.0 {
            // No smoothstep zone (sim_falloff == 1 or a zero radius).
            return if distance <= limit { 1.0 } else { 0.0 };
        }
        let p = (1.0 - (distance - start) / width).clamp(0.0, 1.0);
        3.0 * p * p - 2.0 * p * p * p
    }
}

/// Structural, deformation, softbody and pin constraints over one point
/// mesh, in world space, with Blender's PBD solver and integration.
#[derive(Clone)]
pub struct ClothSim {
    // Press-time inputs.
    init_pos: Vec<DVec3>,
    init_no: Vec<DVec3>,
    /// 0 for frozen/protected points, else the active falloff weight.
    base_weight: Vec<f64>,
    neighbors: Vec<Vec<u32>>,
    to_local: DMat4,
    // Live state.
    pos: Vec<DVec3>,
    prev_pos: Vec<DVec3>,
    last_iteration_pos: Vec<DVec3>,
    acceleration: Vec<DVec3>,
    deformation_pos: Vec<DVec3>,
    deformation_strength: Vec<f64>,
    rest_length_tweak: Vec<f64>,
    softbody_pos: Vec<DVec3>,
    // Constraints: each point owns a contiguous range, built once lazily.
    constraints: Vec<ClothConstraint>,
    owned: Vec<(u32, u32)>,
    created_edges: FxHashSet<(u32, u32)>,
    state: Vec<ClothPointState>,
    active_points: Vec<u32>,
    /// The points of the last finished step, kept after `active_points`
    /// is cleared so the stroke layer updates only those target points.
    step_points: Vec<u32>,
    /// Points still waiting for lazy constraint construction; `ensure_*`
    /// become O(1) once every point is initialized.
    uninitialized: usize,
    // Spatial point buckets for region activation and lazy constraints.
    buckets: Vec<Vec<u32>>,
    bucket_cells: Vec<ClothCell>,
    bucket_cell_ids: FxHashMap<ClothCell, u32>,
    cell_inv: f64,
    // Reused between region queries so a step allocates nothing.
    sphere_points: Vec<u32>,
    bucket_scratch: Vec<u32>,
    /// Deterministic work counters for the region-scaling tests (CB-7):
    /// points distance-tested and buckets inspected by sphere queries.
    #[cfg(test)]
    sphere_points_checked: u64,
    #[cfg(test)]
    sphere_buckets_checked: u64,
    // Solver settings, fixed for the life of the simulation.
    mass: f64,
    mass_inv: f64,
    damping: f64,
    softbody_strength: f64,
    deform_type: ClothDeform,
    pin_boundary: bool,
    gravity: DVec3,
    area: ClothFalloff,
    /// Force falloff mode fixed at creation (CB-2 constraint strengths).
    force_falloff: ClothForceFalloff,
    /// Brush radius at the press: Local constraint scope, pin boundary and
    /// the Grab radial deformation radius use this radius.
    initial_radius: f64,
    /// `cloth_brush_simulation_location_get`: Local keeps the press
    /// location, Global/Dynamic use the current cursor. Constraint creation
    /// measures Grab's radial scope from it.
    sim_location: DVec3,
    /// `location_symm`: the current pass's cursor in world space; the pin
    /// boundary falloff is measured around it with `initial_radius`.
    cursor_location: DVec3,
    /// Distance falloff curve (Blender `curve_distance_falloff_preset`) for
    /// Grab radial deformation constraint strengths. CB-2 passes it from the
    /// step input (provisional default `Curve::Smooth`).
    curve: Curve,
    /// Static world-space colliders gathered at the stroke press (CB-5);
    /// empty when Use Collision is off.
    colliders: Arc<ClothColliders>,
    /// True for the Cloth Filter (CB-6): no brush deformation constraints,
    /// no pin boundary, all-point structural scope and optional all-point
    /// deformation targets (Scale).
    filter_mode: bool,
    /// True when the filter kind needs deformation target constraints
    /// (Scale only; Blender `needs_deform_coords`).
    filter_deform: bool,
}

/// Fixed solver parameters captured when a simulation is created.
struct SimParams {
    mass: f64,
    damping: f64,
    softbody_strength: f64,
    deform_type: ClothDeform,
    pin_boundary: bool,
    gravity: DVec3,
    force_falloff: ClothForceFalloff,
    filter_mode: bool,
    filter_deform: bool,
}

impl ClothSim {
    /// Creates the simulation for `mesh` placed by `world` (local → world).
    ///
    /// `frozen` marks points no brush moves (protected, locked, hidden or
    /// falloff-excluded, SC-03/SC-72/SC-73); `falloff` is the active
    /// falloff weight at the press (`StrokeSetup::falloff`), or `None` for
    /// weight 1. Both must have one entry per mesh point. The mesh is
    /// copied into solver arrays; simulation positions are world-space.
    pub fn new(
        mesh: &Mesh,
        world: DMat4,
        settings: &ClothSettings,
        frozen: &[bool],
        falloff: Option<&[f64]>,
        area: ClothFalloff,
    ) -> Result<Self> {
        settings.validate()?;
        let params = SimParams {
            mass: settings.cloth_mass,
            damping: settings.cloth_damping,
            softbody_strength: settings.cloth_constraint_softbody_strength,
            deform_type: settings.deform_type,
            pin_boundary: settings.use_cloth_pin_simulation_boundary,
            // World up is +Z; gravity pulls down along −Z (plan §1, Blender
            // `gravity_direction = {0, 0, 1}`, `sculpt_cloth.cc`).
            gravity: DVec3::new(0.0, 0.0, -settings.gravity),
            force_falloff: settings.force_falloff,
            filter_mode: false,
            filter_deform: false,
        };
        Self::build(mesh, world, &params, frozen, falloff, area)
    }

    /// Creates the simulation for one Cloth Filter target (CB-6,
    /// Blender `SCULPT_OT_cloth_filter`): mass and damping from
    /// [`ClothFilterSettings`], no softbody plasticity, no pin boundary,
    /// Global area and all-point constraints; Scale (the only deformation
    /// filter) gets a deformation target constraint on every point
    /// (`CLOTH_DEFORMATION_TARGET_STRENGTH`).
    pub fn new_filter(
        mesh: &Mesh,
        world: DMat4,
        settings: &ClothFilterSettings,
        frozen: &[bool],
        falloff: Option<&[f64]>,
    ) -> Result<Self> {
        settings.validate()?;
        let area = ClothFalloff {
            area: ClothSimArea::Global,
            location: DVec3::ZERO,
            radius: 1.0,
            sim_limit: 0.0,
            sim_falloff: 0.0,
        };
        let params = SimParams {
            mass: settings.mass,
            damping: settings.damping,
            softbody_strength: 0.0,
            // Unused in filter mode; keep the default for field invariants.
            deform_type: ClothDeform::Drag,
            pin_boundary: false,
            gravity: DVec3::ZERO,
            force_falloff: ClothForceFalloff::Radial,
            filter_mode: true,
            filter_deform: settings.kind == ClothFilterKind::Scale,
        };
        let mut sim = Self::build(mesh, world, &params, frozen, falloff, area)?;
        // Blender's filter invoke builds constraints for every point up
        // front (`ensure_nodes_constraints` with `FLT_MAX`) before the
        // first drag step activates them.
        sim.ensure_all();
        Ok(sim)
    }

    fn build(
        mesh: &Mesh,
        world: DMat4,
        params: &SimParams,
        frozen: &[bool],
        falloff: Option<&[f64]>,
        area: ClothFalloff,
    ) -> Result<Self> {
        if !(area.radius.is_finite() && area.radius >= 0.0 && area.location.is_finite()) {
            return Err("Cloth simulation area must be finite with a non-negative radius".into());
        }
        let n = mesh.vertices.len();
        if frozen.len() != n {
            return Err("Cloth frozen flags must match the mesh points".into());
        }
        if let Some(weights) = falloff {
            if weights.len() != n {
                return Err("Cloth falloff weights must match the mesh points".into());
            }
            if weights.iter().any(|w| !w.is_finite()) {
                return Err("Cloth falloff weights must be finite numbers".into());
            }
        }
        if !world.is_finite() {
            return Err("Cloth transform must be finite".into());
        }
        let to_local = world.inverse();
        if !to_local.is_finite() {
            return Err("Cloth transform must be invertible".into());
        }
        let init_pos: Vec<DVec3> = mesh
            .vertices
            .iter()
            .map(|&p| world.transform_point3(p))
            .collect();
        if init_pos.iter().any(|p| !p.is_finite()) {
            return Err("Cloth points must be finite".into());
        }
        let init_no = press_normals(mesh, &init_pos, world.determinant());
        let base_weight: Vec<f64> = (0..n)
            .map(|i| {
                if frozen[i] {
                    0.0
                } else {
                    match falloff {
                        Some(weights) => {
                            let w = weights[i];
                            if w.is_finite() {
                                w.clamp(0.0, 1.0)
                            } else {
                                0.0
                            }
                        }
                        None => 1.0,
                    }
                }
            })
            .collect();
        let neighbors = adjacency(mesh, n);
        let (buckets, bucket_cells, bucket_cell_ids, cell_inv) = build_buckets(&init_pos);
        let mass_inv = if params.mass > 0.0 && params.mass.is_finite() {
            1.0 / params.mass
        } else {
            0.0
        };
        let initial_radius = area.radius;
        let area_location = area.location;
        Ok(Self {
            pos: init_pos.clone(),
            prev_pos: init_pos.clone(),
            last_iteration_pos: init_pos.clone(),
            deformation_pos: init_pos.clone(),
            softbody_pos: init_pos.clone(),
            acceleration: vec![DVec3::ZERO; n],
            deformation_strength: vec![1.0; n],
            rest_length_tweak: vec![0.0; n],
            constraints: Vec::new(),
            owned: vec![(0, 0); n],
            created_edges: FxHashSet::default(),
            state: vec![ClothPointState::Uninitialized; n],
            active_points: Vec::new(),
            step_points: Vec::new(),
            uninitialized: n,
            buckets,
            bucket_cells,
            bucket_cell_ids,
            cell_inv,
            sphere_points: Vec::new(),
            bucket_scratch: Vec::new(),
            #[cfg(test)]
            sphere_points_checked: 0,
            #[cfg(test)]
            sphere_buckets_checked: 0,
            init_pos,
            init_no,
            base_weight,
            neighbors,
            to_local,
            mass: params.mass,
            mass_inv,
            damping: params.damping,
            softbody_strength: params.softbody_strength,
            deform_type: params.deform_type,
            pin_boundary: params.pin_boundary,
            gravity: params.gravity,
            area,
            force_falloff: params.force_falloff,
            initial_radius,
            sim_location: area_location,
            cursor_location: area_location,
            curve: Curve::Smooth,
            colliders: Arc::new(ClothColliders::empty()),
            filter_mode: params.filter_mode,
            filter_deform: params.filter_deform,
        })
    }

    /// Number of points in the simulated mesh.
    pub fn len(&self) -> usize {
        self.pos.len()
    }

    /// True for an empty mesh.
    pub fn is_empty(&self) -> bool {
        self.pos.is_empty()
    }

    /// Number of spatial point buckets (one or more even for an empty mesh
    /// is not created; empty meshes have none).
    pub fn bucket_count(&self) -> usize {
        self.buckets.len()
    }

    /// Current world-space point positions.
    pub fn positions(&self) -> &[DVec3] {
        &self.pos
    }

    /// World-space point positions at the press.
    pub fn initial_positions(&self) -> &[DVec3] {
        &self.init_pos
    }

    /// World-space point normals at the press (zero for degenerate points).
    pub fn initial_normals(&self) -> &[DVec3] {
        &self.init_no
    }

    /// World positions before the last integration step.
    pub fn previous_positions(&self) -> &[DVec3] {
        &self.prev_pos
    }

    /// World positions after the last integration/collision step.
    pub fn last_iteration_positions(&self) -> &[DVec3] {
        &self.last_iteration_pos
    }

    /// Per-point accumulated acceleration.
    pub fn accelerations(&self) -> &[DVec3] {
        &self.acceleration
    }

    /// Per-point deformation targets used by `Deformation` constraints.
    pub fn deformation_positions(&self) -> &[DVec3] {
        &self.deformation_pos
    }

    /// Mutable deformation targets (Grab, Snake Hook, Scale).
    pub fn deformation_positions_mut(&mut self) -> &mut [DVec3] {
        &mut self.deformation_pos
    }

    /// Per-point deformation constraint strengths.
    pub fn deformation_strengths(&self) -> &[f64] {
        &self.deformation_strength
    }

    /// Mutable deformation strengths (Grab, Snake Hook).
    pub fn deformation_strengths_mut(&mut self) -> &mut [f64] {
        &mut self.deformation_strength
    }

    /// Per-point rest-length tweaks (Expand).
    pub fn rest_length_tweaks(&self) -> &[f64] {
        &self.rest_length_tweak
    }

    /// Mutable rest-length tweaks (Expand).
    pub fn rest_length_tweaks_mut(&mut self) -> &mut [f64] {
        &mut self.rest_length_tweak
    }

    /// Per-point softbody targets used by Softbody constraints.
    pub fn softbody_positions(&self) -> &[DVec3] {
        &self.softbody_pos
    }

    /// Mutable softbody targets.
    pub fn softbody_positions_mut(&mut self) -> &mut [DVec3] {
        &mut self.softbody_pos
    }

    /// All constraints built so far, in creation order.
    pub fn constraints(&self) -> &[ClothConstraint] {
        &self.constraints
    }

    /// The point's current lazy state.
    pub fn point_state(&self, v: u32) -> Option<ClothPointState> {
        self.state.get(v as usize).copied()
    }

    /// The sorted unique points that took part in the last finished step.
    pub fn step_points(&self) -> &[u32] {
        &self.step_points
    }

    /// The point's base weight: 0 if frozen, else its active falloff weight.
    pub fn base_weight(&self, v: u32) -> f64 {
        self.base_weight.get(v as usize).copied().unwrap_or(0.0)
    }

    /// The point's solver factor: base weight times simulation falloff at
    /// its press-time position. Zero outside the simulation area.
    pub fn factor(&self, v: u32) -> f64 {
        let Some(&weight) = self.base_weight.get(v as usize) else {
            return 0.0;
        };
        weight * self.area.weight(self.init_pos[v as usize])
    }

    /// Simulation falloff at world point `p`.
    pub fn sim_falloff_at(&self, p: DVec3) -> f64 {
        self.area.weight(p)
    }

    /// The simulation area descriptor.
    pub fn area(&self) -> ClothFalloff {
        self.area
    }

    /// Replaces the simulation area (Dynamic follows the brush cursor).
    pub fn set_area(&mut self, area: ClothFalloff) {
        self.area = area;
    }

    /// Sets `cloth_brush_simulation_location_get`: the Local press location
    /// or Global/Dynamic current cursor used for constraint creation.
    pub fn set_sim_location(&mut self, location: DVec3) {
        if location.is_finite() {
            self.sim_location = location;
        }
    }

    /// Sets the current pass cursor (`location_symm`) for boundary pins.
    pub fn set_cursor_location(&mut self, location: DVec3) {
        if location.is_finite() {
            self.cursor_location = location;
        }
    }

    /// Sets the distance falloff curve used by Grab deformation constraints.
    pub fn set_curve(&mut self, curve: Curve) {
        self.curve = curve;
    }

    /// Sets the static colliders used by collision (CB-5). An empty set
    /// turns collision off.
    pub fn set_colliders(&mut self, colliders: Arc<ClothColliders>) {
        self.colliders = colliders;
    }

    /// The static colliders used by collision.
    pub fn colliders(&self) -> &ClothColliders {
        &self.colliders
    }

    /// Brush radius at the press.
    pub fn initial_radius(&self) -> f64 {
        self.initial_radius
    }

    /// Force falloff mode fixed at creation.
    pub fn force_falloff(&self) -> ClothForceFalloff {
        self.force_falloff
    }

    /// Active points taking part in the current step (sorted during the
    /// solver pass).
    pub fn active_points(&self) -> &[u32] {
        &self.active_points
    }

    /// Clears every point's deformation strength (Blender's Grab/Snake Hook
    /// force pass resets the array before filling active points).
    pub fn reset_deformation_strengths(&mut self) {
        self.deformation_strength.fill(0.0);
    }

    /// Deformation mode fixed at creation.
    pub fn deform_type(&self) -> ClothDeform {
        self.deform_type
    }

    /// Solver mass.
    pub fn mass(&self) -> f64 {
        self.mass
    }

    /// Solver damping.
    pub fn damping(&self) -> f64 {
        self.damping
    }

    /// Softbody plasticity amount.
    pub fn softbody_strength(&self) -> f64 {
        self.softbody_strength
    }

    /// World-space gravity vector (down along −Z times the setting).
    pub fn gravity(&self) -> DVec3 {
        self.gravity
    }

    /// The target's world-to-local matrix.
    pub fn to_local(&self) -> DMat4 {
        self.to_local
    }

    /// Replaces the live world positions (Blender's
    /// `brush_store_simulation_state`).
    pub fn store_positions(&mut self, world: &[DVec3]) -> Result<()> {
        if world.len() != self.pos.len() {
            return Err("Cloth positions must match the mesh points".into());
        }
        self.pos.copy_from_slice(world);
        Ok(())
    }

    /// One point's world position.
    pub fn world_position(&self, v: u32) -> Option<DVec3> {
        self.pos.get(v as usize).copied()
    }

    /// One point's position in the target mesh's local coordinates.
    pub fn local_position(&self, v: u32) -> Option<DVec3> {
        self.pos
            .get(v as usize)
            .map(|&p| self.to_local.transform_point3(p))
    }

    /// All live positions converted back to the target mesh's local space.
    pub fn local_positions(&self) -> Vec<DVec3> {
        self.pos
            .iter()
            .map(|&p| self.to_local.transform_point3(p))
            .collect()
    }

    /// Sets deformation target and strength for point `v` (Grab, Snake Hook).
    pub fn set_deformation_target(&mut self, v: u32, target: DVec3, strength: f64) {
        if let (Some(pos), Some(s)) = (
            self.deformation_pos.get_mut(v as usize),
            self.deformation_strength.get_mut(v as usize),
        ) {
            *pos = target;
            *s = strength;
        }
    }

    /// Adds `force` (weighted by the caller's brush factors/strength) to
    /// point `v`, matching Blender's `calc_forces_mesh` + `apply_forces`:
    /// the acceleration increases by
    /// `force × base_weight × simulation_falloff(pos) / mass`. The point's
    /// own base weight and simulation falloff are applied here and again at
    /// integration, as Blender's fill-factor and sim-falloff passes do.
    pub fn add_force(&mut self, v: u32, force: DVec3) {
        if (v as usize) < self.acceleration.len() {
            self.add_force_at(v as usize, force);
        }
    }

    /// Adds a raw force to point `v`, matching Blender's `apply_forces`:
    /// `acceleration += force / mass`. The caller's force already carries
    /// the brush factors (base weight, simulation falloff, radius curve and
    /// strength); no weighting is applied here (CB-2).
    pub fn add_raw_force(&mut self, v: u32, force: DVec3) {
        let i = v as usize;
        if i < self.acceleration.len() && force.is_finite() {
            self.acceleration[i] += force * self.mass_inv;
        }
    }

    fn add_force_at(&mut self, i: usize, force: DVec3) {
        let weight = self.base_weight[i] * self.area.weight(self.pos[i]);
        self.acceleration[i] += force * (weight * self.mass_inv);
    }

    /// Builds constraints for every point not initialized yet.
    pub fn ensure_all(&mut self) {
        if self.uninitialized == 0 {
            return;
        }
        for v in 0..self.state.len() {
            if self.uninitialized == 0 {
                break;
            }
            self.init_point(v as u32);
        }
    }

    /// Builds constraints for the given points not initialized yet.
    pub fn ensure_points(&mut self, points: &[u32]) {
        if self.uninitialized == 0 {
            return;
        }
        for &v in points {
            if (v as usize) < self.state.len() {
                self.init_point(v);
            }
        }
    }

    /// Builds constraints for uninitialized points inside a world sphere.
    pub fn ensure_sphere(&mut self, center: DVec3, radius: f64) {
        if self.uninitialized == 0 {
            return;
        }
        self.collect_sphere_points(center, radius);
        self.init_sphere_points();
    }

    /// Builds constraints for and activates points inside a world sphere in
    /// one bucket query (the per-step LOCAL/DYNAMIC hot path, CB-7).
    pub fn ensure_and_activate_sphere(&mut self, center: DVec3, radius: f64) {
        self.collect_sphere_points(center, radius);
        self.init_sphere_points();
        self.activate_sphere_points();
    }

    fn init_sphere_points(&mut self) {
        if self.uninitialized == 0 {
            return;
        }
        let points = std::mem::take(&mut self.sphere_points);
        for &v in &points {
            self.init_point(v);
        }
        self.sphere_points = points;
    }

    fn activate_sphere_points(&mut self) {
        let points = std::mem::take(&mut self.sphere_points);
        for &v in &points {
            self.activate_one(v);
        }
        self.sphere_points = points;
    }

    /// Activates every initialized point for the next step.
    pub fn activate_all(&mut self) {
        for v in 0..self.state.len() {
            self.activate_one(v as u32);
        }
    }

    /// Activates the given initialized points for the next step.
    pub fn activate_points(&mut self, points: &[u32]) {
        for &v in points {
            if (v as usize) < self.state.len() {
                self.activate_one(v);
            }
        }
    }

    /// Activates initialized points inside a world sphere for the next step.
    pub fn activate_sphere(&mut self, center: DVec3, radius: f64) {
        self.collect_sphere_points(center, radius);
        self.activate_sphere_points();
    }

    fn activate_one(&mut self, v: u32) {
        let i = v as usize;
        if self.state.get(i) == Some(&ClothPointState::Inactive) {
            self.state[i] = ClothPointState::Active;
            self.active_points.push(v);
        }
    }

    /// One simulation step for the active points: gravity, five PBD solver
    /// iterations, integration with damping and inertia, then the active
    /// points become inactive again.
    pub fn step(&mut self) {
        if self.active_points.is_empty() {
            return;
        }
        self.apply_gravity();
        self.finish_step();
    }

    /// One simulation step for the active points without gravity: Blender's
    /// `do_simulation_step` (solver iterations, integration with damping and
    /// inertia, deactivation). CB-2 applies gravity earlier in the brush
    /// force pass, before brush distances.
    pub fn finish_step(&mut self) {
        self.step_points.clear();
        if self.active_points.is_empty() {
            return;
        }
        self.active_points.sort_unstable();
        self.step_points.extend_from_slice(&self.active_points);
        self.satisfy_constraints();
        self.integrate();
        for k in 0..self.active_points.len() {
            let i = self.active_points[k] as usize;
            self.state[i] = ClothPointState::Inactive;
        }
        self.active_points.clear();
    }

    /// Builds one point's constraints once (Blender
    /// `add_constraints_for_verts`): structural links to its one-ring
    /// neighbours and between those neighbours (shear/bending), softbody
    /// pull when plasticity is on, deformation pull for Grab/Snake Hook,
    /// and a boundary pin inside the simulation falloff.
    ///
    /// Blender's scope differs per kind: structural and softbody links only
    /// inside the Local limit sphere (`initial_radius × (1 + sim_limit)`)
    /// and everywhere for Global/Dynamic; Grab/Snake Hook deformation
    /// constraints are outside that filter (Grab radial only inside the
    /// brush radius with curve strength × 0.1, Grab plane 0.1 everywhere,
    /// Snake Hook 0.35 everywhere); boundary pins are independent of it.
    fn init_point(&mut self, v: u32) {
        let i = v as usize;
        if self.state.get(i) != Some(&ClothPointState::Uninitialized) {
            return;
        }
        self.state[i] = ClothPointState::Inactive;
        self.uninitialized -= 1;
        let start = self.constraints.len() as u32;
        let len_squared = self.init_pos[i].distance_squared(self.sim_location);
        let limit = self.initial_radius * (1.0 + self.area.sim_limit);
        let structural_radius_squared = if self.area.area == ClothSimArea::Local {
            limit * limit
        } else {
            f64::MAX
        };
        if len_squared < structural_radius_squared {
            if self.softbody_strength > 0.0 {
                self.push_point_constraint(v, ClothConstraintKind::Softbody, 1.0);
            }
            // Take the list out instead of cloning it so initializing a
            // point allocates nothing (CB-7); no helper here reads it.
            let neighbors = std::mem::take(&mut self.neighbors[i]);
            for &n in &neighbors {
                self.add_structural(v, n);
            }
            for &a in &neighbors {
                for &b in &neighbors {
                    if a != b {
                        self.add_structural(a, b);
                    }
                }
            }
            self.neighbors[i] = neighbors;
        }
        if self.filter_mode {
            if self.filter_deform {
                self.push_point_constraint(
                    v,
                    ClothConstraintKind::Deformation,
                    CLOTH_DEFORMATION_TARGET_STRENGTH,
                );
            }
        } else {
            match self.deform_type {
                ClothDeform::Grab => {
                    if self.force_falloff == ClothForceFalloff::Plane {
                        self.push_point_constraint(
                            v,
                            ClothConstraintKind::Deformation,
                            CLOTH_DEFORMATION_GRAB_STRENGTH,
                        );
                    } else if len_squared < self.initial_radius * self.initial_radius {
                        let fade = self.curve.strength(len_squared.sqrt(), self.area.radius);
                        self.push_point_constraint(
                            v,
                            ClothConstraintKind::Deformation,
                            fade * CLOTH_DEFORMATION_GRAB_STRENGTH,
                        );
                    }
                }
                ClothDeform::SnakeHook => {
                    self.push_point_constraint(
                        v,
                        ClothConstraintKind::Deformation,
                        CLOTH_DEFORMATION_SNAKEHOOK_STRENGTH,
                    );
                }
                _ => {}
            }
            if self.pin_boundary && self.area.area != ClothSimArea::Dynamic {
                let sim_falloff = self.boundary_falloff(self.init_pos[i]);
                if sim_falloff < 1.0 {
                    self.push_point_constraint(v, ClothConstraintKind::Pin, 1.0 - sim_falloff);
                }
            }
        }
        self.owned[i] = (start, self.constraints.len() as u32);
    }

    /// Blender's pin falloff call: `cloth_brush_simulation_falloff_get` with
    /// `initial_radius` and the current cursor location.
    fn boundary_falloff(&self, p: DVec3) -> f64 {
        ClothFalloff {
            area: self.area.area,
            location: self.cursor_location,
            radius: self.initial_radius,
            sim_limit: self.area.sim_limit,
            sim_falloff: self.area.sim_falloff,
        }
        .weight(p)
    }

    /// Adds a deduplicated undirected structural edge with its rest length
    /// from the press-time world positions (Blender `OrderedEdge` dedupe).
    fn add_structural(&mut self, a: u32, b: u32) {
        let (ai, bi) = (a as usize, b as usize);
        if a == b || ai >= self.init_pos.len() || bi >= self.init_pos.len() {
            return;
        }
        let key = if a < b { (a, b) } else { (b, a) };
        if !self.created_edges.insert(key) {
            return;
        }
        let length = self.init_pos[ai].distance(self.init_pos[bi]);
        self.constraints.push(ClothConstraint {
            kind: ClothConstraintKind::Structural,
            a,
            b,
            length,
            strength: 1.0,
        });
    }

    fn push_point_constraint(&mut self, v: u32, kind: ClothConstraintKind, strength: f64) {
        self.constraints.push(ClothConstraint {
            kind,
            a: v,
            b: v,
            length: 0.0,
            strength,
        });
    }

    fn apply_gravity(&mut self) {
        if self.gravity == DVec3::ZERO {
            return;
        }
        for k in 0..self.active_points.len() {
            let i = self.active_points[k] as usize;
            self.add_force_at(i, self.gravity);
        }
    }

    fn satisfy_constraints(&mut self) {
        for _ in 0..CLOTH_SIMULATION_ITERATIONS {
            for k in 0..self.active_points.len() {
                let i = self.active_points[k] as usize;
                let (start, end) = self.owned[i];
                for ci in start..end {
                    let c = self.constraints[ci as usize];
                    self.solve_constraint(c);
                }
            }
        }
    }

    fn solve_constraint(&mut self, c: ClothConstraint) {
        let a = c.a as usize;
        let b = c.b as usize;
        if a >= self.pos.len() || b >= self.pos.len() {
            return;
        }
        let pos_a = self.pos[a];
        let pos_b = match c.kind {
            ClothConstraintKind::Structural => self.pos[b],
            ClothConstraintKind::Deformation => self.deformation_pos[a],
            ClothConstraintKind::Softbody => self.softbody_pos[a],
            ClothConstraintKind::Pin => self.init_pos[a],
        };
        let v1_to_v2 = pos_b - pos_a;
        let current_distance = v1_to_v2.length();
        let constraint_distance =
            c.length + self.rest_length_tweak[a] * 0.5 + self.rest_length_tweak[b] * 0.5;
        let correction = if current_distance > 0.0 {
            v1_to_v2
                * (CLOTH_SOLVER_DISPLACEMENT_FACTOR
                    * (1.0 - constraint_distance / current_distance))
        } else {
            v1_to_v2 * CLOTH_SOLVER_DISPLACEMENT_FACTOR
        };
        let correction_half = correction * 0.5;
        let factor_a = self.factor_index(a);
        let factor_b = self.factor_index(b);
        let mut deformation_strength = 1.0;
        if c.kind == ClothConstraintKind::Deformation {
            deformation_strength =
                (self.deformation_strength[a] + self.deformation_strength[b]) * 0.5;
        }
        if c.kind == ClothConstraintKind::Softbody {
            let plasticity = self.softbody_strength;
            self.pos[a] += correction_half * (factor_a * c.strength * plasticity);
            self.softbody_pos[a] += correction_half * (-factor_a * c.strength * (1.0 - plasticity));
        } else {
            self.pos[a] += correction_half * (factor_a * c.strength * deformation_strength);
            if c.a != c.b {
                self.pos[b] += correction_half * (-factor_b * c.strength * deformation_strength);
            }
        }
    }

    fn integrate(&mut self) {
        let damping_carry = 1.0 - self.damping;
        for k in 0..self.active_points.len() {
            let i = self.active_points[k] as usize;
            let base = self.base_weight[i];
            let pos_diff = self.pos[i] - self.prev_pos[i];
            self.prev_pos[i] = self.pos[i];
            self.pos[i] += self.acceleration[i] * (base * CLOTH_SIMULATION_TIME_STEP);
            let carry = base * damping_carry * self.area.weight(self.init_pos[i]);
            self.pos[i] += pos_diff * carry;
            self.collide(i);
            self.last_iteration_pos[i] = self.pos[i];
            self.acceleration[i] = DVec3::ZERO;
        }
    }

    /// Blender `cloth_brush_solve_collision`: cast the point's movement since
    /// the last iteration against the static collider BVH and place it on the
    /// hit plane with the friction factor and surface offset (CB-5).
    fn collide(&mut self, i: usize) {
        if self.colliders.is_empty() {
            return;
        }
        if let Some(p) = resolve_collision(&self.colliders, self.last_iteration_pos[i], self.pos[i])
        {
            self.pos[i] = p;
        }
    }

    fn factor_index(&self, i: usize) -> f64 {
        self.base_weight[i] * self.area.weight(self.init_pos[i])
    }

    fn buckets_overlapping(&mut self, lo: DVec3, hi: DVec3, out: &mut Vec<u32>) {
        out.clear();
        if self.buckets.is_empty() {
            return;
        }
        let (a, b) = (
            bucket_cell(lo, self.cell_inv),
            bucket_cell(hi, self.cell_inv),
        );
        let span = |p: i32, q: i32| (q as i64 - p as i64 + 1).max(0);
        let inside = |c: &ClothCell| {
            (a.0..=b.0).contains(&c.0) && (a.1..=b.1).contains(&c.1) && (a.2..=b.2).contains(&c.2)
        };
        let count = span(a.0, b.0)
            .saturating_mul(span(a.1, b.1))
            .saturating_mul(span(a.2, b.2));
        #[cfg(test)]
        let mut checked = 0u64;
        if count > self.buckets.len() as i64 * 2 {
            for (id, cell) in self.bucket_cells.iter().enumerate() {
                #[cfg(test)]
                {
                    checked += 1;
                }
                if inside(cell) {
                    out.push(id as u32);
                }
            }
        } else {
            for x in a.0..=b.0 {
                for y in a.1..=b.1 {
                    for z in a.2..=b.2 {
                        #[cfg(test)]
                        {
                            checked += 1;
                        }
                        if let Some(&id) = self.bucket_cell_ids.get(&(x, y, z)) {
                            out.push(id);
                        }
                    }
                }
            }
        }
        #[cfg(test)]
        {
            self.sphere_buckets_checked += checked;
        }
    }

    /// Collects points inside a world sphere into the reused
    /// `sphere_points` scratch buffer, deterministic by sorted bucket id.
    fn collect_sphere_points(&mut self, center: DVec3, radius: f64) {
        self.sphere_points.clear();
        if !center.is_finite() || !radius.is_finite() || radius <= 0.0 {
            return;
        }
        let mut ids = std::mem::take(&mut self.bucket_scratch);
        let reach = DVec3::splat(radius);
        self.buckets_overlapping(center - reach, center + reach, &mut ids);
        // Deterministic order regardless of hash-table layout.
        ids.sort_unstable();
        let r2 = radius * radius;
        let mut points = std::mem::take(&mut self.sphere_points);
        points.clear();
        #[cfg(test)]
        let mut checked = 0u64;
        for id in ids.drain(..) {
            for &v in &self.buckets[id as usize] {
                #[cfg(test)]
                {
                    checked += 1;
                }
                if self.init_pos[v as usize].distance_squared(center) < r2 {
                    points.push(v);
                }
            }
        }
        #[cfg(test)]
        {
            self.sphere_points_checked += checked;
        }
        self.sphere_points = points;
        self.bucket_scratch = ids;
    }

    /// Deterministic sphere-query work since creation (region-scaling tests).
    #[cfg(test)]
    pub(crate) fn sphere_work(&self) -> (u64, u64) {
        (self.sphere_points_checked, self.sphere_buckets_checked)
    }
}

fn bucket_cell(p: DVec3, inv: f64) -> ClothCell {
    let c = |x: f64| (x * inv).floor() as i32;
    (c(p.x), c(p.y), c(p.z))
}

/// One-ring point adjacency from the mesh's canonical edges; self edges
/// and out-of-range indices are ignored.
fn adjacency(mesh: &Mesh, n: usize) -> Vec<Vec<u32>> {
    let mut neighbors = vec![Vec::new(); n];
    for (a, b) in mesh.edges() {
        if a == b {
            continue;
        }
        let (a, b) = (a as usize, b as usize);
        if a >= n || b >= n {
            continue;
        }
        neighbors[a].push(b as u32);
        neighbors[b].push(a as u32);
    }
    for list in &mut neighbors {
        list.sort_unstable();
        list.dedup();
    }
    neighbors
}

fn newell(world: &[DVec3], vertices: &[u32]) -> DVec3 {
    let at = |v: u32| world.get(v as usize).copied().unwrap_or(DVec3::ZERO);
    let mut n = DVec3::ZERO;
    let k = vertices.len();
    for i in 0..k {
        let a = at(vertices[i]);
        let b = at(vertices[(i + 1) % k]);
        n += DVec3::new(
            (a.y - b.y) * (a.z + b.z),
            (a.z - b.z) * (a.x + b.x),
            (a.x - b.x) * (a.y + b.y),
        );
    }
    n
}

/// Press-time world point normals, matching `Target::vertex_normal`:
/// Newell faces weighted by the placement's orientation.
fn press_normals(mesh: &Mesh, world_positions: &[DVec3], determinant: f64) -> Vec<DVec3> {
    let mut normals = vec![DVec3::ZERO; world_positions.len()];
    let orient = if determinant < 0.0 { -1.0 } else { 1.0 };
    for face in mesh.faces.iter() {
        if face.vertices.len() < 3 {
            continue;
        }
        let normal = newell(world_positions, &face.vertices);
        for &v in &face.vertices {
            if let Some(slot) = normals.get_mut(v as usize) {
                *slot += normal;
            }
        }
    }
    for normal in &mut normals {
        *normal = (*normal * orient).normalize_or_zero();
    }
    normals
}

fn build_buckets(
    points: &[DVec3],
) -> (
    Vec<Vec<u32>>,
    Vec<ClothCell>,
    FxHashMap<ClothCell, u32>,
    f64,
) {
    if points.is_empty() {
        return (Vec::new(), Vec::new(), FxHashMap::default(), 1.0);
    }
    let mut lo = DVec3::splat(f64::INFINITY);
    let mut hi = DVec3::splat(f64::NEG_INFINITY);
    for &p in points {
        lo = lo.min(p);
        hi = hi.max(p);
    }
    let diag = (hi - lo).length();
    let levels = ((points.len() as f64) / CLOTH_BUCKET_TARGET_POINTS as f64)
        .cbrt()
        .max(1.0);
    let cell = if diag.is_finite() && diag > 1e-9 {
        (diag / levels).max(diag * 1e-6)
    } else {
        1.0
    };
    let inv = 1.0 / cell;
    let mut cells: FxHashMap<ClothCell, Vec<u32>> = FxHashMap::default();
    for (i, &p) in points.iter().enumerate() {
        cells.entry(bucket_cell(p, inv)).or_default().push(i as u32);
    }
    let mut keys: Vec<ClothCell> = cells.keys().copied().collect();
    keys.sort_unstable();
    let mut buckets = Vec::with_capacity(keys.len());
    let mut bucket_cells = Vec::with_capacity(keys.len());
    let mut lookup = FxHashMap::default();
    for key in keys {
        let id = buckets.len() as u32;
        buckets.push(cells.remove(&key).unwrap_or_default());
        bucket_cells.push(key);
        lookup.insert(key, id);
    }
    (buckets, bucket_cells, lookup, inv)
}

#[cfg(test)]
mod tests {
    use super::super::collider::CLOTH_COLLISION_OFFSET;
    use super::super::test_support::*;
    use super::*;
    use glam::DQuat;

    #[test]
    fn cloth_structural_constraint_returns_stretched_edge_to_rest_length() {
        // Single edge.
        let mesh = edge_mesh(DVec3::ZERO, DVec3::new(1.0, 0.0, 0.0));
        let mut settings = settings_no_gravity();
        settings.cloth_damping = 1.0;
        let frozen = vec![false; mesh.vertices.len()];
        let mut sim = sim_all(&mesh, &settings, &frozen, None, global(&settings));
        for (a, b) in mesh.edges() {
            if a == b {
                continue;
            }
            let key = (a.min(b), a.max(b));
            let c = sim
                .constraints()
                .iter()
                .find(|c| {
                    c.kind == ClothConstraintKind::Structural && (c.a.min(c.b), c.a.max(c.b)) == key
                })
                .unwrap_or_else(|| panic!("mesh edge {key:?} has no constraint"));
            assert_eq!((c.a, c.b), (a, b), "constraint endpoint order");
            assert!((c.length - 1.0).abs() < 1e-12);
        }
        assert_eq!(
            sim.constraints()
                .iter()
                .filter(|c| c.kind == ClothConstraintKind::Structural)
                .count(),
            1,
            "the single edge is its only structural constraint"
        );
        sim.store_positions(&[DVec3::ZERO, DVec3::new(1.5, 0.0, 0.0)])
            .unwrap();
        let rest = 1.0;
        let mut last = 1.5;
        for _ in 0..3 {
            step_all(&mut sim);
            last = sim
                .world_position(1)
                .unwrap()
                .distance(sim.world_position(0).unwrap());
        }
        assert!(
            (last - rest).abs() < 1e-5,
            "stretched edge did not return to rest: {last}"
        );

        // Grid and sphere: every mesh edge is a structural constraint and a
        // stretched edge relaxes back toward its rest length.
        for (mesh, a, b, stretch) in [
            (grid(5), 0u32, 1u32, 1.5f64),
            (sphere(), 0u32, 2u32, 1.6f64),
        ] {
            let n = mesh.vertices.len();
            let frozen = vec![false; n];
            let mut sim = sim_all(&mesh, &settings, &frozen, None, global(&settings));
            let structural: Vec<ClothConstraint> = sim
                .constraints()
                .iter()
                .filter(|c| c.kind == ClothConstraintKind::Structural)
                .copied()
                .collect();
            let mut seen = FxHashSet::default();
            for c in &structural {
                assert_ne!(c.a, c.b, "no degenerate structural constraints");
                assert!(
                    seen.insert((c.a.min(c.b), c.a.max(c.b))),
                    "structural constraints are unique"
                );
            }
            for (ea, eb) in mesh.edges() {
                if ea == eb {
                    continue;
                }
                let key = (ea.min(eb), ea.max(eb));
                let c = structural
                    .iter()
                    .find(|c| (c.a.min(c.b), c.a.max(c.b)) == key)
                    .unwrap_or_else(|| panic!("mesh edge {key:?} has no constraint"));
                let rest = sim
                    .world_position(ea)
                    .unwrap()
                    .distance(sim.world_position(eb).unwrap());
                assert!(
                    (c.length - rest).abs() < 1e-12,
                    "rest length of {key:?}: {} vs {rest}",
                    c.length
                );
            }
            // Blender adds structural links between the neighbours of each
            // point too (shear/bending): point 0's grid neighbours 1 and 6
            // are linked, and the octahedron has such links besides its edges.
            if n > 6 {
                let pair = structural
                    .iter()
                    .find(|c| {
                        let key = (c.a.min(c.b), c.a.max(c.b));
                        key == (1, 6)
                    })
                    .expect("neighbour-pair structural constraint");
                let rest = sim
                    .world_position(1)
                    .unwrap()
                    .distance(sim.world_position(6).unwrap());
                assert!((pair.length - rest).abs() < 1e-12);
            }
            if n == 6 {
                assert!(structural.len() > mesh.edges().iter().filter(|(x, y)| x != y).count());
            }
            let pa = sim.world_position(a).unwrap();
            let pb = sim.world_position(b).unwrap();
            let rest = pa.distance(pb);
            let mut positions = mesh.vertices.clone();
            let dir = (pb - pa).normalize();
            positions[b as usize] = pb + dir * (rest * (stretch - 1.0));
            sim.store_positions(&positions).unwrap();
            for _ in 0..40 {
                step_all(&mut sim);
            }
            let dist = sim
                .world_position(a)
                .unwrap()
                .distance(sim.world_position(b).unwrap());
            assert!(
                (dist - rest).abs() < 0.02 * rest,
                "relaxed edge {a}-{b} distance {dist}, rest {rest}"
            );
        }
    }

    #[test]
    fn cloth_pin_constraint_holds_points_near_the_simulation_boundary() {
        // A point in the smoothstep zone: weight 0.5, pin strength 0.5.
        let mut settings = settings_no_gravity();
        settings.cloth_sim_limit = 1.0;
        settings.cloth_sim_falloff = 0.5;
        settings.cloth_damping = 0.5;
        settings.use_cloth_pin_simulation_boundary = true;
        let area = ClothFalloff::new(ClothSimArea::Local, DVec3::ZERO, 1.0, &settings);
        let p = DVec3::new(1.75, 0.0, 0.0);
        assert!((area.weight(p) - 0.5).abs() < 1e-12);
        let mesh = point_mesh(p);
        let frozen = vec![false];
        let mut pinned = sim_all(&mesh, &settings, &frozen, None, area);
        let pin = pinned
            .constraints()
            .iter()
            .find(|c| c.kind == ClothConstraintKind::Pin)
            .copied()
            .expect("boundary pin constraint");
        assert_eq!(pin.a, 0);
        assert_eq!(pin.b, 0);
        assert!((pin.strength - 0.5).abs() < 1e-12);
        assert!((pinned.factor(0) - 0.5).abs() < 1e-12);

        let mut unpinned_settings = settings;
        unpinned_settings.use_cloth_pin_simulation_boundary = false;
        let mut unpinned = sim_all(&mesh, &unpinned_settings, &frozen, None, area);
        assert!(
            !unpinned
                .constraints()
                .iter()
                .any(|c| c.kind == ClothConstraintKind::Pin)
        );
        for _ in 0..12 {
            pinned.activate_all();
            pinned.add_force(0, DVec3::new(0.4, 0.0, 0.0));
            pinned.step();
            unpinned.activate_all();
            unpinned.add_force(0, DVec3::new(0.4, 0.0, 0.0));
            unpinned.step();
        }
        let moved_pinned = pinned.world_position(0).unwrap().distance(p);
        let moved_free = unpinned.world_position(0).unwrap().distance(p);
        assert!(
            moved_free > 1e-4,
            "unpinned point should move: {moved_free}"
        );
        assert!(
            moved_pinned < moved_free * 0.75,
            "pin should hold the point: {moved_pinned} vs {moved_free}"
        );

        // Inside the falloff start the weight is 1, so no pin is created;
        // Dynamic areas never create pin constraints.
        let inside = point_mesh(DVec3::new(0.5, 0.0, 0.0));
        let inside_sim = sim_all(&inside, &settings, &[false], None, area);
        assert!(
            !inside_sim
                .constraints()
                .iter()
                .any(|c| c.kind == ClothConstraintKind::Pin)
        );
        let dynamic = ClothFalloff::new(ClothSimArea::Dynamic, DVec3::ZERO, 1.0, &settings);
        let dynamic_sim = sim_all(&mesh, &settings, &frozen, None, dynamic);
        assert!(
            !dynamic_sim
                .constraints()
                .iter()
                .any(|c| c.kind == ClothConstraintKind::Pin)
        );
        let global_pinned = sim_all(&mesh, &settings, &frozen, None, global(&settings));
        assert!(
            !global_pinned
                .constraints()
                .iter()
                .any(|c| c.kind == ClothConstraintKind::Pin)
        );
    }

    #[test]
    fn cloth_deformation_constraint_pulls_point_to_its_target() {
        let mut settings = settings_no_gravity();
        settings.deform_type = ClothDeform::Grab;
        settings.cloth_damping = 1.0;
        let mesh = point_mesh(DVec3::ZERO);
        let frozen = vec![false];
        let mut sim = sim_all(&mesh, &settings, &frozen, None, global(&settings));
        let def = sim
            .constraints()
            .iter()
            .find(|c| c.kind == ClothConstraintKind::Deformation)
            .copied()
            .expect("grab deformation constraint");
        assert_eq!(def.a, 0);
        assert_eq!(def.b, 0);
        assert_eq!(def.strength, CLOTH_DEFORMATION_GRAB_STRENGTH);

        let target = DVec3::new(1.0, 0.0, 0.0);
        sim.set_deformation_target(0, target, 1.0);
        let mut previous = 0.0;
        for _ in 0..80 {
            step_all(&mut sim);
            let x = sim.world_position(0).unwrap().x;
            assert!(x >= previous - 1e-15, "moves toward the target: {x}");
            assert!(x <= target.x + 1e-12);
            previous = x;
        }
        let pos = sim.world_position(0).unwrap();
        assert!(
            (pos - target).length() < 1e-3,
            "deformation target not reached: {pos:?}"
        );

        // Zero deformation strength leaves the point alone.
        let mut still = sim_all(&mesh, &settings, &frozen, None, global(&settings));
        let start = still.world_position(0).unwrap();
        still.set_deformation_target(0, target, 0.0);
        for _ in 0..5 {
            step_all(&mut still);
        }
        assert_eq!(still.world_position(0).unwrap(), start);

        // Snake Hook uses its own constraint strength and pulls a sphere
        // vertex outward toward a target.
        let mut hook = settings;
        hook.deform_type = ClothDeform::SnakeHook;
        let ball = sphere();
        let frozen = vec![false; ball.vertices.len()];
        let mut hook_sim = sim_all(&ball, &hook, &frozen, None, global(&hook));
        assert!(hook_sim.constraints().iter().any(|c| {
            c.kind == ClothConstraintKind::Deformation
                && c.strength == CLOTH_DEFORMATION_SNAKEHOOK_STRENGTH
        }));
        let target = DVec3::new(2.0, 0.0, 0.0);
        hook_sim.set_deformation_target(0, target, 1.0);
        for _ in 0..60 {
            step_all(&mut hook_sim);
        }
        let outward = hook_sim.world_position(0).unwrap();
        assert!(outward.x > 1.05, "sphere vertex moved outward: {outward:?}");
    }

    #[test]
    fn cloth_softbody_plasticity_blends_toward_and_from_target() {
        // With one point moved 1 m from its softbody target, each solver
        // iteration removes 0.3 of the gap and splits it by plasticity p:
        // after five iterations the gap is 0.7^5.
        let gap = 0.7f64.powi(CLOTH_SIMULATION_ITERATIONS as i32);
        for (plasticity, expect_pos, expect_softbody) in [
            (0.25, 1.0 - 0.25 * (1.0 - gap), 0.75 * (1.0 - gap)),
            (0.5, 1.0 - 0.5 * (1.0 - gap), 0.5 * (1.0 - gap)),
            (1.0, gap, 0.0),
        ] {
            let mut settings = settings_no_gravity();
            settings.cloth_constraint_softbody_strength = plasticity;
            settings.cloth_damping = 1.0;
            let mesh = point_mesh(DVec3::ZERO);
            let frozen = vec![false];
            let mut sim = sim_all(&mesh, &settings, &frozen, None, global(&settings));
            assert!(
                sim.constraints()
                    .iter()
                    .any(|c| { c.kind == ClothConstraintKind::Softbody && c.strength == 1.0 })
            );
            sim.store_positions(&[DVec3::new(1.0, 0.0, 0.0)]).unwrap();
            step_all(&mut sim);
            let pos = sim.world_position(0).unwrap().x;
            let soft = sim.softbody_positions()[0].x;
            assert!(
                (pos - expect_pos).abs() < 1e-12,
                "plasticity {plasticity}: pos {pos}, expected {expect_pos}"
            );
            assert!(
                (soft - expect_softbody).abs() < 1e-12,
                "plasticity {plasticity}: softbody {soft}, expected {expect_softbody}"
            );
        }

        // With plasticity off no softbody constraint is created.
        let settings = settings_no_gravity();
        let mesh = point_mesh(DVec3::ZERO);
        let sim = sim_all(&mesh, &settings, &[false], None, global(&settings));
        assert!(
            !sim.constraints()
                .iter()
                .any(|c| c.kind == ClothConstraintKind::Softbody)
        );
    }

    #[test]
    fn cloth_damping_and_inertia_decay_without_force() {
        let mut settings = settings_no_gravity();
        settings.cloth_damping = 0.5;
        let mesh = point_mesh(DVec3::ZERO);
        let frozen = vec![false];
        let mut sim = sim_all(&mesh, &settings, &frozen, None, global(&settings));
        sim.activate_all();
        sim.add_force(0, DVec3::new(0.2, 0.0, 0.0));
        sim.step();
        assert_eq!(sim.accelerations()[0], DVec3::ZERO, "accel cleared");
        let step1 = sim.world_position(0).unwrap().x;
        assert!((step1 - 0.002).abs() < 1e-15, "step1 {step1}");
        let mut positions = vec![0.0, step1];
        for _ in 0..3 {
            step_all(&mut sim);
            positions.push(sim.world_position(0).unwrap().x);
        }
        // Displacement after the force step is carried with factor
        // (1 - damping) = 0.5 each step, then decays without force.
        assert!((positions[2] - 0.003).abs() < 1e-15, "{positions:?}");
        assert!((positions[3] - 0.0035).abs() < 1e-15, "{positions:?}");
        assert!((positions[4] - 0.00375).abs() < 1e-15, "{positions:?}");
        let deltas: Vec<f64> = positions.windows(2).skip(1).map(|w| w[1] - w[0]).collect();
        for pair in deltas.windows(2) {
            assert!((pair[1] - pair[0] * 0.5).abs() < 1e-15, "{deltas:?}");
        }

        // Damping 1 removes inertia completely: no drift after the force.
        settings.cloth_damping = 1.0;
        let mut dead = sim_all(&mesh, &settings, &frozen, None, global(&settings));
        dead.activate_all();
        dead.add_force(0, DVec3::new(0.2, 0.0, 0.0));
        dead.step();
        let after = dead.world_position(0).unwrap();
        for _ in 0..5 {
            step_all(&mut dead);
            assert_eq!(dead.world_position(0).unwrap(), after);
        }
    }

    #[test]
    fn cloth_motion_outside_the_simulation_falloff_is_zero() {
        let settings = ClothSettings {
            gravity: 0.0,
            ..ClothSettings::default()
        };
        let area = ClothFalloff::new(ClothSimArea::Local, DVec3::ZERO, 1.0, &settings);
        assert_eq!(area.weight(DVec3::ZERO), 1.0);
        assert_eq!(area.limit(), 3.5);
        assert_eq!(area.falloff_start(), 2.875);
        let mid = (area.falloff_start() + area.limit()) * 0.5;
        assert!((area.weight(DVec3::new(mid, 0.0, 0.0)) - 0.5).abs() < 1e-12);
        assert_eq!(area.weight(DVec3::new(4.0, 0.0, 0.0)), 0.0);
        let one = ClothFalloff::new(ClothSimArea::Local, DVec3::ZERO, 0.0, &settings);
        assert_eq!(one.weight(DVec3::new(1.0, 0.0, 0.0)), 0.0);
        assert_eq!(one.weight(DVec3::ZERO), 1.0);
        let global_area = global(&settings);
        assert_eq!(global_area.weight(DVec3::new(100.0, 0.0, 0.0)), 1.0);

        // Gravity inside the limit moves inner points; every point outside
        // the limit stays bit-for-bit where it was.
        let gravity = ClothSettings {
            cloth_sim_limit: 1.0,
            cloth_sim_falloff: 0.5,
            ..ClothSettings::default()
        };
        let area = ClothFalloff::new(
            ClothSimArea::Local,
            DVec3::new(-0.5, -0.5, 0.0),
            0.25,
            &gravity,
        );
        let mesh = grid(8);
        let frozen = vec![false; mesh.vertices.len()];
        let mut sim = sim_all(&mesh, &gravity, &frozen, None, area);
        let before = sim.positions().to_vec();
        let mut outside = 0;
        for (v, &init) in sim.initial_positions().iter().enumerate() {
            let inside = area.weight(init) > 0.0;
            if !inside {
                outside += 1;
            }
            assert_eq!(sim.factor(v as u32) > 0.0, inside, "factor at point {v}");
        }
        assert!(outside > 0, "the region must leave points outside");
        step_all(&mut sim);
        let mut moved = 0;
        for (v, &p0) in before.iter().enumerate() {
            let p1 = sim.positions()[v];
            if area.weight(sim.initial_positions()[v]) == 0.0 {
                assert_eq!(
                    [p1.x.to_bits(), p1.y.to_bits(), p1.z.to_bits()],
                    [p0.x.to_bits(), p0.y.to_bits(), p0.z.to_bits()],
                    "point {v} outside the falloff moved"
                );
            } else if p1.z < p0.z {
                moved += 1;
            }
        }
        assert!(moved > 0, "gravity should move inner points down");

        // Forces added at points outside the falloff have zero effect.
        let mut force_settings = settings_no_gravity();
        force_settings.cloth_damping = 1.0;
        let area = ClothFalloff::new(ClothSimArea::Local, DVec3::ZERO, 1.0, &force_settings);
        let remote = point_mesh(DVec3::new(10.0, 0.0, 0.0));
        let mut remote_sim = sim_all(&remote, &force_settings, &[false], None, area);
        let start = remote_sim.world_position(0).unwrap();
        for _ in 0..5 {
            remote_sim.activate_all();
            remote_sim.add_force(0, DVec3::new(5.0, 0.0, 0.0));
            remote_sim.step();
        }
        assert_eq!(remote_sim.world_position(0).unwrap(), start);
    }

    #[test]
    fn cloth_constraints_build_lazily_and_only_active_points_step() {
        let mut settings = settings_no_gravity();
        settings.cloth_damping = 1.0;
        let mesh = grid(5);
        let n = mesh.vertices.len();
        let frozen = vec![false; n];
        let mut sim = make(&mesh, &settings, &frozen, None, global(&settings));
        assert!(sim.constraints().is_empty(), "no constraints before needed");
        for v in 0..n {
            assert_eq!(
                sim.point_state(v as u32),
                Some(ClothPointState::Uninitialized)
            );
        }

        // Initialise only point 0: its two edges and the neighbour pair
        // between its neighbours (1 and 6).
        sim.ensure_points(&[0]);
        assert_eq!(sim.point_state(0), Some(ClothPointState::Inactive));
        assert_eq!(sim.point_state(1), Some(ClothPointState::Uninitialized));
        let first = sim.constraints().to_vec();
        assert_eq!(first.len(), 3, "point 0's edges and neighbour pair");
        sim.ensure_points(&[0]);
        assert_eq!(sim.constraints(), first.as_slice(), "not rebuilt");

        // Activating an uninitialised point does nothing; an active point
        // steps while the rest of the mesh stays put.
        let before = sim.positions().to_vec();
        sim.activate_points(&[0, 1]);
        assert_eq!(sim.point_state(0), Some(ClothPointState::Active));
        assert_eq!(sim.point_state(1), Some(ClothPointState::Uninitialized));
        sim.add_force(0, DVec3::new(0.0, 0.0, -2.0));
        sim.step();
        assert_eq!(sim.point_state(0), Some(ClothPointState::Inactive));
        assert!(sim.world_position(0).unwrap().z < before[0].z);
        for (v, &p0) in before.iter().enumerate().skip(1) {
            assert_eq!(
                sim.world_position(v as u32).unwrap(),
                p0,
                "inactive point {v} moved"
            );
        }

        // A step with nothing active is a no-op.
        sim.activate_points(&[1]);
        sim.step();
        for (v, &p0) in before.iter().enumerate() {
            if v != 0 {
                assert_eq!(sim.world_position(v as u32).unwrap(), p0);
            }
        }

        // Lazy bucket lookup only initialises points inside the sphere.
        let mut spatial = make(&mesh, &settings, &frozen, None, global(&settings));
        let centre = DVec3::new(-0.5, -0.5, 0.0);
        spatial.ensure_sphere(centre, 0.3);
        for v in 0..n {
            let inside = mesh.vertices[v].distance(centre) < 0.3;
            let expected = if inside {
                ClothPointState::Inactive
            } else {
                ClothPointState::Uninitialized
            };
            assert_eq!(spatial.point_state(v as u32), Some(expected), "point {v}");
        }
        spatial.activate_sphere(centre, 0.3);
        assert_eq!(spatial.point_state(0), Some(ClothPointState::Active));
        assert_eq!(
            spatial.point_state((n - 1) as u32),
            Some(ClothPointState::Uninitialized)
        );
        spatial.activate_all();
        assert_eq!(
            spatial.point_state((n - 1) as u32),
            Some(ClothPointState::Uninitialized)
        );

        // ensure_all finishes the remaining points and is idempotent.
        spatial.ensure_all();
        let all = spatial.constraints().len();
        spatial.ensure_all();
        assert_eq!(spatial.constraints().len(), all, "ensure_all idempotent");
        spatial.activate_all();
        assert_eq!(
            spatial.point_state((n - 1) as u32),
            Some(ClothPointState::Active)
        );
        spatial.step();
        for v in 0..n {
            assert_eq!(
                spatial.point_state(v as u32),
                Some(ClothPointState::Inactive)
            );
        }
    }

    #[test]
    fn cloth_protected_and_frozen_points_never_move() {
        let settings = ClothSettings {
            cloth_damping: 0.5,
            ..ClothSettings::default()
        };
        let mesh = grid(5);
        let n = mesh.vertices.len();
        // Freeze a border point, an interior point and one mirrored point.
        let mut frozen = vec![false; n];
        for v in [0usize, 13, 30] {
            frozen[v] = true;
        }
        // A falloff weight of 0 also keeps a point fixed (active falloff).
        let mut weights = vec![1.0; n];
        weights[7] = 0.0;
        let area = global(&settings);
        let mut sim = sim_all(&mesh, &settings, &frozen, Some(&weights), area);
        let before = sim.positions().to_vec();
        for v in 0..n {
            let should_stay = frozen[v] || weights[v] == 0.0;
            assert_eq!(sim.base_weight(v as u32) == 0.0, should_stay);
            assert_eq!(sim.factor(v as u32) > 0.0, !should_stay);
        }
        for _ in 0..8 {
            sim.activate_all();
            for v in 0..n {
                // Forces are requested even on frozen points: neither the
                // force nor constraints may move them.
                sim.add_force(v as u32, DVec3::new(0.3, 0.0, 0.0));
            }
            sim.step();
            for v in 0..n {
                if frozen[v] || weights[v] == 0.0 {
                    let p = sim.world_position(v as u32).unwrap();
                    let p0 = before[v];
                    assert_eq!(
                        [p.x.to_bits(), p.y.to_bits(), p.z.to_bits()],
                        [p0.x.to_bits(), p0.y.to_bits(), p0.z.to_bits()],
                        "protected/frozen point {v} moved"
                    );
                }
            }
        }
        let moved = (0..n)
            .filter(|&v| !frozen[v] && weights[v] > 0.0)
            .filter(|&v| sim.world_position(v as u32).unwrap() != before[v])
            .count();
        assert!(moved > 0, "free points should move");
    }

    #[test]
    fn cloth_degenerate_edges_and_zero_length_inputs_are_safe() {
        // Coincident points, a repeated vertex (self edge) and a zero-length
        // edge are skipped or handled without dividing by zero.
        let mut mesh = Mesh {
            vertices: vec![DVec3::ZERO, DVec3::ZERO, DVec3::new(1.0, 0.0, 0.0)],
            ..Default::default()
        };
        mesh.faces.push(face(vec![0, 0, 1]));
        mesh.faces.push(face(vec![0, 2]));
        let mut settings = settings_no_gravity();
        settings.cloth_damping = 0.5;
        let n = mesh.vertices.len();
        let mut sim = sim_all(&mesh, &settings, &vec![false; n], None, global(&settings));
        let structural: Vec<ClothConstraint> = sim
            .constraints()
            .iter()
            .copied()
            .filter(|c| c.kind == ClothConstraintKind::Structural)
            .collect();
        assert_eq!(
            structural.len(),
            3,
            "self edge skipped; edges and neighbour pairs deduped"
        );
        assert!(structural.iter().all(|c| c.a != c.b));
        assert_eq!(
            structural.iter().filter(|c| c.length == 0.0).count(),
            1,
            "the zero-length edge is kept once"
        );
        assert!(sim.initial_normals().iter().all(|n| n.is_finite()));
        assert!(sim.initial_normals().iter().all(|n| *n == DVec3::ZERO));
        sim.add_force(0, DVec3::ZERO);
        step_all(&mut sim);
        assert!(sim.positions().iter().all(|p| p.is_finite()));
        for _ in 0..10 {
            sim.activate_all();
            sim.add_force(0, DVec3::new(0.1, 0.2, 0.3));
            sim.step();
        }
        assert!(sim.positions().iter().all(|p| p.is_finite()));
        let zero_edge = sim
            .world_position(0)
            .unwrap()
            .distance(sim.world_position(1).unwrap());
        assert!(zero_edge.is_finite());

        // Empty mesh is a harmless no-op.
        let empty = Mesh::default();
        let mut empty_sim = ClothSim::new(
            &empty,
            DMat4::IDENTITY,
            &settings,
            &[],
            None,
            global(&settings),
        )
        .unwrap();
        empty_sim.ensure_all();
        empty_sim.activate_all();
        empty_sim.step();
        assert!(empty_sim.is_empty());
        assert_eq!(empty_sim.bucket_count(), 0);

        // Invalid inputs are refused with errors, not panics.
        assert!(
            ClothSim::new(
                &mesh,
                DMat4::IDENTITY,
                &settings,
                &[false],
                None,
                global(&settings)
            )
            .is_err()
        );
        assert!(
            ClothSim::new(
                &mesh,
                DMat4::IDENTITY,
                &settings,
                &[false; 3],
                Some(&[1.0]),
                global(&settings)
            )
            .is_err()
        );
        assert!(
            ClothSim::new(
                &mesh,
                DMat4::from_scale(DVec3::ZERO),
                &settings,
                &[false; 3],
                None,
                global(&settings)
            )
            .is_err()
        );
        assert!(
            ClothSim::new(
                &mesh,
                DMat4::IDENTITY,
                &settings,
                &[false; 3],
                Some(&[1.0, f64::NAN, 1.0]),
                global(&settings)
            )
            .is_err()
        );
        let mut nan_mesh = mesh.clone();
        nan_mesh.vertices[0].x = f64::NAN;
        assert!(
            ClothSim::new(
                &nan_mesh,
                DMat4::IDENTITY,
                &settings,
                &[false; 3],
                None,
                global(&settings)
            )
            .is_err()
        );
        let mut bad = settings;
        bad.cloth_mass = 0.0;
        assert!(
            ClothSim::new(
                &mesh,
                DMat4::IDENTITY,
                &bad,
                &[false; 3],
                None,
                global(&settings)
            )
            .is_err()
        );
        let mut sim = sim_all(&mesh, &settings, &vec![false; n], None, global(&settings));
        assert!(sim.store_positions(&[DVec3::ZERO]).is_err());
    }

    #[test]
    fn cloth_repeated_runs_are_bit_for_bit_deterministic() {
        let settings = ClothSettings {
            deform_type: ClothDeform::Grab,
            cloth_mass: 0.75,
            cloth_damping: 0.2,
            ..ClothSettings::default()
        };
        let mesh = grid(10);
        let n = mesh.vertices.len();
        let mut frozen = vec![false; n];
        frozen[0] = true;
        frozen[27] = true;
        let weights: Vec<f64> = (0..n).map(|i| (i % 7) as f64 / 6.0).collect();
        let area = ClothFalloff::new(
            ClothSimArea::Local,
            DVec3::new(0.1, -0.05, 0.0),
            0.5,
            &settings,
        );
        let run = || {
            let mut sim = make(&mesh, &settings, &frozen, Some(&weights), area);
            sim.ensure_all();
            for step in 0..12 {
                sim.activate_all();
                for v in 0..n {
                    let i = v as f64;
                    let phase = step as f64 * 0.3;
                    let force = DVec3::new(
                        (i * 0.17 + phase).sin() * 0.2,
                        (i * 0.07 + phase).cos() * 0.1,
                        -0.05,
                    );
                    sim.add_force(v as u32, force);
                    if v % 11 == 0 {
                        sim.set_deformation_target(
                            v as u32,
                            sim.initial_positions()[v] + DVec3::new(0.02, 0.0, 0.03),
                            0.5,
                        );
                    }
                }
                sim.step();
            }
            sim
        };
        let a = run();
        let b = run();
        for i in 0..n {
            let (pa, pb) = (a.positions()[i], b.positions()[i]);
            for (ka, kb) in [
                (pa.x.to_bits(), pb.x.to_bits()),
                (pa.y.to_bits(), pb.y.to_bits()),
                (pa.z.to_bits(), pb.z.to_bits()),
            ] {
                assert_eq!(ka, kb, "world bits differ at point {i}");
            }
            assert!(pa.is_finite());
        }
        let (la, lb) = (a.local_positions(), b.local_positions());
        for i in 0..n {
            assert_eq!(la[i].x.to_bits(), lb[i].x.to_bits(), "local bits {i}");
            assert_eq!(la[i].y.to_bits(), lb[i].y.to_bits(), "local bits {i}");
            assert_eq!(la[i].z.to_bits(), lb[i].z.to_bits(), "local bits {i}");
        }
        assert_eq!(a.constraints(), b.constraints());
        assert_eq!(a.positions(), b.positions());
    }

    #[test]
    fn cloth_world_space_simulation_maps_back_through_item_transform() {
        // A rigid item transform (rotation, translation and uniform scale):
        // world-space targets transformed with it must produce the same
        // local motion as the identity transform.
        let local_p = DVec3::new(1.0, 0.5, -0.25);
        let local_target = local_p + DVec3::new(0.4, -0.2, 0.1);
        let world = DMat4::from_scale_rotation_translation(
            DVec3::splat(2.0),
            DQuat::from_rotation_z(0.7) * DQuat::from_rotation_x(0.3),
            DVec3::new(3.0, -2.0, 5.0),
        );
        let to_local = world.inverse();
        let mut settings = settings_no_gravity();
        settings.deform_type = ClothDeform::Grab;
        settings.cloth_damping = 1.0;

        let mesh = point_mesh(local_p);
        let frozen = vec![false];
        // Grab's radial deformation constraints live inside the brush
        // radius around the simulation location, so centre each Global
        // area on its own point.
        let local_area = ClothFalloff::new(ClothSimArea::Global, local_p, 1.0, &settings);
        let world_area = ClothFalloff::new(
            ClothSimArea::Global,
            world.transform_point3(local_p),
            1.0,
            &settings,
        );
        let mut identity = make(&mesh, &settings, &frozen, None, local_area);
        identity.ensure_all();
        identity.set_deformation_target(0, local_target, 1.0);

        let mut moved = ClothSim::new(&mesh, world, &settings, &frozen, None, world_area).unwrap();
        assert_eq!(
            moved.initial_positions()[0],
            world.transform_point3(local_p)
        );
        assert!(moved.local_positions()[0].distance(local_p) < 1e-12);
        moved.ensure_all();
        moved.set_deformation_target(0, world.transform_point3(local_target), 1.0);

        for _ in 0..25 {
            identity.activate_all();
            identity.step();
            moved.activate_all();
            moved.step();
        }
        let wished_local = identity.world_position(0).unwrap();
        assert!(wished_local.distance(local_p) > 0.05, "the test must move");
        let expected_world = world.transform_point3(wished_local);
        let actual_world = moved.world_position(0).unwrap();
        assert!(
            actual_world.distance(expected_world) < 1e-10,
            "world result {actual_world:?}, expected {expected_world:?}"
        );
        let actual_local = moved.local_position(0).unwrap();
        assert!(
            actual_local.distance(wished_local) < 1e-10,
            "local result {actual_local:?}, expected {wished_local:?}"
        );
        assert!(actual_world.z.abs() > 1.0, "world stays in item space");
        let mapped = to_local.transform_point3(actual_world);
        assert!(mapped.distance(actual_local) < 1e-15);
    }

    fn plane_triangles(z: f64, half: f64) -> Vec<[DVec3; 3]> {
        let a = DVec3::new(-half, -half, z);
        let b = DVec3::new(half, -half, z);
        let c = DVec3::new(half, half, z);
        let d = DVec3::new(-half, half, z);
        vec![[a, b, c], [a, c, d]]
    }

    #[test]
    fn cloth_collision_stops_a_point_on_a_plane_with_friction_and_offset() {
        let mesh = point_mesh(DVec3::new(0.0, 0.0, 0.2));
        let settings = settings_no_gravity();
        let frozen = vec![false];
        let area = global(&settings);

        let mut free = sim_all(&mesh, &settings, &frozen, None, area);
        free.activate_all();
        free.add_raw_force(0, DVec3::new(0.0, 0.0, -100.0));
        free.finish_step();
        let passed = free.world_position(0).unwrap();
        assert!(
            (passed.z + 0.8).abs() < 1e-12,
            "collision off moves freely: {passed:?}"
        );

        let mut hit = sim_all(&mesh, &settings, &frozen, None, area);
        hit.set_colliders(Arc::new(ClothColliders::from_triangles(plane_triangles(
            0.0, 4.0,
        ))));
        hit.activate_all();
        hit.add_raw_force(0, DVec3::new(0.0, 0.0, -100.0));
        hit.finish_step();
        let stopped = hit.world_position(0).unwrap();
        assert!((stopped.x).abs() < 1e-12 && (stopped.y).abs() < 1e-12);
        assert!(
            (stopped.z - CLOTH_COLLISION_OFFSET).abs() < 1e-12,
            "stopped at {stopped:?}"
        );

        // Oblique crossing: lateral movement past the surface keeps 35 %,
        // the normal gains the 0.005 offset.
        let mut oblique = sim_all(&mesh, &settings, &frozen, None, area);
        oblique.set_colliders(Arc::new(ClothColliders::from_triangles(plane_triangles(
            0.0, 4.0,
        ))));
        oblique.activate_all();
        oblique.add_raw_force(0, DVec3::new(-50.0, 0.0, -100.0));
        oblique.finish_step();
        let p = oblique.world_position(0).unwrap();
        assert!((p.x + 0.24).abs() < 1e-12, "friction result {p:?}");
        assert!(p.y.abs() < 1e-12);
        assert!((p.z - CLOTH_COLLISION_OFFSET).abs() < 1e-12);
    }

    #[test]
    fn cloth_collision_uses_the_nearest_of_several_colliders() {
        let mesh = point_mesh(DVec3::new(0.0, 0.0, 0.2));
        let mut settings = settings_no_gravity();
        settings.cloth_damping = 1.0;
        let frozen = vec![false];
        let area = global(&settings);
        let mut sim = sim_all(&mesh, &settings, &frozen, None, area);
        let mut tris = plane_triangles(0.0, 4.0);
        tris.extend(plane_triangles(0.1, 4.0));
        sim.set_colliders(Arc::new(ClothColliders::from_triangles(tris)));
        sim.activate_all();
        sim.add_raw_force(0, DVec3::new(0.0, 0.0, -100.0));
        sim.finish_step();
        let p = sim.world_position(0).unwrap();
        assert!(
            (p.z - (0.1 + CLOTH_COLLISION_OFFSET)).abs() < 1e-12,
            "nearest plane should win: {p:?}"
        );
        // An empty collider set leaves the simulation untouched.
        sim.activate_all();
        sim.set_colliders(Arc::new(ClothColliders::empty()));
        sim.add_raw_force(0, DVec3::new(0.0, 0.0, -10.0));
        sim.finish_step();
        assert!(sim.world_position(0).unwrap().z < 0.1);
    }

    #[test]
    fn cloth_mirrored_item_transform_keeps_normals_outward() {
        // A negative-determinant placement flips the face winding in world
        // space; the press-time normals stay outward (Target::orient).
        let mesh = grid(2);
        let settings = settings_no_gravity();
        let frozen = vec![false; mesh.vertices.len()];
        let world = DMat4::from_scale(DVec3::new(-2.0, 2.0, 2.0));
        let sim = ClothSim::new(&mesh, world, &settings, &frozen, None, global(&settings)).unwrap();
        for (local, world_pos) in mesh.vertices.iter().zip(sim.initial_positions()) {
            assert_eq!(*world_pos, world.transform_point3(*local));
        }
        for normal in sim.initial_normals() {
            assert!(
                (*normal - DVec3::Z).length() < 1e-12,
                "outward normal expected, got {normal:?}"
            );
        }
    }
}
