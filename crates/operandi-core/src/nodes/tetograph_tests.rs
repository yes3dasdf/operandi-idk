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

/// The root Material's unlinked numeric/colour channels are its exposed
/// inputs (the universal-material set); a linked channel (driven by a
/// texture) and the string model are not.
#[test]
fn root_material_channels_become_exposed_inputs() {
    let graph: Tetograph = serde_json::from_value(serde_json::json!({
        "root": 1,
        "items": [
            {"id": 1, "name": "Universal", "type": "Material", "channels": {
                "model": {"type": "string", "v": "Specular"},
                "albedo": {"type": "color", "v": [0.5, 0.5, 0.5]},
                "roughness": {"type": "float", "v": 0.35},
                "specular": {"type": "float", "v": 1},
                "ior": {"type": "float", "v": 1.45},
                "transmission": {"type": "float", "v": 0.25},
                "fakeShadows": {"type": "bool", "v": false}
            }},
            {"id": 2, "name": "grain", "type": "TexNoise", "channels": {}}
        ],
        "links": [
            {"from": {"node": 2, "channel": "output"},
             "to": {"item": 1, "channel": "roughness"}}
        ]
    }))
    .unwrap();
    let exposed = graph.exposed();
    assert_eq!(
        exposed.iter().map(|e| e.name.as_str()).collect::<Vec<_>>(),
        ["albedo", "specular", "ior", "transmission"]
    );
    let albedo = &exposed[0];
    assert_eq!(albedo.kind, super::super::node_graph::SocketType::Rgba);
    assert_eq!(albedo.default_value()[..3], [0.5, 0.5, 0.5]);
    assert_eq!((exposed[2].min, exposed[2].max), (Some(1.), Some(4.)));
    assert_eq!(graph.view().exposed.len(), exposed.len());
}

/// A layer's values write into the root Material's channels; a linked
/// channel keeps its driver and an unknown name is ignored.
#[test]
fn layer_overrides_write_into_root_channels() {
    let mut graph: Tetograph = serde_json::from_value(serde_json::json!({
        "root": 1,
        "items": [
            {"id": 1, "name": "Universal", "type": "Material", "channels": {
                "albedo": {"type": "color", "v": [0.5, 0.5, 0.5]},
                "roughness": {"type": "float", "v": 0.35},
                "transmission": {"type": "float", "v": 0.25}
            }},
            {"id": 2, "name": "grain", "type": "TexNoise", "channels": {}}
        ],
        "links": [
            {"from": {"node": 2, "channel": "output"},
             "to": {"item": 1, "channel": "roughness"}}
        ]
    }))
    .unwrap();
    let mut overrides = std::collections::BTreeMap::new();
    overrides.insert("albedo".to_owned(), vec![0.1, 0.2, 0.3]);
    overrides.insert("transmission".to_owned(), vec![0.5]);
    overrides.insert("roughness".to_owned(), vec![0.9]);
    overrides.insert("nope".to_owned(), vec![1.]);
    graph.apply_overrides(&overrides);
    let root = graph.root().unwrap();
    assert_eq!(
        root.channels["albedo"].value,
        serde_json::json!([0.1, 0.2, 0.3])
    );
    assert_eq!(root.channels["transmission"].value, serde_json::json!(0.5));
    assert_eq!(root.channels["roughness"].value, serde_json::json!(0.35));
}

/// A tetograph layer's overrides validate against the graph's own exposed
/// channels (its flat `material.exposed` list is empty): a root channel
/// passes, an unknown name still refuses.
#[test]
fn tetograph_layer_overrides_validate_in_a_scene() {
    let library = r#"{
      "format": "tetopath-material-library",
      "version": 1,
      "entries": [{
        "id": "lib/Paint",
        "name": "Paint",
        "root": 1,
        "items": [
          {"id": 1, "name": "Paint", "type": "Material", "channels": {
            "model": {"type": "string", "v": "Specular"},
            "albedo": {"type": "color", "v": [0.5, 0.5, 0.5]},
            "roughness": {"type": "float", "v": 0.4}
          }}
        ],
        "links": []
      }]
    }"#;
    let imported = import_text(library, None).unwrap();
    let mut scene = crate::Scene::default();
    let layer = scene
        .put_node_graph_for_tag("paint", imported.graphs.into_iter().next().unwrap())
        .unwrap();
    let set_overrides = |scene: &mut crate::Scene, overrides: BTreeMap<String, Vec<f64>>| {
        if let Some(node) = scene.shader_tree.nodes.iter_mut().find(|n| n.id == layer)
            && let crate::shader_tree::NodeKind::NodeMaterial(nm) = &mut node.kind
        {
            nm.overrides = overrides;
        }
    };
    set_overrides(
        &mut scene,
        BTreeMap::from([
            ("albedo".to_owned(), vec![0.1, 0.2, 0.3]),
            ("roughness".to_owned(), vec![0.9]),
        ]),
    );
    scene.validate().unwrap();
    set_overrides(&mut scene, BTreeMap::from([("nope".to_owned(), vec![1.])]));
    let e = scene.validate().unwrap_err().to_string();
    assert!(e.contains("no input"), "{e}");
}

/// Editor edits: set/add channels, add/remove items, connect/disconnect,
/// with the root protected and the result validated.
#[test]
fn editor_edits_change_channels_items_and_wires() {
    let mut graph: Tetograph = serde_json::from_value(serde_json::json!({
        "root": 1,
        "items": [
            {"id": 1, "name": "Universal", "type": "Material", "channels": {
                "albedo": {"type": "color", "v": [0.5, 0.5, 0.5]}
            }}
        ],
        "links": []
    }))
    .unwrap();
    // A catalogued texture node joins, wired into albedo.
    let noise = Tetograph::template_item("TexNoise", 2, "Value Noise".into()).unwrap();
    graph
        .apply_edit(TetographEdit::AddItem { item: noise })
        .unwrap();
    let link = TetographLink {
        from: TetographRef {
            node: 2,
            item: 0,
            channel: "output".into(),
        },
        to: TetographRef {
            node: 0,
            item: 1,
            channel: "albedo".into(),
        },
    };
    graph
        .apply_edit(TetographEdit::Connect { link: link.clone() })
        .unwrap();
    assert_eq!(graph.links.len(), 1);
    // A channel edit lands, including a channel the item did not have.
    graph
        .apply_edit(TetographEdit::SetChannel {
            item: 2,
            channel: "scale".into(),
            value: TetographChannel {
                kind: "vec3".into(),
                value: serde_json::json!([5, 5, 5]),
            },
        })
        .unwrap();
    graph
        .apply_edit(TetographEdit::SetChannel {
            item: 1,
            channel: "roughness".into(),
            value: TetographChannel {
                kind: "float".into(),
                value: serde_json::json!(0.7),
            },
        })
        .unwrap();
    assert_eq!(
        graph.root().unwrap().channels["roughness"].value,
        serde_json::json!(0.7)
    );
    // Disconnect, then remove the node (its wires go with it); the root
    // itself cannot be removed.
    graph
        .apply_edit(TetographEdit::Disconnect { link })
        .unwrap();
    assert!(graph.links.is_empty());
    assert!(
        graph
            .apply_edit(TetographEdit::RemoveItem { item: 1 })
            .is_err()
    );
    graph
        .apply_edit(TetographEdit::RemoveItem { item: 2 })
        .unwrap();
    assert_eq!(graph.items.len(), 1);
    graph.validate().unwrap();
}

/// The Node View's Tetopath menu catalog: every enabled shader entry
/// instantiates a valid graph (rooted at its Material, or at a Universal
/// Material for texture/auxiliary entries), and disabled entries refuse
/// with a reason instead of a placebo node.
#[test]
fn every_enabled_catalog_entry_builds_a_valid_graph() {
    use crate::tetograph_catalog::{CATALOG, entry};
    let universal = entry("spectral-universal").expect("universal entry");
    let graph = Tetograph::from_catalog(universal, 1).expect("universal graph");
    let root = graph.root().expect("root material");
    assert_eq!(root.name, "Universal Material");
    assert_eq!(root.channels["model"].value, serde_json::json!("Specular"));
    assert_eq!(root.channels["ior"].value, serde_json::json!(1.45));

    let mut enabled = 0;
    for e in CATALOG {
        if e.enabled {
            enabled += 1;
            let g = Tetograph::from_catalog(e, 1)
                .unwrap_or_else(|| panic!("{} should instantiate", e.id));
            assert!(g.root().is_some(), "{} has no Material root", e.id);
        } else {
            assert!(Tetograph::from_catalog(e, 1).is_none(), "{}", e.id);
            assert!(!e.note.is_empty(), "{} disabled without a reason", e.id);
            assert!(e.nodes.is_empty(), "{} disabled with nodes", e.id);
        }
    }
    assert!(enabled >= 20, "only {enabled} enabled shader entries");
    // A texture entry converts onto a Universal Material root.
    let checker = Tetograph::from_catalog(entry("texture-checker").unwrap(), 1).unwrap();
    assert_eq!(checker.root().unwrap().name, "Universal Material");
    assert!(checker.items.iter().any(|i| i.kind == "TexChecker"));
}

/// A chain entry adds its wired items to an existing graph in one batch
/// edit, names uniquified against it.
#[test]
fn a_catalog_chain_adds_wired_items_in_one_edit() {
    use crate::tetograph_catalog::entry;
    let mut graph = Tetograph::from_catalog(entry("spectral-universal").unwrap(), 1).unwrap();
    let (items, links) = graph.catalog_additions(entry("chain-metal-noise").unwrap(), 100);
    assert_eq!(items.len(), 2);
    assert_eq!(links.len(), 1);
    assert_eq!(links[0].to.channel, "roughness");
    graph
        .apply_edit(TetographEdit::AddItems { items, links })
        .unwrap();
    graph.validate().unwrap();
    // Adding the same chain again uniquifies its names.
    let (items, _) = graph.catalog_additions(entry("chain-metal-noise").unwrap(), 200);
    assert!(items.iter().all(|i| i.name.ends_with('2')));
}
