//! OSL material tags reach the neutral render packet.
//!
//! Cycles still renders the tag's Principled surface; this test only checks
//! that the source is not lost on the way from the scene to `RenderMesh`,
//! where the tetopath packet reads it.
use super::*;
use operandi_core::mesh::Mesh;
use operandi_core::osl::{OslParameter, OslRole, OslShader};

#[test]
fn a_material_tags_osl_source_reaches_its_render_mesh() {
    let mut scene = Scene::default();
    scene.new_mesh().unwrap();
    let item = scene.items.last_mut().unwrap();
    item.mesh = Mesh::box_mesh(DVec3::ZERO, DVec3::ONE, 1).unwrap().into();
    // An empty tag means the stored `Default` material, so name it.
    for face in &mut item.mesh.faces {
        face.material = "ball1".into();
    }
    let material = operandi_core::Material {
        osl: Some(OslShader {
            source: "shader s(output color c = 0) { c = color(1); }".into(),
            role: OslRole::Surface,
            parameters: [("gain".into(), OslParameter::Float(2.0))]
                .into_iter()
                .collect(),
        }),
        ..Default::default()
    };
    scene.materials.insert("ball1".into(), material);

    let meshes = scene_meshes(&scene).unwrap();
    assert!(meshes.iter().any(|m| {
        m.shader
            .as_ref()
            .and_then(|s| s.osl.as_ref())
            .is_some_and(|osl| osl.source.contains("shader s"))
    }));
}

#[test]
fn another_materials_osl_does_not_leak_onto_a_tag_without_one() {
    let mut scene = Scene::default();
    scene.new_mesh().unwrap();
    scene.items.last_mut().unwrap().mesh =
        Mesh::box_mesh(DVec3::ZERO, DVec3::ONE, 1).unwrap().into();
    // The box's faces keep the empty (default) tag; only `ball1` has OSL.
    scene.materials.insert(
        "ball1".into(),
        operandi_core::Material {
            osl: Some(OslShader {
                source: "shader other() { }".into(),
                ..Default::default()
            }),
            ..Default::default()
        },
    );
    let meshes = scene_meshes(&scene).unwrap();
    assert!(
        meshes
            .iter()
            .all(|m| { m.shader.as_ref().is_none_or(|s| s.osl.is_none()) })
    );
}
