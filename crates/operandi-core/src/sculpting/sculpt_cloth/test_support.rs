// SPDX-FileCopyrightText: 2024 Blender Authors
// SPDX-FileCopyrightText: 2026 Operandi contributors
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Shared test meshes and helpers for the cloth port (CB-1/CB-2).

use super::sim::{ClothFalloff, ClothSim};
use super::{ClothSettings, ClothSimArea};
use crate::{Face, Mesh};
use glam::{DMat4, DVec3};

pub(crate) fn face(vertices: Vec<u32>) -> Face {
    Face {
        vertices,
        uv: None,
        material: String::new().into(),
        smooth: false,
        part: None,
        material_label: None,
    }
}

/// Flat grid over [-0.5, 0.5]² on z = 0 with outward +Z normals.
pub(crate) fn grid(n: u32) -> Mesh {
    let mut mesh = Mesh::default();
    for j in 0..=n {
        for i in 0..=n {
            mesh.vertices.push(DVec3::new(
                i as f64 / n as f64 - 0.5,
                j as f64 / n as f64 - 0.5,
                0.,
            ));
        }
    }
    for j in 0..n {
        for i in 0..n {
            let a = j * (n + 1) + i;
            mesh.faces.push(face(vec![a, a + 1, a + n + 2, a + n + 1]));
        }
    }
    mesh
}

/// Octahedron of radius 1, faces wound outward.
pub(crate) fn sphere() -> Mesh {
    let mut mesh = Mesh {
        vertices: vec![
            DVec3::X,
            DVec3::NEG_X,
            DVec3::Y,
            DVec3::NEG_Y,
            DVec3::Z,
            DVec3::NEG_Z,
        ],
        ..Default::default()
    };
    for vertices in [
        vec![0, 2, 4],
        vec![2, 1, 4],
        vec![1, 3, 4],
        vec![3, 0, 4],
        vec![2, 0, 5],
        vec![1, 2, 5],
        vec![3, 1, 5],
        vec![0, 3, 5],
    ] {
        mesh.faces.push(face(vertices));
    }
    mesh
}

pub(crate) fn edge_mesh(a: DVec3, b: DVec3) -> Mesh {
    let mut mesh = Mesh {
        vertices: vec![a, b],
        ..Default::default()
    };
    mesh.faces.push(face(vec![0, 1]));
    mesh
}

pub(crate) fn point_mesh(p: DVec3) -> Mesh {
    Mesh {
        vertices: vec![p],
        ..Default::default()
    }
}

/// Unconnected points with no faces or edges: forces act independently,
/// with no structural solver propagation.
pub(crate) fn free_points(points: &[DVec3]) -> Mesh {
    Mesh {
        vertices: points.to_vec(),
        ..Default::default()
    }
}

pub(crate) fn settings_no_gravity() -> ClothSettings {
    ClothSettings {
        gravity: 0.0,
        ..ClothSettings::default()
    }
}

pub(crate) fn global(settings: &ClothSettings) -> ClothFalloff {
    ClothFalloff::new(ClothSimArea::Global, DVec3::ZERO, 1.0, settings)
}

pub(crate) fn make(
    mesh: &Mesh,
    settings: &ClothSettings,
    frozen: &[bool],
    falloff: Option<&[f64]>,
    area: ClothFalloff,
) -> ClothSim {
    ClothSim::new(mesh, DMat4::IDENTITY, settings, frozen, falloff, area).unwrap()
}

pub(crate) fn sim_all(
    mesh: &Mesh,
    settings: &ClothSettings,
    frozen: &[bool],
    falloff: Option<&[f64]>,
    area: ClothFalloff,
) -> ClothSim {
    let mut sim = make(mesh, settings, frozen, falloff, area);
    sim.ensure_all();
    sim
}

pub(crate) fn step_all(sim: &mut ClothSim) {
    sim.activate_all();
    sim.step();
}
