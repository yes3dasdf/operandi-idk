//! Tests for tetopath-native graphs kept in Operandi scenes.
use super::*;

const SCENE: &str = r#"{
  "format": "tetopath-scene",
  "version": 1,
  "items": [
    {"id": 1, "name": "camera", "type": "Camera", "channels": {}},
    {"id": 2, "name": "sun", "type": "SunLight", "channels": {}},
    {"id": 3, "name": "Paint", "type": "Material", "channels": {
      "model": {"type": "string", "v": "Specular"},
      "roughness": {"type": "float", "v": 0.4}
    }},
    {"id": 4, "name": "paintImage", "type": "TexImage", "channels": {
      "file": {"type": "string", "v": "paint.ppm"}
    }},
    {"id": 5, "name": "orb", "type": "Sphere", "channels": {}}
  ],
  "links": [
    {"from": {"node": 4, "channel": "output"}, "to": {"item": 3, "channel": "albedo"}}
  ]
}"#;

#[test]
fn a_scene_graph_keeps_only_the_material_it_feeds() {
    let value: Value = serde_json::from_str(SCENE).unwrap();
    let mut refused = Vec::new();
    let graphs = scene_graphs(&value, &mut refused).unwrap();
    assert!(refused.is_empty());
    assert_eq!(graphs.len(), 1);
    let graph = &graphs[0];
    assert_eq!(graph.root().map(|i| i.id), Some(3));
    assert_eq!(graph.name(), "Paint");
    assert_eq!(
        graph
            .items
            .iter()
            .map(|i| i.name.as_str())
            .collect::<Vec<_>>(),
        ["Paint", "paintImage"]
    );
    assert_eq!(graph.links.len(), 1);
    graph.validate().unwrap();
}

#[test]
fn a_material_library_entry_becomes_a_stored_graph() {
    let library = r#"{
      "format": "tetopath-material-library",
      "version": 1,
      "entries": [{
        "id": "lib/Steel",
        "name": "Steel",
        "root": 1,
        "items": [
          {"id": 1, "name": "Steel", "type": "Material", "channels": {
            "model": {"type": "string", "v": "Metal"},
            "roughness": {"type": "float", "v": 0.2}
          }}
        ],
        "links": []
      }]
    }"#;
    assert!(is_library(library));
    let imported = import_text(library, None).unwrap();
    assert_eq!(imported.graphs.len(), 1);
    let graph = imported.graphs[0].tetograph.as_ref().expect("tetograph");
    assert_eq!(graph.name(), "Steel");
    assert_eq!(graph.root().unwrap().channels["model"].value, "Metal");
}

#[test]
fn the_shipped_material_library_imports() {
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("../../renderer/tetopath/library/example2.json");
    let text = std::fs::read_to_string(&path).expect("the shipped library");
    let imported = import_text(&text, path.parent()).expect("library import");
    assert_eq!(imported.graphs.len(), 22);
    assert!(imported.refused.is_empty(), "{:?}", imported.refused);
    assert!(
        imported
            .graphs
            .iter()
            .all(|g| g.tetograph.as_ref().is_some_and(|t| t.root().is_some()))
    );
}

#[test]
fn a_bad_channel_type_is_refused() {
    let graph = Tetograph {
        root: 1,
        items: vec![TetographItem {
            id: 1,
            name: "Steel".into(),
            kind: "Material".into(),
            channels: BTreeMap::from([(
                "roughness".into(),
                TetographChannel {
                    kind: "float".into(),
                    value: Value::String("not a number".into()),
                },
            )]),
        }],
        links: vec![],
    };
    let e = graph.validate().unwrap_err().to_string();
    assert!(e.contains("roughness"), "{e}");
}

#[test]
fn pictures_resolve_against_the_scene_folder_and_repath() {
    let dir = std::env::temp_dir().join(format!("tetograph-images-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    std::fs::write(dir.join("paint.ppm"), b"P6\n1 1\n255\n\0\0\0").unwrap();
    let imported = import_text(SCENE, Some(&dir)).unwrap();
    let graph = imported.graphs[0].tetograph.as_ref().expect("tetograph");
    let resolved = dir.join("paint.ppm");
    assert_eq!(
        graph.image_paths().collect::<Vec<_>>(),
        [resolved.to_string_lossy().as_ref()]
    );
    assert_eq!(imported.images, vec![resolved.clone()]);

    let target = dir.join("sourceimages").join("paint.ppm");
    let mut moved = std::collections::HashMap::new();
    moved.insert(resolved, target.clone());
    let mut graph = imported.graphs[0].tetograph.clone().unwrap();
    graph.repath_images(&moved);
    assert_eq!(
        graph.image_paths().collect::<Vec<_>>(),
        [target.to_string_lossy().as_ref()]
    );
    std::fs::remove_dir_all(&dir).ok();
}

#[test]
fn the_node_view_has_one_box_per_item() {
    let value: Value = serde_json::from_str(SCENE).unwrap();
    let mut refused = Vec::new();
    let graph = scene_graphs(&value, &mut refused).unwrap().remove(0);
    let view = graph.view();
    assert_eq!(view.nodes.len(), 2);
    assert_eq!(view.links.len(), 1);
    assert_eq!(view.output, "Paint");
}
