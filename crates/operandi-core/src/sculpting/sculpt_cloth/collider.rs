// SPDX-FileCopyrightText: 2024 Blender Authors
// SPDX-FileCopyrightText: 2026 Operandi contributors
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Adapted from Blender's sculpt Cloth collision
// (`source/blender/editors/sculpt_paint/mesh/sculpt_cloth.cc`:
// `cloth_brush_collider_cache_create`, `cloth_brush_collision_cb` and
// `cloth_brush_solve_collision` at commit 7f422d1ccdcf). Blender is
// GPL-2.0-or-later; this module stays under that licence (see
// docs/DEPENDENCIES.md, "Blender sculpt Cloth brush settings").

//! Static mesh colliders for the Cloth brush and Cloth Filter (CB-5).
//!
//! [`ClothColliders::from_scene`] gathers every shown mesh item except the
//! active sculpt targets as world-space triangles at the stroke press (or
//! filter invocation), and builds one bounding volume hierarchy over them.
//! Colliders do not follow animated or deformed meshes: they stay where
//! they were when the stroke started (provisional, CLOTH-Q11).
//!
//! [`ClothColliders::closest`] is the ray callback equivalent: the nearest
//! two-sided triangle hit along a ray, with the triangle's wound normal.

use crate::Scene;
use glam::DVec3;

/// Blender `cloth_brush_solve_collision`'s maximum ray distance, metres.
pub const CLOTH_COLLISION_MAX_DISTANCE: f64 = 0.3;
/// Blender's collision surface offset (`collision_disp = hit.no * 0.005`).
pub const CLOTH_COLLISION_OFFSET: f64 = 0.005;
/// Blender's `friction_factor` in the collision resolve.
pub const CLOTH_COLLISION_FRICTION: f64 = 0.35;
/// Segments shorter than this (metres) are skipped as degenerate rays.
const MIN_RAY_LENGTH: f64 = 1e-9;
/// Triangles per BVH leaf.
const LEAF: usize = 4;

/// One triangle hit in world space: point, wound normal and ray distance.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ClothHit {
    pub point: DVec3,
    pub normal: DVec3,
    pub distance: f64,
}

/// World-space triangles of the scene's collider meshes, in a BVH.
#[derive(Clone, Default)]
pub struct ClothColliders {
    bvh: Option<Bvh>,
}

impl ClothColliders {
    /// Empty collider set (collision does nothing).
    pub fn empty() -> Self {
        Self::default()
    }

    /// Gathers every shown mesh item of `scene` except `exclude` (the active
    /// targets), transformed into world space now and kept static for the
    /// stroke. Hidden items, non-mesh items and items with invalid
    /// placements are skipped.
    pub fn from_scene(scene: &Scene, exclude: &[u64]) -> Self {
        let hidden = scene.display_hidden();
        let mut tris = Vec::new();
        for item in scene.items.iter() {
            if !item.is_mesh()
                || !scene.shows(item)
                || hidden.contains(&item.id)
                || exclude.contains(&item.id)
            {
                continue;
            }
            let Ok(world) = scene.world_matrix(item.id) else {
                continue;
            };
            if !world.is_finite() {
                continue;
            }
            let mesh = &item.mesh;
            if mesh.vertices.is_empty() || mesh.faces.is_empty() {
                continue;
            }
            let points: Vec<DVec3> = mesh
                .vertices
                .iter()
                .map(|&p| world.transform_point3(p))
                .collect();
            if points.iter().any(|p| !p.is_finite()) {
                continue;
            }
            for face in 0..mesh.faces.len() {
                let Ok(surface) = mesh.surface_triangles(face) else {
                    continue;
                };
                // `surface_triangles` yields corner indices into the face.
                let corners = &mesh.faces[face].vertices;
                for [a, b, c] in surface {
                    if let (Some(&a), Some(&b), Some(&c)) =
                        (corners.get(a), corners.get(b), corners.get(c))
                        && let (Some(&a), Some(&b), Some(&c)) = (
                            points.get(a as usize),
                            points.get(b as usize),
                            points.get(c as usize),
                        )
                    {
                        tris.push([a, b, c]);
                    }
                }
            }
        }
        Self::from_triangles(tris)
    }

    /// Builds the collider set directly from world-space triangles (tests).
    pub fn from_triangles(tris: Vec<[DVec3; 3]>) -> Self {
        Self {
            bvh: (!tris.is_empty()).then(|| Bvh::new(tris)),
        }
    }

    /// True when there are no collider triangles.
    pub fn is_empty(&self) -> bool {
        self.bvh.is_none()
    }

    /// Number of collider triangles.
    pub fn triangle_count(&self) -> usize {
        self.bvh.as_ref().map_or(0, |b| b.tris.len())
    }

    /// The nearest hit along unit `direction` from `origin`, within `max`
    /// metres, both sides of the triangles.
    pub fn closest(&self, origin: DVec3, direction: DVec3, max: f64) -> Option<ClothHit> {
        if max <= 0.0 || !origin.is_finite() || !direction.is_finite() {
            return None;
        }
        let bvh = self.bvh.as_ref()?;
        let (tri, distance) = bvh.closest(origin, direction, max)?;
        let corners = &bvh.tris[tri as usize];
        let normal = (corners[1] - corners[0])
            .cross(corners[2] - corners[0])
            .try_normalize()?;
        Some(ClothHit {
            point: origin + direction * distance,
            normal,
            distance,
        })
    }
}

/// Resolves one cloth point's world movement against `colliders` as Blender's
/// `cloth_brush_solve_collision` does: raycast from `previous` to `current`
/// within 0.3 m and, on a hit, leave the point on the hit plane at the
/// friction factor plus the small surface offset. Returns the new position.
pub fn resolve_collision(
    colliders: &ClothColliders,
    previous: DVec3,
    current: DVec3,
) -> Option<DVec3> {
    if colliders.is_empty() {
        return None;
    }
    let delta = current - previous;
    let length = delta.length();
    if !length.is_finite() || length <= MIN_RAY_LENGTH {
        return None;
    }
    let direction = delta / length;
    // Blender starts the hit distance at the segment length and casts at
    // most 0.3 m, so only hits within both count.
    let max = length.min(CLOTH_COLLISION_MAX_DISTANCE);
    let hit = colliders.closest(previous, direction, max)?;
    let collision_disp = hit.normal * CLOTH_COLLISION_OFFSET;
    // closest_to_plane_v3: project the current position onto the hit plane.
    let pos_on_plane = current - hit.normal * (current - hit.point).dot(hit.normal);
    let movement_disp = (pos_on_plane - hit.point) * CLOTH_COLLISION_FRICTION;
    Some(hit.point + movement_disp + collision_disp)
}

#[derive(Clone, Copy, Debug)]
struct Node {
    min: DVec3,
    max: DVec3,
    /// Leaf: first index into `order`; inner: the right child (the left
    /// child is the next node).
    start: u32,
    /// Leaf: triangle count; inner: 0.
    count: u32,
}

#[derive(Clone)]
struct Bvh {
    nodes: Vec<Node>,
    order: Vec<u32>,
    tris: Vec<[DVec3; 3]>,
}

impl Bvh {
    fn new(tris: Vec<[DVec3; 3]>) -> Self {
        let mut order: Vec<u32> = (0..tris.len() as u32).collect();
        let centroids: Vec<DVec3> = tris.iter().map(|t| (t[0] + t[1] + t[2]) / 3.0).collect();
        let mut nodes = Vec::with_capacity(tris.len() / 2 + 1);
        if !tris.is_empty() {
            build(&tris, &centroids, &mut order, 0, tris.len(), &mut nodes);
        }
        Self { nodes, order, tris }
    }

    /// Nearest triangle along unit `dir` within `max`: `(triangle, t)`.
    fn closest(&self, origin: DVec3, dir: DVec3, max: f64) -> Option<(u32, f64)> {
        if self.nodes.is_empty() {
            return None;
        }
        let inv = dir.recip();
        let mut best: Option<(u32, f64)> = None;
        let mut limit = max;
        let mut stack = [0u32; 64];
        let mut top = 1;
        while top > 0 {
            top -= 1;
            let at = stack[top];
            let node = self.nodes[at as usize];
            if !slab(origin, inv, node.min, node.max, limit) {
                continue;
            }
            if node.count > 0 {
                let start = node.start as usize;
                for &tri in &self.order[start..start + node.count as usize] {
                    if let Some(t) = intersect(&self.tris[tri as usize], origin, dir, limit) {
                        limit = t;
                        best = Some((tri, t));
                    }
                }
            } else if top + 2 <= stack.len() {
                // The left child is stored right after its parent.
                stack[top] = node.start;
                stack[top + 1] = at + 1;
                top += 2;
            }
        }
        best
    }
}

fn build(
    tris: &[[DVec3; 3]],
    centroids: &[DVec3],
    order: &mut [u32],
    start: usize,
    end: usize,
    nodes: &mut Vec<Node>,
) -> usize {
    let (mut min, mut max) = (DVec3::splat(f64::MAX), DVec3::splat(f64::MIN));
    let (mut cmin, mut cmax) = (DVec3::splat(f64::MAX), DVec3::splat(f64::MIN));
    for &t in &order[start..end] {
        for p in tris[t as usize] {
            min = min.min(p);
            max = max.max(p);
        }
        cmin = cmin.min(centroids[t as usize]);
        cmax = cmax.max(centroids[t as usize]);
    }
    let index = nodes.len();
    nodes.push(Node {
        min,
        max,
        start: start as u32,
        count: (end - start) as u32,
    });
    let extent = cmax - cmin;
    if end - start <= LEAF || extent.max_element() <= 0.0 {
        return index;
    }
    let axis = if extent.x >= extent.y && extent.x >= extent.z {
        0
    } else if extent.y >= extent.z {
        1
    } else {
        2
    };
    let mid = (start + end) / 2;
    order[start..end].select_nth_unstable_by(mid - start, |a, b| {
        centroids[*a as usize][axis].total_cmp(&centroids[*b as usize][axis])
    });
    let left = build(tris, centroids, order, start, mid, nodes);
    debug_assert_eq!(left, index + 1);
    let right = build(tris, centroids, order, mid, end, nodes);
    nodes[index].start = right as u32;
    nodes[index].count = 0;
    index
}

fn slab(origin: DVec3, inv: DVec3, min: DVec3, max: DVec3, limit: f64) -> bool {
    let a = (min - origin) * inv;
    let b = (max - origin) * inv;
    let near = a.min(b).max_element().max(0.0);
    let far = a.max(b).min_element().min(limit);
    near <= far
}

/// Möller–Trumbore, both sides: ray distance `t` in `(0, limit)`.
fn intersect(t: &[DVec3; 3], origin: DVec3, dir: DVec3, limit: f64) -> Option<f64> {
    let e1 = t[1] - t[0];
    let e2 = t[2] - t[0];
    let p = dir.cross(e2);
    let det = e1.dot(p);
    if det.abs() < 1e-12 {
        return None;
    }
    let inv = 1.0 / det;
    let s = origin - t[0];
    let u = s.dot(p) * inv;
    if !(0.0..=1.0).contains(&u) {
        return None;
    }
    let q = s.cross(e1);
    let v = dir.dot(q) * inv;
    if v < 0.0 || u + v > 1.0 {
        return None;
    }
    let d = e2.dot(q) * inv;
    (d > 0.0 && d < limit).then_some(d)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::locator::LocatorKind;
    use crate::sculpt_cloth::test_support::grid;

    fn add_mesh(scene: &mut Scene, name: &str, mesh: crate::Mesh, z: f64) -> u64 {
        scene.new_mesh_named(Some(name.into())).unwrap();
        let id = scene.active().unwrap().id;
        let item = scene.item_mut(id).unwrap();
        item.mesh = mesh.into();
        item.transform.translation = DVec3::new(0.0, 0.0, z);
        id
    }

    #[test]
    fn scene_gathers_only_other_shown_meshes_with_world_transforms() {
        let mut scene = Scene::default();
        let collider = add_mesh(&mut scene, "collider", grid(4), 1.0);
        {
            let item = scene.item_mut(collider).unwrap();
            item.transform.scale = DVec3::new(3.0, 1.0, 1.0);
            item.transform.rotation = DVec3::new(0.0, 0.0, std::f64::consts::FRAC_PI_2);
        }
        let active = add_mesh(&mut scene, "active", grid(4), 0.0);
        let hidden = add_mesh(&mut scene, "hidden", grid(4), 0.0);
        scene.item_mut(hidden).unwrap().visible = false;
        let nonmesh = add_mesh(&mut scene, "nonmesh", grid(4), 0.0);
        scene.item_mut(nonmesh).unwrap().locator = Some(LocatorKind::Group);

        let cols = ClothColliders::from_scene(&scene, &[active]);
        assert_eq!(
            cols.triangle_count(),
            32,
            "only the visible collider counts"
        );
        // Scaled 3x along local X and rotated 90° around Z: local X is world
        // Y, so the plane reaches y = ±1.5 but only x = ±0.5.
        let hit = cols
            .closest(DVec3::new(0.0, 1.2, 2.0), -DVec3::Z, 5.0)
            .expect("scaled and rotated plane should be hit");
        assert!((hit.point.z - 1.0).abs() < 1e-12);
        assert!(
            cols.closest(DVec3::new(1.2, 0.0, 2.0), -DVec3::Z, 5.0)
                .is_none()
        );
    }

    #[test]
    fn scene_keeps_multiple_colliders_and_finds_the_nearest() {
        let mut scene = Scene::default();
        add_mesh(&mut scene, "low", grid(2), 0.2);
        let high = add_mesh(&mut scene, "high", grid(2), 0.7);
        let cols = ClothColliders::from_scene(&scene, &[]);
        assert_eq!(cols.triangle_count(), 16);
        let hit = cols
            .closest(DVec3::new(0.0, 0.0, 2.0), -DVec3::Z, 5.0)
            .unwrap();
        assert!((hit.point.z - 0.7).abs() < 1e-12);
        // Hiding one item leaves only the other.
        scene.item_mut(high).unwrap().visible = false;
        let cols = ClothColliders::from_scene(&scene, &[]);
        assert_eq!(cols.triangle_count(), 8);
        let hit = cols
            .closest(DVec3::new(0.0, 0.0, 2.0), -DVec3::Z, 5.0)
            .unwrap();
        assert!((hit.point.z - 0.2).abs() < 1e-12);
    }

    fn plane(z: f64, half: f64) -> Vec<[DVec3; 3]> {
        let a = DVec3::new(-half, -half, z);
        let b = DVec3::new(half, -half, z);
        let c = DVec3::new(half, half, z);
        let d = DVec3::new(-half, half, z);
        vec![[a, b, c], [a, c, d]]
    }

    #[test]
    fn closest_hit_is_two_sided_and_nearest_of_many() {
        let mut tris = plane(2.0, 4.0);
        tris.extend(plane(1.0, 4.0));
        let cols = ClothColliders::from_triangles(tris);
        let hit = cols
            .closest(DVec3::new(0.0, 0.0, 5.0), -DVec3::Z, 4.0)
            .unwrap();
        assert!((hit.point.z - 2.0).abs() < 1e-12);
        assert!((hit.distance - 3.0).abs() < 1e-12);
        // From below, the same plane still hits, with its wound normal.
        let hit = cols
            .closest(DVec3::new(0.0, 0.0, 0.0), DVec3::Z, 4.0)
            .unwrap();
        assert!((hit.point.z - 1.0).abs() < 1e-12);
        assert!((hit.normal - DVec3::Z).length() < 1e-12);
    }

    #[test]
    fn resolve_places_point_on_hit_plane_with_friction_and_offset() {
        let cols = ClothColliders::from_triangles(plane(0.0, 4.0));
        // A point crossing the plane obliquely from above: its lateral
        // movement beyond the hit keeps 35 %; the normal gets +0.005.
        let prev = DVec3::new(-0.1, 0.0, 0.2);
        let cur = DVec3::new(0.1, 0.0, -0.2);
        let got = resolve_collision(&cols, prev, cur).unwrap();
        // Hits (0, 0, 0); the projection of cur on the plane keeps 35 %.
        assert!((got.x - 0.1 * CLOTH_COLLISION_FRICTION).abs() < 1e-12);
        assert!(got.y.abs() < 1e-12);
        assert!((got.z - CLOTH_COLLISION_OFFSET).abs() < 1e-12);
        // A zero-length move is skipped.
        assert!(resolve_collision(&cols, cur, cur).is_none());
        // A miss leaves the point alone.
        assert!(resolve_collision(&cols, DVec3::Z * 2.0, DVec3::Z * 2.1).is_none());
        // Hits beyond the segment length or the 0.3 m cast limit miss.
        assert!(resolve_collision(&cols, DVec3::Z * 0.2, DVec3::Z * 0.19).is_none());
        assert!(resolve_collision(&cols, DVec3::Z * 0.5, DVec3::Z * -0.5).is_none());
    }
}
