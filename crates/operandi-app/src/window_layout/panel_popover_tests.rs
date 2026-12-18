//! Panel popovers (panel_popover.rs; the Panels pie, Jason 2026-11-28):
//! one panel on its own near the pointer, beside the docked one, closing
//! when the pointer rolls off unless pinned.
use crate::panel_popover::{PopPanel, line_panel};
use crate::panel_registry::PanelKind;
use crate::tests::{box_app, draw};
use crate::*;

const SIZE: Vec2 = vec2(1400., 900.);

fn frame(a: &mut Operandi, ctx: &Context, events: Vec<Event>) {
    draw(a, ctx, SIZE, events);
}

/// Every popover panel has a line that names it back, and unknown ones
/// only report.
#[test]
fn every_panel_has_a_line() {
    for panel in PopPanel::all() {
        assert_eq!(line_panel(&panel.line()), Some(panel), "{}", panel.line());
    }
    assert_eq!(
        PopPanel::from_id("shaderTree"),
        Some(PopPanel::Kind(PanelKind::ShaderTree))
    );
    assert_eq!(
        line_panel("operandi.panel.popover items"),
        Some(PopPanel::Kind(PanelKind::Items))
    );
    let mut a = box_app();
    a.execute("operandi.panel.popover panel:nothing");
    assert!(a.status.contains("no panel nothing"), "{}", a.status);
    assert!(a.panel_popover.is_none());
}

/// Items opens on its own, near the pointer, and the docked panels stay
/// where they are: nothing floats, no palette opens.
#[test]
fn items_pops_out_alone_beside_the_docked_panels() {
    let mut a = box_app();
    let ctx = Context::default();
    let at = pos2(600., 400.);
    frame(&mut a, &ctx, vec![Event::PointerMoved(at)]);
    let docked = a.viewport_rect;
    a.execute("operandi.panel.popover panel:items");
    frame(&mut a, &ctx, vec![]);
    let rect = a
        .panel_popover
        .as_ref()
        .and_then(|p| p.rect)
        .expect("drawn");
    assert!(rect.contains(at), "the pointer starts inside: {rect:?}");
    assert!(!a.is_floating(crate::floating::Panel::Items));
    assert!(!a.palette_open("items"));
    assert_eq!(a.viewport_rect, docked, "the side column is untouched");
    // Only one popover: Properties replaces it, and draws beside the
    // docked Properties.
    a.execute("operandi.panel.popover panel:properties");
    assert!(a.panel_popover_open(PopPanel::Kind(PanelKind::Properties)));
    assert!(!a.panel_popover_open(PopPanel::Kind(PanelKind::Items)));
    frame(&mut a, &ctx, vec![]);
    frame(&mut a, &ctx, vec![Event::PointerMoved(at + vec2(4., 4.))]);
    assert!(a.panel_popover.is_some());
}

/// Rolling off closes an unpinned one (once the pointer has been over
/// it); the circle pins it, and a pinned one stays.
#[test]
fn rolling_off_closes_it_unless_pinned() {
    let mut a = box_app();
    let ctx = Context::default();
    let at = pos2(600., 400.);
    frame(&mut a, &ctx, vec![Event::PointerMoved(at)]);
    a.execute("operandi.panel.popover panel:toolbox");
    frame(&mut a, &ctx, vec![]);
    frame(&mut a, &ctx, vec![Event::PointerMoved(at + vec2(4., 4.))]);
    assert!(a.panel_popover.is_some(), "still over it");
    let rect = a.panel_popover.as_ref().unwrap().rect.unwrap();
    frame(
        &mut a,
        &ctx,
        vec![Event::PointerMoved(pos2(
            rect.right() + 60.,
            rect.center().y,
        ))],
    );
    assert!(a.panel_popover.is_none(), "rolled off");
    // Pinned, it stays.
    frame(&mut a, &ctx, vec![Event::PointerMoved(at)]);
    a.execute("operandi.panel.popover panel:toolbox");
    frame(&mut a, &ctx, vec![]);
    a.panel_popover.as_mut().unwrap().pinned = true;
    frame(&mut a, &ctx, vec![Event::PointerMoved(pos2(20., 880.))]);
    frame(&mut a, &ctx, vec![]);
    assert!(a.panel_popover.is_some(), "pinned stays");
    // Esc closes an unpinned one; running its line again closes any.
    a.execute("operandi.panel.popover panel:toolbox");
    assert!(a.panel_popover.is_none());
}

/// The Timeline and Graph Editor pop out too, drawing their usual
/// contents in the popover.
#[test]
fn timeline_and_graph_editor_pop_out() {
    let mut a = box_app();
    let ctx = Context::default();
    frame(&mut a, &ctx, vec![Event::PointerMoved(pos2(500., 400.))]);
    for id in ["timeline", "graphEditor"] {
        a.execute(&format!("operandi.panel.popover panel:{id}"));
        frame(&mut a, &ctx, vec![]);
        let p = a.panel_popover.as_ref().expect(id);
        assert_eq!(p.panel.id(), id);
        assert!(
            p.rect.is_some_and(|r| r.width() > 600.),
            "{id}: {:?}",
            p.rect
        );
    }
    assert!(!a.timeline.open, "the docked timeline stays as it was");
    // With the docked timeline showing too.
    a.timeline.open = true;
    a.execute("operandi.panel.popover panel:timeline");
    frame(&mut a, &ctx, vec![]);
    frame(&mut a, &ctx, vec![]);
    assert!(a.panel_popover_open(PopPanel::Timeline));
}

/// Jason, 2026-11-28: the docked panel stays live beside its popover.
/// The docked Items list keeps its rows (and the drag code their rects)
/// while the Items popover shows, and the Toolbox and Timeline draw in
/// both places at once.
#[test]
fn the_docked_copy_stays_live_beside_the_popover() {
    let mut a = box_app();
    let ctx = Context::default();
    let at = pos2(600., 400.);
    frame(&mut a, &ctx, vec![Event::PointerMoved(at)]);
    let docked_rows = a.scene_rows.clone();
    assert!(!docked_rows.is_empty(), "the docked list has rows");
    let column = a.viewport_rect.right();
    assert!(docked_rows.values().all(|r| r.left() >= column));
    a.execute("operandi.panel.popover panel:items");
    frame(&mut a, &ctx, vec![]);
    let rect = a.panel_popover.as_ref().unwrap().rect.unwrap();
    assert!(
        a.scene_rows.values().all(|r| rect.contains(r.center())),
        "over the popover, its rows are the ones picked: {:?}",
        a.scene_rows
    );
    // Pinned, with the pointer back over the docked list: its rows again.
    a.panel_popover.as_mut().unwrap().pinned = true;
    let over = docked_rows.values().next().unwrap().center();
    frame(&mut a, &ctx, vec![Event::PointerMoved(over)]);
    frame(&mut a, &ctx, vec![]);
    assert!(a.panel_popover.is_some());
    assert_eq!(a.scene_rows, docked_rows, "the docked list is live");
    a.panel_popover = None;
    for id in ["toolbox", "timeline"] {
        a.timeline.open = true;
        frame(&mut a, &ctx, vec![Event::PointerMoved(at)]);
        a.execute(&format!("operandi.panel.popover panel:{id}"));
        frame(&mut a, &ctx, vec![]);
        frame(&mut a, &ctx, vec![]);
        assert!(a.panel_popover.is_some(), "{id}");
        a.panel_popover = None;
    }
}

/// Drag a popover's title strip from `title` to `to` (press, move, release).
fn drag_title(a: &mut Operandi, ctx: &Context, title: Pos2, to: Pos2) {
    use crate::tests::pointer;
    frame(a, ctx, vec![Event::PointerMoved(title)]);
    frame(a, ctx, vec![pointer(title, true, Modifiers::NONE)]);
    frame(a, ctx, vec![Event::PointerMoved(to)]);
    frame(a, ctx, vec![pointer(to, false, Modifiers::NONE)]);
}

/// The Node View popover tears off into its floating window when its title
/// strip is dragged past the main window's edge (the UIC-187 exception,
/// the maintainer 2026-12-10); other popovers stay inside.
#[test]
fn the_node_view_popover_tears_off_past_the_window_edge() {
    // A launched app (a materialized dock tree), like the Node View panel
    // tests: reveal docks the Node View in it; box_app's tree has no view
    // area to dock under.
    use crate::layouts_tests::{data_root, frames, launch};
    let root = data_root();
    let ctx = Context::default();
    let mut a = launch(&root, &ctx);
    frames(&mut a, &ctx, 2);
    frame(&mut a, &ctx, vec![Event::PointerMoved(pos2(600., 400.))]);
    a.execute("operandi.panel.popover panel:nodeView");
    frame(&mut a, &ctx, vec![]);
    // A second frame settles the constrained place (the first frame's
    // rect is the unclamped one).
    frame(&mut a, &ctx, vec![]);
    let panel = PopPanel::Kind(PanelKind::NodeView);
    assert!(a.panel_popover_open(panel), "{}", a.status);
    let rect = a.panel_popover.as_ref().unwrap().rect.unwrap();
    let title = pos2(rect.left() + 40., rect.top() + 10.);
    drag_title(&mut a, &ctx, title, pos2(SIZE.x + 300., title.y));
    // The tear-off lands after the frame's panels drew (node_view_frame).
    frame(&mut a, &ctx, vec![]);
    assert!(!a.panel_popover_open(panel), "torn off: {}", a.status);
    // The Node View now lives in a floating window of its own.
    let key = a
        .views
        .dock_tabs
        .iter()
        .find(|(_, s)| s.kind == "Node View")
        .map(|(k, _)| *k)
        .unwrap_or_else(|| panic!("the Node View tab exists: {}", a.status));
    assert!(
        a.views
            .window_of(operandi_layout::Pane::DockTab(key))
            .is_some(),
        "floating: {}",
        a.status
    );
    frame(&mut a, &ctx, vec![]);
}

#[test]
fn other_popovers_stay_inside_the_window_when_dragged_out() {
    let mut a = box_app();
    let ctx = Context::default();
    frame(&mut a, &ctx, vec![Event::PointerMoved(pos2(600., 400.))]);
    a.execute("operandi.panel.popover panel:items");
    frame(&mut a, &ctx, vec![]);
    let panel = PopPanel::Kind(PanelKind::Items);
    assert!(a.panel_popover_open(panel), "{}", a.status);
    let rect = a.panel_popover.as_ref().unwrap().rect.unwrap();
    let title = pos2(rect.left() + 40., rect.top() + 10.);
    drag_title(&mut a, &ctx, title, pos2(SIZE.x + 300., title.y));
    assert!(a.panel_popover_open(panel), "{}", a.status);
    assert!(a.views.windows.is_empty(), "nothing floated: {}", a.status);
}
