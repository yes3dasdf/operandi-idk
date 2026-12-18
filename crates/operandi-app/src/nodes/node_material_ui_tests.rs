//! Nodes N1 in the app: Import Node Material and its commands.
use crate::tests::{box_app, draw, pointer};
use crate::*;
use operandi_core::shader_tree::NodeKind;

const FIXTURE: &str = concat!(
    env!("CARGO_MANIFEST_DIR"),
    "/../../fixtures/node-graphs/noise_ramp.json"
);

fn node_materials(app: &crate::Operandi) -> Vec<u64> {
    app.editor
        .scene
        .shader_tree
        .nodes
        .iter()
        .filter(|n| matches!(n.kind, NodeKind::NodeMaterial(_)))
        .map(|n| n.id)
        .collect()
}

#[test]
fn import_command_adds_a_selected_layer_in_one_undo_step() {
    let mut app = box_app();
    app.execute(&format!("operandi.nodeMaterial.import filename:{FIXTURE}"));
    let ids = node_materials(&app);
    assert_eq!(ids.len(), 1, "{}", app.status);
    assert_eq!(app.shading.selected, ids);
    // Bare showGraph opens the selected layer's graph.
    app.execute("operandi.nodeMaterial.showGraph");
    assert!(app.graph_window.graph.is_some());
    // setDefault, and ? reads it back.
    let graph = app.editor.scene.shader_tree.node_graphs.graphs[0].id;
    app.execute(&format!(
        "operandi.nodeMaterial.setDefault graph:{graph} input:Roughness value:0.25"
    ));
    app.execute(&format!(
        "operandi.nodeMaterial.setDefault graph:{graph} input:Roughness value:?"
    ));
    assert_eq!(app.status, "0.25");
    app.execute("undo");
    app.execute("undo");
    assert!(node_materials(&app).is_empty());
}

#[test]
fn a_tetopath_scene_imports_as_a_node_material() {
    let mut app = box_app();
    let dir = std::env::temp_dir().join(format!("nm-mrx-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let file = dir.join("Paint.mrx");
    std::fs::write(
        &file,
        r#"{
          "format": "tetopath-scene",
          "version": 1,
          "items": [
            {"id": 1, "name": "Paint", "type": "Material", "channels": {
              "model": {"type": "string", "v": "Specular"},
              "roughness": {"type": "float", "v": 0.4}
            }},
            {"id": 2, "name": "paintImage", "type": "TexImage", "channels": {
              "file": {"type": "string", "v": "paint.ppm"}
            }}
          ],
          "links": [
            {"from": {"node": 2, "channel": "output"},
             "to": {"item": 1, "channel": "albedo"}}
          ]
        }"#,
    )
    .unwrap();
    app.execute(&format!(
        "operandi.nodeMaterial.import filename:{}",
        file.display()
    ));
    let ids = node_materials(&app);
    assert_eq!(ids.len(), 1, "{}", app.status);
    assert_eq!(app.shading.selected, ids);
    let NodeKind::NodeMaterial(material) = &app.editor.scene.shader_tree.get(ids[0]).unwrap().kind
    else {
        panic!("not a Node Material layer");
    };
    let graph = app
        .editor
        .scene
        .shader_tree
        .node_graphs
        .get(material.graph.expect("a graph"))
        .expect("the stored graph");
    let teto = graph.tetograph.as_ref().expect("a tetopath graph");
    assert_eq!(teto.name(), "Paint");
    assert_eq!(teto.items.len(), 2);
    assert_eq!(teto.links.len(), 1);
    // The picture is missing, and the status says so rather than failing.
    assert!(app.status.contains("missing"), "{}", app.status);
    app.execute("undo");
    assert!(node_materials(&app).is_empty());
    std::fs::remove_dir_all(&dir).ok();
}

#[test]
fn bad_files_leave_the_scene_and_say_why() {
    let mut app = box_app();
    let before = app.editor.scene.clone();
    let dir = std::env::temp_dir().join(format!("nm-ui-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let bad = dir.join("bad.json");
    std::fs::write(&bad, "{ not json").unwrap();
    app.execute(&format!(
        "operandi.nodeMaterial.import filename:{}",
        bad.display()
    ));
    assert!(
        app.status.contains("Not a node graph file"),
        "{}",
        app.status
    );
    let text = std::fs::read_to_string(FIXTURE)
        .unwrap()
        .replace("ShaderNodeTexNoise", "ShaderNodeTexBrick");
    let unsupported = dir.join("brick.json");
    std::fs::write(&unsupported, text).unwrap();
    app.execute(&format!(
        "operandi.nodeMaterial.import filename:{}",
        unsupported.display()
    ));
    assert!(
        app.status.contains("Noise Texture") && app.status.contains("ShaderNodeTexBrick"),
        "{}",
        app.status
    );
    std::fs::remove_dir_all(&dir).ok();
    assert_eq!(app.editor.scene, before);
}

#[test]
fn graph_view_lays_out_nodes_from_the_file() {
    let g = operandi_core::node_graph::import(&std::fs::read_to_string(FIXTURE).unwrap(), None)
        .unwrap()
        .remove(0);
    let places = crate::node_material_ui::layout(&g);
    assert_eq!(places.len(), g.material.nodes.len());
    // Left to right as in the file.
    assert!(places.windows(2).all(|w| w[0].x < w[1].x));
}

/// Node editor slice 1: a Material Group shows as its MaterialX graph,
/// made again after an edit, and closing forgets it.
#[test]
fn a_material_group_shows_as_nodes_and_follows_edits() {
    use operandi_core::Command;
    use operandi_core::shader_tree::{NewLayer, ShaderTreeEdit};
    let mut app = box_app();
    app.editor
        .dispatch(Command::ShaderTree(ShaderTreeEdit::Add {
            layer: NewLayer::Group,
            selected: None,
        }))
        .unwrap();
    let group = app
        .editor
        .scene
        .shader_tree
        .nodes
        .iter()
        .rfind(|n| matches!(n.kind, NodeKind::Group(_)))
        .expect("a material group")
        .id;
    app.execute(&format!("operandi.nodeMaterial.showGraph layer:{group}"));
    assert_eq!(app.graph_window.group, Some(group), "{}", app.status);
    assert_eq!(app.graph_window.graph, None);
    let view = app.group_graph(group).unwrap().unwrap();
    let cats: Vec<&str> = view
        .material
        .nodes
        .iter()
        .filter_map(|n| operandi_core::materialx::view::category(&n.idname))
        .collect();
    assert!(cats.contains(&"operandi_surface"), "{cats:?}");
    assert!(cats.contains(&"surfacematerial"), "{cats:?}");
    // An edit (a new revision) makes the view again.
    let revision = app.editor.revision;
    app.editor.revision = revision + 1;
    assert!(app.group_graph(group).unwrap().is_ok());
    assert_eq!(
        app.graph_window.group_view.as_ref().map(|v| v.0),
        Some(revision + 1)
    );
    // A group that's gone closes the view.
    app.execute("undo");
    assert!(app.group_graph(group).is_none());
}

/// A MaterialX graph layer now has a view: its nodes, by category.
#[test]
fn a_materialx_graph_layer_shows_its_nodes() {
    let mut app = box_app();
    let dir = std::env::temp_dir().join(format!("nm-mx-view-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let file = dir.join("grain.mtlx");
    std::fs::write(
        &file,
        r#"<?xml version="1.0"?>
<materialx version="1.39">
  <noise3d name="grain" type="float"><input name="amplitude" type="float" value="0.2" /></noise3d>
  <open_pbr_surface name="s" type="surfaceshader">
    <input name="specular_roughness" type="float" nodename="grain" />
  </open_pbr_surface>
  <surfacematerial name="Grain" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="s" />
  </surfacematerial>
</materialx>"#,
    )
    .unwrap();
    let doc = operandi_core::materialx::read(&file).unwrap();
    let (preset, _) =
        operandi_core::materialx::import::preset(&doc, None, &dir, &|_| Some((2, 2))).unwrap();
    let graph = &preset.scene.shader_tree.node_graphs.graphs[0];
    let view = crate::node_material_ui::materialx_view_for_tests(graph)
        .expect("a MaterialX graph")
        .unwrap();
    let names: Vec<&str> = view
        .material
        .nodes
        .iter()
        .map(|n| n.name.as_str())
        .collect();
    assert_eq!(names, ["grain", "s", "Grain"]);
    let _ = std::fs::remove_dir_all(&dir);
    let _ = &mut app;
}

/// A tetopath `.mrx` scene on disk, as in
/// `a_tetopath_scene_imports_as_a_node_material`.
fn teto_fixture(tag: &str) -> std::path::PathBuf {
    let dir = std::env::temp_dir().join(format!("nm-teto-{tag}-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    std::fs::write(
        dir.join("Paint.mrx"),
        r#"{
          "format": "tetopath-scene",
          "version": 1,
          "items": [
            {"id": 1, "name": "Paint", "type": "Material", "channels": {
              "model": {"type": "string", "v": "Specular"},
              "roughness": {"type": "float", "v": 0.4}
            }},
            {"id": 2, "name": "paintImage", "type": "TexImage", "channels": {
              "file": {"type": "string", "v": "paint.ppm"}
            }}
          ],
          "links": [
            {"from": {"node": 2, "channel": "output"},
             "to": {"item": 1, "channel": "albedo"}}
          ]
        }"#,
    )
    .unwrap();
    dir
}

fn graph_of(app: &crate::Operandi, layer: u64) -> u64 {
    match &app.editor.scene.shader_tree.get(layer).unwrap().kind {
        NodeKind::NodeMaterial(m) => m.graph.expect("a graph"),
        _ => panic!("not a Node Material layer"),
    }
}

fn node_view_popover() -> crate::panel_popover::PopPanel {
    crate::panel_popover::PopPanel::Kind(crate::panel_registry::PanelKind::NodeView)
}

/// `showGraph … popover`: the teto graph (and a Material Group) opens as a
/// popover without docking the Node View panel; again closes it, another
/// graph takes its place.
#[test]
fn tetopath_graph_opens_as_a_popover_and_toggles() {
    let mut app = box_app();
    let dir = teto_fixture("pop");
    app.execute(&format!(
        "operandi.nodeMaterial.import filename:{}",
        dir.join("Paint.mrx").display()
    ));
    let layer = node_materials(&app)[0];
    let graph = graph_of(&app, layer);
    let panel = node_view_popover();
    let line = format!("operandi.nodeMaterial.showGraph layer:{layer} popover");
    app.execute(&line);
    assert_eq!(app.graph_window.graph, Some(graph), "{}", app.status);
    assert_eq!(app.graph_window.layer, Some(layer));
    assert!(
        !app.graph_window.reveal,
        "a popover must not dock the panel"
    );
    assert!(app.panel_popover_open(panel));
    // It draws, wide enough for the canvas and its values panel.
    let ctx = Context::default();
    for _ in 0..2 {
        draw(&mut app, &ctx, vec2(1400., 900.), vec![]);
    }
    let rect = app
        .panel_popover
        .as_ref()
        .and_then(|p| p.rect)
        .expect("the popover drew");
    assert!(rect.width() > 600., "{rect:?}");
    assert!(
        !app.registry_panel_open(crate::panel_registry::PanelKind::NodeView),
        "the docked Node View stays closed"
    );
    // Again for the same graph: closed. Once more: open.
    app.execute(&line);
    assert!(!app.panel_popover_open(panel));
    app.execute(&line);
    assert!(app.panel_popover_open(panel));
    // Another graph takes its place in the open popover.
    app.execute(&format!("operandi.nodeMaterial.import filename:{FIXTURE}"));
    let plain = node_materials(&app)
        .into_iter()
        .find(|&id| id != layer)
        .expect("the plain graph's layer");
    let plain_graph = graph_of(&app, plain);
    app.execute(&format!(
        "operandi.nodeMaterial.showGraph graph:{plain_graph} popover"
    ));
    assert!(app.panel_popover_open(panel), "{}", app.status);
    assert_eq!(app.graph_window.graph, Some(plain_graph));
    // A Material Group pops out the same way.
    use operandi_core::Command;
    use operandi_core::shader_tree::{NewLayer, ShaderTreeEdit};
    app.editor
        .dispatch(Command::ShaderTree(ShaderTreeEdit::Add {
            layer: NewLayer::Group,
            selected: None,
        }))
        .unwrap();
    let group = app
        .editor
        .scene
        .shader_tree
        .nodes
        .iter()
        .rfind(|n| matches!(n.kind, NodeKind::Group(_)))
        .expect("a material group")
        .id;
    app.execute(&format!(
        "operandi.nodeMaterial.showGraph layer:{group} popover"
    ));
    assert_eq!(app.graph_window.group, Some(group), "{}", app.status);
    assert!(!app.graph_window.reveal);
    assert!(app.panel_popover_open(panel));
    std::fs::remove_dir_all(&dir).ok();
}

/// The teto layer's Properties Nodes button (the lowest "Nodes" text on
/// screen is the button's; the Shader Tree's Nodes section header sits
/// higher) opens the popover.
#[test]
fn tetopath_layer_has_a_nodes_popover_button() {
    const SIZE2: Vec2 = vec2(1440., 900.);
    let mut app = box_app();
    let ctx = Context::default();
    theme::install(&ctx);
    app.upper_frame.show_page(1);
    for _ in 0..2 {
        draw(&mut app, &ctx, SIZE2, vec![]);
    }
    let dir = teto_fixture("btn");
    app.execute(&format!(
        "operandi.nodeMaterial.import filename:{}",
        dir.join("Paint.mrx").display()
    ));
    draw(&mut app, &ctx, SIZE2, vec![]);
    let out = draw(&mut app, &ctx, SIZE2, vec![]);
    let candidates: Vec<Pos2> = out
        .shapes
        .iter()
        .filter_map(|s| match &s.shape {
            egui::Shape::Text(t) if t.galley.job.text == "Nodes" => {
                Some(t.visual_bounding_rect().center())
            }
            _ => None,
        })
        .collect();
    let button = candidates
        .iter()
        .copied()
        .max_by(|a, b| a.y.total_cmp(&b.y))
        .unwrap_or_else(|| panic!("the Nodes button drew; candidates: {candidates:?}"));

    for events in [
        vec![Event::PointerMoved(button)],
        vec![pointer(button, true, Modifiers::NONE)],
        vec![pointer(button, false, Modifiers::NONE)],
    ] {
        draw(&mut app, &ctx, SIZE2, events);
    }
    for _ in 0..2 {
        draw(&mut app, &ctx, SIZE2, vec![]);
    }
    let layer = node_materials(&app)[0];
    assert!(
        app.panel_popover_open(node_view_popover()),
        "{}",
        app.status
    );
    assert_eq!(app.graph_window.graph, Some(graph_of(&app, layer)));
    assert!(
        !app.graph_window.reveal,
        "the button pops over, it does not dock"
    );
    std::fs::remove_dir_all(&dir).ok();
}

/// A tetopath layer's Properties lists its root Material's channels
/// (the derived exposed inputs: here roughness, unlinked; albedo is
/// driven by its picture and stays out).
#[test]
fn tetopath_layer_shows_its_material_channels() {
    let mut app = box_app();
    let ctx = Context::default();
    theme::install(&ctx);
    app.upper_frame.show_page(1);
    for _ in 0..2 {
        draw(&mut app, &ctx, vec2(1440., 900.), vec![]);
    }
    let dir = teto_fixture("chan");
    app.execute(&format!(
        "operandi.nodeMaterial.import filename:{}",
        dir.join("Paint.mrx").display()
    ));
    let out = draw(&mut app, &ctx, vec2(1440., 900.), vec![]);
    let texts: Vec<String> = out
        .shapes
        .iter()
        .filter_map(|s| match &s.shape {
            egui::Shape::Text(t) => Some(t.galley.job.text.clone()),
            _ => None,
        })
        .collect();
    assert!(texts.iter().any(|t| t == "roughness"), "{texts:?}");
    assert!(
        !texts.iter().any(|t| t == "albedo"),
        "albedo is linked to its picture: {texts:?}"
    );
    std::fs::remove_dir_all(&dir).ok();
}

/// The teto editor's edits run as one undoable command step.
#[test]
fn tetograph_edits_undo_and_redo() {
    use operandi_core::Command;
    use operandi_core::shader_tree::ShaderTreeEdit;
    use operandi_core::tetograph::{TetographChannel, TetographEdit};
    let mut app = box_app();
    let dir = teto_fixture("edit");
    app.execute(&format!(
        "operandi.nodeMaterial.import filename:{}",
        dir.join("Paint.mrx").display()
    ));
    let layer = node_materials(&app)[0];
    let graph_id = graph_of(&app, layer);
    let root = app
        .editor
        .scene
        .shader_tree
        .node_graphs
        .get(graph_id)
        .unwrap()
        .tetograph
        .as_ref()
        .unwrap()
        .root;
    let roughness = |app: &crate::Operandi| {
        app.editor
            .scene
            .shader_tree
            .node_graphs
            .get(graph_id)
            .unwrap()
            .tetograph
            .as_ref()
            .unwrap()
            .items
            .iter()
            .find(|i| i.id == root)
            .unwrap()
            .channels["roughness"]
            .value
            .clone()
    };
    assert_eq!(roughness(&app), serde_json::json!(0.4));
    app.run(Command::ShaderTree(ShaderTreeEdit::Tetograph {
        graph: graph_id,
        edit: TetographEdit::SetChannel {
            item: root,
            channel: "roughness".into(),
            value: TetographChannel {
                kind: "float".into(),
                value: serde_json::json!(0.9),
            },
        },
    }));
    assert_eq!(roughness(&app), serde_json::json!(0.9), "{}", app.status);
    app.execute("undo");
    assert_eq!(roughness(&app), serde_json::json!(0.4));
    app.execute("redo");
    assert_eq!(roughness(&app), serde_json::json!(0.9));
    std::fs::remove_dir_all(&dir).ok();
}

/// The Node View popover for a teto graph shows the editor: the Add node
/// menu and the selected node's channel fields.
#[test]
fn tetograph_popover_shows_the_editor() {
    let mut app = box_app();
    let ctx = Context::default();
    theme::install(&ctx);
    for _ in 0..2 {
        draw(&mut app, &ctx, vec2(1440., 900.), vec![]);
    }
    let dir = teto_fixture("ui");
    app.execute(&format!(
        "operandi.nodeMaterial.import filename:{}",
        dir.join("Paint.mrx").display()
    ));
    let layer = node_materials(&app)[0];
    draw(
        &mut app,
        &ctx,
        vec2(1440., 900.),
        vec![Event::PointerMoved(pos2(600., 400.))],
    );
    app.execute(&format!(
        "operandi.nodeMaterial.showGraph layer:{layer} popover"
    ));
    assert!(
        app.panel_popover_open(node_view_popover()),
        "opened: {}",
        app.status
    );
    // The texture node (the root Material has no Delete button).
    app.graph_window.selected = Some(1);
    draw(&mut app, &ctx, vec2(1440., 900.), vec![]);
    let out = draw(&mut app, &ctx, vec2(1440., 900.), vec![]);
    let texts: Vec<String> = out
        .shapes
        .iter()
        .filter_map(|s| match &s.shape {
            egui::Shape::Text(t) => Some(t.galley.job.text.clone()),
            _ => None,
        })
        .collect();
    assert!(texts.iter().any(|t| t.starts_with("Add node")), "{texts:?}");
    assert!(texts.iter().any(|t| t == "file"), "{texts:?}");
    assert!(texts.iter().any(|t| t == "Delete node"), "{texts:?}");
    std::fs::remove_dir_all(&dir).ok();
}

/// Dragging on the canvas from the picture node's output socket onto
/// the Material's roughness input socket wires them (tetopath editor).
#[test]
fn tetograph_canvas_drag_wires_a_node_into_a_channel() {
    let mut app = box_app();
    let ctx = Context::default();
    theme::install(&ctx);
    for _ in 0..2 {
        draw(&mut app, &ctx, vec2(1440., 900.), vec![]);
    }
    let dir = teto_fixture("drag");
    app.execute(&format!(
        "operandi.nodeMaterial.import filename:{}",
        dir.join("Paint.mrx").display()
    ));
    let layer = node_materials(&app)[0];
    let graph_id = graph_of(&app, layer);
    draw(
        &mut app,
        &ctx,
        vec2(1440., 900.),
        vec![Event::PointerMoved(pos2(600., 400.))],
    );
    app.execute(&format!(
        "operandi.nodeMaterial.showGraph layer:{layer} popover"
    ));
    draw(&mut app, &ctx, vec2(1440., 900.), vec![]);
    draw(&mut app, &ctx, vec2(1440., 900.), vec![]);
    // Socket positions from the fitted layout (the canvas's own math):
    // paintImage (index 1) output row 0 on its right edge; Paint (index 0)
    // roughness is its first input row (numeric channels first).
    let stored = app
        .editor
        .scene
        .shader_tree
        .node_graphs
        .get(graph_id)
        .unwrap()
        .clone();
    let view = operandi_core::node_graph::StoredGraph {
        material: stored.tetograph.as_ref().unwrap().view(),
        ..stored.clone()
    };
    let places = crate::node_material_ui::layout(&view);
    let (zoom, pan) = (app.graph_window.zoom, app.graph_window.pan);
    assert!(zoom > 0., "the canvas fitted");
    let at = |place: Pos2, right: bool| {
        pos2(
            pan.x + (place.x + if right { 160. } else { 0. }) * zoom,
            pan.y + (place.y + 36.) * zoom,
        )
    };
    let from = at(places[1], true);
    let to = at(places[0], false);
    draw(
        &mut app,
        &ctx,
        vec2(1440., 900.),
        vec![Event::PointerMoved(from)],
    );
    draw(
        &mut app,
        &ctx,
        vec2(1440., 900.),
        vec![pointer(from, true, Modifiers::NONE)],
    );
    for k in 1..=8 {
        let p = from.lerp(to, k as f32 / 8.);
        draw(
            &mut app,
            &ctx,
            vec2(1440., 900.),
            vec![Event::PointerMoved(p)],
        );
    }
    draw(
        &mut app,
        &ctx,
        vec2(1440., 900.),
        vec![pointer(to, false, Modifiers::NONE)],
    );
    draw(&mut app, &ctx, vec2(1440., 900.), vec![]);
    let teto = app
        .editor
        .scene
        .shader_tree
        .node_graphs
        .get(graph_id)
        .unwrap()
        .tetograph
        .as_ref()
        .unwrap();
    assert!(
        teto.links
            .iter()
            .any(|l| l.to.channel == "roughness" && l.from.id() == 2 && l.to.id() == 1),
        "links: {:?} status {}",
        teto.links,
        app.status
    );
    std::fs::remove_dir_all(&dir).ok();
}

/// The header button in a scene with no material to show (a new scene, an
/// empty mesh selected): the empty popover opens instead of only a status
/// line; again closes it.
#[test]
fn shader_nodes_popover_opens_empty_without_a_material() {
    let mut app = box_app();
    // Nothing to show: no Shader Tree selection and no mesh item (hence no
    // material target), unlike box_app's box.
    app.shading.selected.clear();
    app.editor.scene.items.retain(|i| !i.is_mesh());
    app.editor.scene.select_item(None);
    let panel = node_view_popover();
    app.execute("operandi.material.showNodes popover");
    assert!(app.panel_popover_open(panel), "{}", app.status);
    assert_eq!(app.graph_window.graph, None);
    assert_eq!(app.graph_window.group, None);
    app.execute("operandi.material.showNodes popover");
    assert!(!app.panel_popover_open(panel), "{}", app.status);
}
