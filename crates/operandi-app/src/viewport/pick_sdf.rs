//! Picking an SDF item by its march box (TET-SDF): the box is the item's
//! only viewport representation, so a click on it selects the item as a
//! click on a mesh's surface does. The box is a volume: a mesh in front of
//! it still wins, but a click anywhere inside its drawn extent picks the
//! SDF item. `SdfItem::scaled_bounds` applies Field Scale before the item's
//! world matrix, so the pickable volume follows the box the viewport draws
//! (including a refused item's actual transformed box).
use super::*;

/// A ray direction component below this is parallel to the box's faces.
const RAY_PARALLEL_EPSILON: f64 = 1e-12;

impl Operandi {
    /// The nearest SDF item whose march box the ray through `p` enters, with
    /// the world depth of the entry point. Items that can't be picked in 3D
    /// views (Select No, CP-A01) and boxes that aren't drawn are passed
    /// over.
    pub(crate) fn pick_sdf_box(&self, p: Pos2, r: Rect) -> Option<(u64, f64)> {
        let scene = &self.editor.scene;
        let (origin, direction) = self.camera.ray(p, r);
        let mut best: Option<(f64, u64)> = None;
        for item in &scene.items {
            let Some(sdf) = &item.sdf else { continue };
            if !item.is_viewport_selectable()
                || !scene.shows(item)
                || !scene.drawn_in_viewport(item.id, true)
            {
                continue;
            }
            let Ok(world) = scene.world_matrix(item.id) else {
                continue;
            };
            let inverse = world.inverse();
            let (lo, hi) = sdf.scaled_bounds();
            let local_origin = inverse.transform_point3(origin);
            let local_direction = inverse.transform_vector3(direction);
            if !local_origin.is_finite()
                || !local_direction.is_finite()
                || !lo.is_finite()
                || !hi.is_finite()
            {
                continue;
            }
            let Some(t) = ray_box(local_origin, local_direction, lo, hi) else {
                continue;
            };
            let entry = world.transform_point3(local_origin + local_direction * t);
            let depth = (entry - origin).dot(direction);
            if depth.is_finite() && depth > 0.0 && best.is_none_or(|(d, _)| depth < d) {
                best = Some((depth, item.id));
            }
        }
        best.map(|(depth, id)| (id, depth))
    }
}

/// Where the ray `origin + direction * t` enters `lo..hi`, as `t`, or
/// `None` when it misses or the box is entirely behind `origin`. A ray that
/// starts inside enters at 0.
pub(super) fn ray_box(origin: DVec3, direction: DVec3, lo: DVec3, hi: DVec3) -> Option<f64> {
    let mut enter = f64::NEG_INFINITY;
    let mut exit = f64::INFINITY;
    for axis in 0..3 {
        let (o, d) = (origin[axis], direction[axis]);
        if d.abs() < RAY_PARALLEL_EPSILON {
            // Parallel to this pair of faces: outside either one misses.
            if o < lo[axis] || o > hi[axis] {
                return None;
            }
            continue;
        }
        let inv = 1.0 / d;
        let (mut a, mut b) = ((lo[axis] - o) * inv, (hi[axis] - o) * inv);
        if a > b {
            std::mem::swap(&mut a, &mut b);
        }
        enter = enter.max(a);
        exit = exit.min(b);
        if enter > exit {
            return None;
        }
    }
    (exit >= 0.0).then(|| enter.max(0.0))
}
